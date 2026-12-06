#include "desktop_language.hpp"
#include "main_window.hpp"

#include "can_frame_table_model.hpp"

#include <QAction>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <exception>
#include <utility>

namespace adw::desktop {
namespace {

QString invalid_frame_text(io::ExportFrameIssue issue)
{
    switch (issue) {
    case io::ExportFrameIssue::timestamp: return MainWindow::tr("Timestamp is outside the supported range.");
    case io::ExportFrameIssue::interface_name: return MainWindow::tr("Invalid CAN interface name.");
    case io::ExportFrameIssue::id_format: return MainWindow::tr("Unsupported CAN identifier format.");
    case io::ExportFrameIssue::identifier: return MainWindow::tr("CAN ID is outside the range for its format.");
    case io::ExportFrameIssue::payload_length: return MainWindow::tr("Payload length exceeds eight bytes.");
    }
    return {};
}

QString export_error(const io::ExportReport& result)
{
    using enum io::ExportStatus;
    switch (result.status) {
    case invalid_destination: return MainWindow::tr("Choose a valid path for a new file.");
    case destination_exists: return MainWindow::tr("The destination already exists. Choose a new name.");
    case invalid_source: return MainWindow::tr("The selected frames are invalid or could not be read.");
    case frame_limit: return MainWindow::tr("The selection exceeds the supported one-million-frame limit.");
    case invalid_frame:
        return MainWindow::tr("Frame %L1 in the export selection is invalid. %2")
            .arg(static_cast<qulonglong>(result.invalid->position)).arg(invalid_frame_text(result.invalid->issue));
    case create_error: return MainWindow::tr("Could not create a temporary file. Check the destination folder and permissions.");
    case write_error: return MainWindow::tr("Could not write the temporary file.");
    case flush_error: return MainWindow::tr("Could not flush the file to storage.");
    case close_error: return MainWindow::tr("Could not close the temporary file.");
    case publish_error: return MainWindow::tr("Could not publish the finished file. Check the destination and permissions.");
    case resource_error: return MainWindow::tr("There is not enough memory to export this selection.");
    case completed:
    case cancelled:
        return {};
    }
    return {};
}

} // namespace

void MainWindow::createExportControls(QMenu& menu, QVBoxLayout& layout)
{
    auto* actions = menu.addMenu(tr("&Export CAN Log"));
    export_all_action_ = actions->addAction(QString{});
    export_all_action_->setObjectName(QStringLiteral("exportFullAction"));
    export_filtered_action_ = actions->addAction(QString{});
    export_filtered_action_->setObjectName(QStringLiteral("exportSelectionAction"));
    connect(export_all_action_, &QAction::triggered, this, [this] { chooseExport(ExportScope::full_log); });
    connect(export_filtered_action_, &QAction::triggered, this, [this] { chooseExport(ExportScope::applied_selection); });

    export_panel_ = new QWidget;
    auto* contents = new QHBoxLayout(export_panel_);
    contents->setContentsMargins(0, 0, 0, 0);
    export_status_ = new QLabel;
    export_status_->setObjectName(QStringLiteral("exportStatus"));
    export_status_->setTextFormat(Qt::PlainText);
    export_status_->setWordWrap(true);
    contents->addWidget(export_status_, 1);
    export_progress_ = new QProgressBar;
    export_progress_->setObjectName(QStringLiteral("exportProgress"));

    export_progress_->setFixedWidth(130);
    contents->addWidget(export_progress_);
    cancel_export_ = new QPushButton;
    cancel_export_->setObjectName(QStringLiteral("cancelExport"));
    contents->addWidget(cancel_export_);
    connect(cancel_export_, &QPushButton::clicked, this, &MainWindow::cancelExport);
    layout.addWidget(export_panel_);
    export_panel_->hide();

    bindLanguage(this, [=, this] {
        actions->setTitle(tr("&Export CAN Log"));
        export_all_action_->setText(tr("&Entire Log…"));
        export_filtered_action_->setText(tr("&Applied Selection…"));
        export_progress_->setAccessibleName(tr("Export progress"));
        cancel_export_->setText(tr("Cancel Export"));
        if (export_text_) export_status_->setText(export_text_());
        if (!export_source_path_.isEmpty()) {
            export_status_->setToolTip(tr("Source %1\nDestination %2").arg(export_source_path_, export_destination_));
        }
    });
    export_timer_ = new QTimer(this);
    export_timer_->setInterval(16);
    connect(export_timer_, &QTimer::timeout, this, &MainWindow::pollExport);
}

void MainWindow::updateExportActions()
{
    const bool available = log_ && !export_.active() && !close_when_idle_;
    export_all_action_->setEnabled(available);
    export_filtered_action_->setEnabled(available && model_->appliedMatches());
}

application::ExportSelection MainWindow::exportSelection(ExportScope scope) const
{
    if (!log_ || export_.active() || close_when_idle_) {
        return {};
    }
    if (scope == ExportScope::full_log) {
        return {log_, {}};
    }
    if (auto matches = model_->appliedMatches()) {
        return {log_, std::move(matches)};
    }
    return {};
}

void MainWindow::chooseExport(ExportScope scope)
{
    auto selection = exportSelection(scope);
    if (!selection.log) {
        return;
    }
    const auto source_path = file_path_->text();
    const QFileInfo source(source_path);
    const auto title = selection.size() == 0
        ? tr("Export an empty CAN log from %1").arg(source.fileName())
        : tr("Export CAN log from %1").arg(source.fileName());
    const auto suffix = scope == ExportScope::applied_selection
        ? QStringLiteral("-filtered.candump") : QStringLiteral("-export.candump");
    QFileDialog dialog(this, title, source.dir().filePath(source.completeBaseName() + suffix),
        tr("Candump logs (*.candump);;All files (*)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setDefaultSuffix(QStringLiteral("candump"));
    dialog.setOption(QFileDialog::DontConfirmOverwrite);
    if (dialog.exec() == QDialog::Accepted && !dialog.selectedFiles().isEmpty()) {
        (void)startExport(dialog.selectedFiles().first(), source_path, std::move(selection));
    }
}

bool MainWindow::exportLog(const QString& destination, ExportScope scope)
{
    return startExport(destination, file_path_->text(), exportSelection(scope));
}

bool MainWindow::startExport(const QString& destination, const QString& source, application::ExportSelection selection)
{
    if (destination.isEmpty() || !selection.log || close_when_idle_) {
        return false;
    }
    const auto count = static_cast<int>(selection.size());
    try {
        if (!export_.start(std::filesystem::path{destination.toStdWString()}, std::move(selection))) {
            return false;
        }
    } catch (const std::exception&) {
        export_progress_->hide();
        cancel_export_->hide();
        setExportStatus([] { return tr("Export failed. Could not start the export task."); });
        export_panel_->show();
        return false;
    }
    export_source_path_ = source;
    export_source_ = QFileInfo(source).fileName();
    export_destination_ = QDir::toNativeSeparators(destination);
    setExportStatus([this, count] {
        return count == 0 ? tr("Exporting an empty CAN log from %1…").arg(export_source_)
                          : tr("Exporting from %1 · %L2 selected").arg(export_source_).arg(count);
    });
    export_status_->setToolTip(tr("Source %1\nDestination %2").arg(source, export_destination_));
    export_progress_->setRange(0, count);
    export_progress_->setValue(0);
    export_progress_->show();
    cancel_export_->setEnabled(true);
    cancel_export_->show();
    export_panel_->show();
    updateExportActions();
    export_timer_->start();
    return true;
}

void MainWindow::cancelExport()
{
    if (export_.active() && cancel_export_->isEnabled()) {
        export_.cancel();
        cancel_export_->setEnabled(false);
        setExportStatus([] { return tr("Cancelling export…"); });
    }
}

void MainWindow::setExportStatus(std::function<QString()> text)
{
    export_text_ = std::move(text);
    export_status_->setText(export_text_());
}

QString MainWindow::exportResultText(const io::ExportReport& result, const QString& file)
{
    QString message;
    switch (result.status) {
    case io::ExportStatus::completed: {
        if (result.progress.frames == 0) {
            message = tr("Saved 0 frames to %1 (empty CAN log).").arg(file);
        } else if (result.progress.frames == 1) {
            message = tr("Saved 1 frame to %1.").arg(file);
        } else {
            message = tr("Saved %Ln frames to %1.", nullptr, static_cast<int>(result.progress.frames)).arg(file);
        }
        break;
    }
    case io::ExportStatus::cancelled:
        message = tr("Export cancelled.");
        break;
    default:
        message = tr("Export failed. %1").arg(export_error(result));
        if (result.error == std::errc::no_space_on_device) {
            message += tr(" The destination is out of space.");
        } else if (result.error) {
            message += tr(" Error code %1.").arg(result.error.value());
        }
        break;
    }
    if (result.cleanup_error) {
        message += tr(" Could not remove the temporary file in the destination folder.");
    }
    return message;
}

void MainWindow::pollExport()
{
    const auto update = export_.poll();
    if (!update.outcome) {
        export_progress_->setValue(static_cast<int>(update.progress.frames));
        if (cancel_export_->isEnabled() && update.total != 0 && update.progress.frames == update.total) {
            setExportStatus([this] { return tr("Finalizing export from %1…").arg(export_source_); });
        }
        return;
    }
    export_timer_->stop();
    export_progress_->hide();
    cancel_export_->hide();
    updateExportActions();
    setExportStatus([result = *update.outcome, file = QFileInfo(export_destination_).fileName()] {
        return exportResultText(result, file);
    });
    if (close_when_idle_ && !import_.active() && !analysis_.active()) {
        close();
    }
}

} // namespace adw::desktop
