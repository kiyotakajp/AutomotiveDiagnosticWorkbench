#include "comparison_panel.hpp"

#include "can_frame_table_model.hpp"
#include "desktop_language.hpp"
#include "frame_display.hpp"
#include "import_display.hpp"
#include "traffic_table_view.hpp"

#include <QAbstractTableModel>
#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <utility>

namespace adw::desktop {
namespace {

enum Column { interface_name, format, identifier, count_a, count_b, delta, column_count };

QLabel* plainLabel(const QString& name)
{
    auto* label = new QLabel;
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return label;
}

QLineEdit* pathField(QGridLayout& layout, int row, const QString& side, const QString& name)
{
    auto* field = new QLineEdit;
    field->setObjectName(name);
    field->setReadOnly(true);
    auto* label = new QLabel;
    bindLanguage(field, [field, label, side] {
        field->setAccessibleName(ComparisonPanel::tr("Recording %1 path").arg(side));
        label->setText(ComparisonPanel::tr("Recording %1").arg(side));
    });
    label->setBuddy(field);
    layout.addWidget(label, row, 0);
    layout.addWidget(field, row, 1);
    return field;
}

void showPath(QLineEdit& field, const QString& path)
{
    field.setText(path);
    field.setCursorPosition(path.size());
    field.setToolTip(path);
}

QString sourceText(const QString& side, const QString& path, const application::CanLog& log,
                   const core::TrafficObservation& observation)
{
    const auto name = QFileInfo(path).fileName();
    if (!observation.first_frame) return ComparisonPanel::tr("%1 · %2 · No frame").arg(side, name);
    const auto& source = log.at(*observation.first_frame);
    const auto bytes = source.frame.payload_size ? display_payload(source.frame) : ComparisonPanel::tr("(no data bytes)");
    return ComparisonPanel::tr("%1 · %2 · line %3 · 0x%4 · %5").arg(side, name, QString::number(source.line_number),
        display_can_id(source.frame.id, source.frame.id_format), bytes);
}

} // namespace

class ComparisonModel final : public QAbstractTableModel {
public:
    explicit ComparisonModel(QObject* parent) : QAbstractTableModel(parent)
    {
        connect(&DesktopLanguage::instance(), &DesktopLanguage::languageChanged, this, [this] {
            Q_EMIT headerDataChanged(Qt::Horizontal, 0, column_count - 1);
            if (const int rows = rowCount(); rows > 0) {
                Q_EMIT dataChanged(index(0, format), index(rows - 1, format), {Qt::DisplayRole});
            }
        });
    }

    void replace(std::shared_ptr<const application::ComparisonSnapshot> snapshot)
    {
        beginResetModel();
        snapshot_ = std::move(snapshot);
        page_ = 0;
        endResetModel();
    }

    const application::ComparisonSnapshot* snapshot() const { return snapshot_.get(); }
    int groupCount() const { return snapshot_ ? static_cast<int>(snapshot_->traffic.groups.size()) : 0; }
    int page() const { return page_; }
    int firstGroup() const { return page_ * page_size; }
    int pageCount() const { return (groupCount() + page_size - 1) / page_size; }

    void setPage(int page)
    {
        if (page < 0 || page >= pageCount() || page == page_) return;
        beginResetModel();
        page_ = page;
        endResetModel();
    }

    const core::TrafficComparisonGroup& groupAt(int row) const
    {
        return snapshot_->traffic.groups[firstGroup() + row];
    }

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : std::min(page_size, groupCount() - firstGroup());
    }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : column_count; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || (role != Qt::DisplayRole && role != Qt::ToolTipRole)) return {};
        switch (section) {
        case interface_name: return ComparisonPanel::tr("Interface");
        case format: return ComparisonPanel::tr("Format");
        case identifier: return ComparisonPanel::tr("CAN ID");
        case count_a: return ComparisonPanel::tr("Count A");
        case count_b: return ComparisonPanel::tr("Count B");
        case delta: return ComparisonPanel::tr("B − A");
        default: return {};
        }
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (role != Qt::DisplayRole || !index.isValid() || index.model() != this || index.row() >= rowCount()) return {};
        const auto& traffic = snapshot_->traffic;
        const auto& group = groupAt(index.row());
        switch (index.column()) {
        case interface_name: return QString::fromStdString(traffic.interfaces[group.interface_index]);
        case format: return group.format == core::CanIdFormat::standard
                ? ComparisonPanel::tr("Standard") : ComparisonPanel::tr("Extended");
        case identifier: return QStringLiteral("0x") + display_can_id(group.id, group.format);
        case count_a: return group.a.count;
        case count_b: return group.b.count;
        case delta: return QVariant::fromValue<qlonglong>(group.count_delta());
        default: return {};
        }
    }

private:
    static constexpr int page_size = CanFrameTableModel::page_size;
    int page_{};
    std::shared_ptr<const application::ComparisonSnapshot> snapshot_;
};

ComparisonPanel::ComparisonPanel(QAction& openAction, application::ComparisonSession::Comparator comparator)
    : session_(std::move(comparator))
{
    setObjectName(QStringLiteral("comparisonPanel"));
    setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(5, 4, 5, 4);
    layout->setSpacing(4);
    auto* heading = new QLabel;
    heading->setWordWrap(true);
    layout->addWidget(heading);
    auto* paths = new QGridLayout;
    path_a_ = pathField(*paths, 0, QStringLiteral("A"), QStringLiteral("comparisonPathA"));
    path_b_ = pathField(*paths, 1, QStringLiteral("B"), QStringLiteral("comparisonPathB"));
    layout->addLayout(paths);
    auto* commands = new QHBoxLayout;
    auto* open = new QPushButton;
    open->setObjectName(QStringLiteral("openComparisonButton"));
    connect(open, &QPushButton::clicked, &openAction, &QAction::trigger);
    connect(&openAction, &QAction::changed, open, [open, &openAction] { open->setEnabled(openAction.isEnabled()); });
    cancel_ = new QPushButton;
    cancel_->setObjectName(QStringLiteral("cancelComparisonButton"));
    cancel_->setEnabled(false);
    connect(cancel_, &QPushButton::clicked, this, &ComparisonPanel::cancel);
    commands->addWidget(open);
    commands->addWidget(cancel_);
    commands->addStretch();
    layout->addLayout(commands);
    status_ = plainLabel(QStringLiteral("comparisonStatus"));
    setStatus([] { return tr("Open recording A in CAN Monitor."); });
    layout->addWidget(status_);
    table_ = new TrafficTableView;
    table_->setObjectName(QStringLiteral("comparisonTable"));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setTabKeyNavigation(false);
    table_->setMinimumHeight(106);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    model_ = new ComparisonModel(table_);
    table_->setModel(model_);
    table_->horizontalHeader()->setDefaultSectionSize(85);
    layout->addWidget(table_, 1);
    auto* pages = new QHBoxLayout;
    range_ = plainLabel(QStringLiteral("comparisonRange"));
    pages->addWidget(range_, 1);
    page_ = new QSpinBox;
    page_->setObjectName(QStringLiteral("comparisonPage"));
    page_->setKeyboardTracking(false);
    auto* pageLabel = new QLabel;
    pageLabel->setBuddy(page_);
    pages->addWidget(pageLabel);
    pages->addWidget(page_);
    layout->addLayout(pages);
    source_a_ = plainLabel(QStringLiteral("comparisonSourceA"));
    source_b_ = plainLabel(QStringLiteral("comparisonSourceB"));
    for (auto* label : {source_a_, source_b_}) {
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        layout->addWidget(label);
    }
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ComparisonPanel::updateSources);
    connect(page_, &QSpinBox::valueChanged, this, [this](int page) {
        model_->setPage(page - 1);
        updatePage();
    });
    auto* previous = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_PageUp), this, [this] { page_->stepDown(); });
    auto* next = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_PageDown), this, [this] { page_->stepUp(); });
    previous->setContext(Qt::WidgetWithChildrenShortcut);
    next->setContext(Qt::WidgetWithChildrenShortcut);
    bindLanguage(this, [this, heading, open, pageLabel] {
        heading->setText(tr("Frame counts over the full duration of each recording."));
        open->setText(tr("Open Log &B…"));
        cancel_->setText(tr("Cancel Comparison"));
        table_->setAccessibleName(tr("Traffic comparison by interface, format and CAN ID"));
        pageLabel->setText(tr("&Page"));
        page_->setAccessibleName(tr("Comparison page number"));
        sizeColumns();
        status_->setText(statusText_());
        updateRange();
        updateSources();
    });
    updatePage();
    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &ComparisonPanel::poll);
}

void ComparisonPanel::sizeColumns()
{
    QStyleOptionViewItem option;
    option.initFrom(table_->viewport());
    option.features = QStyleOptionViewItem::HasDisplay;
    const auto textWidth = [this, &option](const QString& text) {
        option.text = text;
        const auto metrics = table_->fontMetrics();
        const int inset = std::max(metrics.averageCharWidth(),
            table_->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, &option, table_) + 1);
        const int measured = metrics.horizontalAdvance(text) + 2 * inset;
        const auto styled = table_->style()->sizeFromContents(QStyle::CT_ItemViewItem, &option, {}, table_);
        return std::max(measured, styled.width()) + 1;
    };
    auto* header = table_->horizontalHeader();
    for (int column = 0; column < column_count; ++column) {
        int width = header->sectionSizeHint(column);
        if (column == format) {
            width = std::max({width, textWidth(tr("Standard")), textWidth(tr("Extended"))});
        } else if (column == identifier) {
            width = std::max({width, textWidth(QStringLiteral("0xFFFFFFFF")), textWidth(QStringLiteral("0x88888888"))});
        }
        if (width > header->sectionSize(column)) {
            header->resizeSection(column, width);
        }
    }
}

void ComparisonPanel::setLog(std::shared_ptr<const application::CanLog> log, const QString& path)
{
    session_.cancel();
    attempted_.clear();
    cancelling_ = false;
    cancel_->setEnabled(false);
    const auto absolute = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    a_ = {std::filesystem::path{absolute.toStdWString()}, std::move(log)};
    model_->replace({});
    showPath(*path_a_, absolute);
    showPath(*path_b_, {});
    updatePage();
    status_->setToolTip({});
    setStatus([] { return tr("Choose recording B to compare with A."); });
}

bool ComparisonPanel::open(const QString& path)
{
    const auto absolute = QFileInfo(path).absoluteFilePath();
    status_->setToolTip(QDir::toNativeSeparators(absolute));
    try {
        session_.submit(a_, std::filesystem::path{absolute.toStdWString()});
    } catch (const std::exception&) {
        setStatus([] { return tr("Comparison failed: could not start the request."); });
        return false;
    }
    attempted_ = QFileInfo(absolute).fileName();
    if (attempted_.isEmpty()) attempted_ = QDir::toNativeSeparators(absolute);
    cancelling_ = false;
    cancel_->setEnabled(true);
    timer_->start();
    poll();
    return true;
}

void ComparisonPanel::cancel()
{
    if (attempted_.isEmpty() || cancelling_) return;
    session_.cancel();
    cancelling_ = true;
    cancel_->setEnabled(false);
    setStatus([name = attempted_] { return tr("Cancelling comparison: %1").arg(name); });
}

void ComparisonPanel::focusTable()
{
    table_->setFocus(Qt::OtherFocusReason);
}

void ComparisonPanel::setStatus(std::function<QString()> render)
{
    statusText_ = std::move(render);
    const auto text = statusText_();
    if (status_->text() != text) status_->setText(text);
}

void ComparisonPanel::poll()
{
    auto update = session_.poll();
    if (update.outcome) {
        const auto& outcome = *update.outcome;
        if (outcome.snapshot) {
            model_->replace(outcome.snapshot);
            showPath(*path_b_, QDir::toNativeSeparators(QString::fromStdWString(outcome.snapshot->b.path.wstring())));
            updatePage();
            setStatus([p = outcome.import.progress] {
                const auto summary = p.lines == 0 ? tr("B is empty.") : tr("%1 accepted in B.").arg(p.accepted);
                return tr("Comparison complete. %1 %2 malformed, %3 unsupported%4.")
                    .arg(summary, QString::number(p.malformed), QString::number(p.unsupported), dropCountSuffix(p));
            });
        } else if (outcome.status == application::ComparisonStatus::cancelled) {
            setStatus([name = attempted_] { return tr("Comparison cancelled: %1").arg(name); });
        } else {
            setStatus([name = attempted_, state = outcome.status, error = outcome.import.status] {
                const auto reason = state == application::ComparisonStatus::import_error
                    ? importErrorMessage(error) : tr("Could not complete the comparison.");
                return tr("Comparison failed: %1 — %2").arg(name, reason);
            });
        }
    } else if (!cancelling_ && !attempted_.isEmpty()) {
        switch (update.phase) {
        case application::ComparisonPhase::waiting:
            setStatus([name = attempted_] { return tr("Waiting to import B: %1").arg(name); });
            break;
        case application::ComparisonPhase::importing:
            setStatus([name = attempted_] { return tr("Importing B: %1").arg(name); });
            break;
        case application::ComparisonPhase::comparing:
            setStatus([name = attempted_, scanned = update.scanned] {
                return tr("Comparing A and B: %1 frames scanned · B: %2").arg(QString::number(scanned), name);
            });
            break;
        }
    }
    if (!session_.active()) {
        if (cancelling_) setStatus([name = attempted_] { return tr("Comparison cancelled: %1").arg(name); });
        attempted_.clear();
        cancelling_ = false;
        cancel_->setEnabled(false);
        timer_->stop();
    }
}

void ComparisonPanel::updatePage()
{
    const int pages = model_->pageCount();
    const QSignalBlocker blocker(page_);
    page_->setRange(1, std::max(1, pages));
    page_->setValue(model_->page() + 1);
    page_->setEnabled(pages > 1);
    updateRange();
    table_->scrollToTop();
    if (model_->rowCount()) table_->selectRow(0);
    updateSources();
}

void ComparisonPanel::updateRange()
{
    const int first = model_->firstGroup();
    range_->setText(model_->groupCount() == 0 ? tr("0 groups") :
        tr("Groups %1–%2 of %3").arg(first + 1).arg(first + model_->rowCount()).arg(model_->groupCount()));
}

void ComparisonPanel::updateSources()
{
    const auto rows = table_->selectionModel()->selectedRows();
    const auto* snapshot = model_->snapshot();
    if (!snapshot || rows.isEmpty()) {
        source_a_->clear();
        source_b_->clear();
        return;
    }
    const auto& group = model_->groupAt(rows.first().row());
    source_a_->setText(sourceText(QStringLiteral("A"), path_a_->text(), *snapshot->a.log, group.a));
    source_b_->setText(sourceText(QStringLiteral("B"), path_b_->text(), *snapshot->b.log, group.b));
}

} // namespace adw::desktop
