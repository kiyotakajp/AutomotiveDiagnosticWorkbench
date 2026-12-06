#include "desktop_language.hpp"
#include "dbc_profile_panel.hpp"
#include "desktop_theme.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

#include <exception>
#include <utility>

namespace adw::desktop {

class BindingIndicator final : public QLabel {
public:
    BindingIndicator() { setContentsMargins(21, 0, 0, 0); }

    void setBound(bool bound)
    {
        bound_ = bound;
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QLabel::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(palette().color(foregroundRole()), 1.5, Qt::SolidLine, Qt::RoundCap));
        painter.translate(8.5, height() / 2.0);
        painter.rotate(-40);
        if (bound_) {
            painter.drawRoundedRect(QRectF(-8, -3, 8, 6), 3, 3);
            painter.drawRoundedRect(QRectF(0, -3, 8, 6), 3, 3);
            painter.drawLine(QPointF(-3, 0), QPointF(3, 0));
        } else {
            painter.drawRoundedRect(QRectF(-8, -3, 6, 6), 3, 3);
            painter.drawRoundedRect(QRectF(2, -3, 6, 6), 3, 3);
        }
    }

private:
    bool bound_{};
};

QString DbcProfilePanel::explanation(const io::DbcLoadIssue& issue)
{
    using enum io::DbcLoadError;
    switch (issue.code) {
    case open_error: return tr("Could not open a regular DBC file.");
    case read_error: return tr("The DBC file could not be read to completion.");
    case file_too_large: return tr("The DBC file exceeds 8 MiB.");
    case line_too_long: return tr("The DBC line exceeds 64 KiB.");
    case definition_limit: return tr("A DBC definition limit was exceeded.");
    case invalid_encoding: return tr("Expected valid UTF-8 DBC text.");
    case syntax_error: return tr("Invalid DBC syntax.");
    case unsupported_directive: return tr("Unsupported DBC directive.");
    case unsupported_attribute: return tr("Unsupported DBC attribute.");
    case invalid_profile: return tr("Invalid DBC definition.");
    case resource_error: return tr("There was not enough memory to load the DBC.");
    case cancelled: return tr("DBC load cancelled.");
    }
    return {};
}

std::variant<application::HashedDbc, io::DbcLoadIssue>
loadHashedDbc(const std::filesystem::path& path, std::stop_token stop)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto result = io::load_dbc(path, {stop, [&hash](std::string_view bytes) {
        hash.addData(QByteArrayView{bytes.data(), static_cast<qsizetype>(bytes.size())});
    }});
    if (auto* loaded = std::get_if<io::LoadedDbc>(&result)) {
        return application::HashedDbc{std::move(*loaded), hash.result().toHex().toStdString()};
    }
    return std::get<io::DbcLoadIssue>(result);
}

DbcProfilePanel::DbcProfilePanel(application::DbcProfileSession::Loader loader, QWidget* parent)
    : QWidget(parent), session_(std::move(loader))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(5);
    auto* commands = new QHBoxLayout;
    auto* label = new QLabel;
    profile_name_ = new QLineEdit;
    profile_name_->setObjectName(QStringLiteral("currentDbcProfile"));

    profile_name_->setReadOnly(true);
    label->setBuddy(profile_name_);
    binding_ = new BindingIndicator;
    binding_->setObjectName(QStringLiteral("dbcBinding"));
    binding_->setTextFormat(Qt::PlainText);
    binding_->setWordWrap(true);
    details_button_ = new QPushButton;
    details_button_->setObjectName(QStringLiteral("toggleDbcDetails"));
    details_button_->setCheckable(true);
    commands->addWidget(label);
    commands->addWidget(profile_name_, 1);
    commands->addWidget(binding_);
    commands->addWidget(details_button_);
    layout->addLayout(commands);

    auto* actions = new QHBoxLayout;
    hint_ = new QLabel;
    hint_->setObjectName(QStringLiteral("dbcWorkflowHint"));
    hint_->setTextFormat(Qt::PlainText);
    hint_->setWordWrap(true);
    hint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    load_ = new FocusRingButton;
    load_->setObjectName(QStringLiteral("loadDbcButton"));
    bind_ = new FocusRingButton;
    bind_->setObjectName(QStringLiteral("bindDbcInterface"));
    inspect_ = new FocusRingButton;
    inspect_->setObjectName(QStringLiteral("inspectDbcSignals"));
    cancel_ = new FocusRingButton;
    cancel_->setObjectName(QStringLiteral("cancelDbcLoad"));
    busy_ = new QProgressBar;
    busy_->setObjectName(QStringLiteral("dbcLoadProgress"));

    busy_->setRange(0, 0);
    busy_->setTextVisible(false);
    busy_->setFixedWidth(64);
    actions->addWidget(hint_, 1);
    actions->addWidget(busy_);
    actions->addWidget(load_);
    actions->addWidget(bind_);
    actions->addWidget(inspect_);
    actions->addWidget(cancel_);
    layout->addLayout(actions);

    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("dbcLoadStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setFocusPolicy(Qt::ClickFocus);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(status_);
    auto* detailsPanel = new QWidget;
    auto* detailsLayout = new QVBoxLayout(detailsPanel);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(4);
    details_ = new QPlainTextEdit;
    details_->setObjectName(QStringLiteral("dbcProfileDetails"));

    details_->setReadOnly(true);
    details_->setMaximumHeight(100);
    unbind_ = new QPushButton;
    unbind_->setObjectName(QStringLiteral("unbindDbcProfile"));

    detailsLayout->addWidget(details_);
    detailsLayout->addWidget(unbind_, 0, Qt::AlignRight);
    layout->addWidget(detailsPanel);
    detailsPanel->hide();

    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &DbcProfilePanel::poll);
    connect(load_, &QPushButton::clicked, this, &DbcProfilePanel::choose);
    connect(cancel_, &QPushButton::clicked, this, &DbcProfilePanel::cancel);
    connect(details_button_, &QPushButton::toggled, detailsPanel, &QWidget::setVisible);
    connect(unbind_, &QPushButton::clicked, this, &DbcProfilePanel::clearBinding);
    connect(bind_, &QPushButton::clicked, this, &DbcProfilePanel::bindSelectedInterface);
    connect(inspect_, &QPushButton::clicked, this, &DbcProfilePanel::inspectRequested);
    bindLanguage(this, [=, this] {
        label->setText(tr("DBC Profile"));
        profile_name_->setAccessibleName(tr("Current DBC profile"));
        profile_name_->setPlaceholderText(tr("No DBC loaded"));
        details_button_->setText(tr("DBC Details"));
        load_->setText(tr("Load DBC…"));
        inspect_->setText(tr("Inspect Signals"));
        cancel_->setText(tr("Cancel DBC Load"));
        busy_->setAccessibleName(tr("DBC load in progress"));
        details_->setAccessibleName(tr("DBC source, SHA-256 and diagnostics"));
        unbind_->setText(tr("Unbind"));
        unbind_->setAccessibleName(tr("Unbind DBC profile"));
        refreshAttempt();
    });
}

void DbcProfilePanel::choose()
{
    if (!canChoose()) {
        return;
    }
    const bool fromLoad = window()->focusWidget() == load_;
    const auto fileName = QFileDialog::getOpenFileName(this, tr("Load DBC Profile"), {},
        tr("DBC profiles (*.dbc)"));
    if (fromLoad) {
        load_->setFocus(Qt::OtherFocusReason);
    }
    if (!fileName.isEmpty()) {
        (void)open(fileName);
    } else {
        attempt_ = {LoadPhase::cancelled, {}, {}};
        refreshAttempt();
    }
}

bool DbcProfilePanel::open(const QString& fileName)
{
    if (fileName.isEmpty() || !isEnabled()) {
        return false;
    }
    const auto* previousFocus = window()->focusWidget();
    const bool ownsFocus = previousFocus == load_ || previousFocus == bind_ || previousFocus == unbind_
        || previousFocus == status_;
    attempt_ = {LoadPhase::loading, QDir::toNativeSeparators(fileName), {}};
    try {
        (void)session_.submit(std::filesystem::path{fileName.toStdWString()});
    } catch (const std::exception&) {
        session_.cancel();
        attempt_.phase = LoadPhase::failed;
        attempt_.diagnostic = [] { return tr("Could not start the DBC load."); };
        refreshAttempt();
        return false;
    }
    refreshAttempt();
    if (ownsFocus && cancel_->isEnabled()) {
        cancel_->setFocus(Qt::OtherFocusReason);
    }
    timer_->start();
    return true;
}

void DbcProfilePanel::cancel()
{
    if (active() && attempt_.phase == LoadPhase::loading) {
        if (window()->focusWidget() == cancel_) {
            // Keep Space inert while Cancel is disabled and the worker is still running.
            status_->setFocus(Qt::OtherFocusReason);
        }
        attempt_.phase = LoadPhase::cancelling;
        session_.cancel();
        refreshAttempt();
    }
}

void DbcProfilePanel::applyAppearance(std::optional<Appearance> appearance)
{
    for (auto* action : {load_, bind_, inspect_, cancel_}) {
        action->applyAppearance(appearance);
    }
}

void DbcProfilePanel::setLogContext(bool importing, LogAvailability availability)
{
    importing_log_ = importing;
    log_availability_ = availability;
    refreshWorkflow();
}

void DbcProfilePanel::setTargetInterface(const QString& interfaceName)
{
    if (selected_interface_ != interfaceName) {
        selected_interface_ = interfaceName;
        refreshWorkflow();
    }
}

void DbcProfilePanel::bindSelectedInterface()
{
    if (bind_->isEnabled()) {
        const bool bindFocused = window()->focusWidget() == bind_;
        bound_interface_ = selected_interface_;
        refreshWorkflow();
        Q_EMIT profileContextChanged();
        if (bindFocused) {
            inspect_->setFocus(Qt::OtherFocusReason);
        }
    }
}

void DbcProfilePanel::clearBinding()
{
    if (!bound_interface_.isEmpty()) {
        bound_interface_.clear();
        refreshWorkflow();
        Q_EMIT profileContextChanged();
    }
}

application::DbcProfilePtr DbcProfilePanel::boundProfile(const QString& interfaceName) const
{
    return !interfaceName.isEmpty() && interfaceName == bound_interface_ ? profile_ : nullptr;
}

QString DbcProfilePanel::waitForBindingHint() const
{
    return attempt_.phase == LoadPhase::cancelling ? tr("Wait for DBC cancellation to finish before binding.")
                                                   : tr("Wait for the DBC load to finish before binding.");
}

QString DbcProfilePanel::missingProfileHint() const
{
    if (selected_interface_.isEmpty() || selected_interface_ == bound_interface_) {
        return {};
    }
    const auto context = !profile_ ? tr("No DBC is available for %1.").arg(selected_interface_)
        : bound_interface_.isEmpty() ? tr("The DBC is unbound.")
        : tr("The selected frame is on %1. The profile is bound to %2.").arg(selected_interface_, bound_interface_);
    if (active()) {
        return tr("%1 %2").arg(context, waitForBindingHint());
    }
    const auto action = profile_ ? tr("Choose Bind to %1 to decode this frame.").arg(selected_interface_)
                                 : tr("Load a DBC to decode raw CAN bytes into signals.");
    return tr("%1 %2").arg(context, action);
}

void DbcProfilePanel::poll()
{
    bool replaced = false;
    if (auto outcome = session_.poll()) {
        if (auto* profile = std::get_if<application::DbcProfilePtr>(&outcome->result)) {
            profile_ = std::move(*profile);
            bound_interface_.clear();
            attempt_.phase = LoadPhase::succeeded;
            replaced = true;
        } else if (auto* issue = std::get_if<io::DbcLoadIssue>(&outcome->result)) {
            attempt_.phase = issue->code == io::DbcLoadError::cancelled ? LoadPhase::cancelled : LoadPhase::failed;
            attempt_.diagnostic = [issue = *issue] {
                const auto message = explanation(issue);
                return issue.line ? tr("Line %1 · %2").arg(issue.line).arg(message) : message;
            };
        } else {
            attempt_.phase = LoadPhase::failed;
            attempt_.diagnostic = [error = std::get<application::DbcSessionError>(outcome->result)] {
                return error == application::DbcSessionError::start_failed ? tr("Could not start the DBC load.")
                    : tr("The background DBC load could not complete.");
            };
        }
    }
    if (session_.active()) {
        return;
    }
    if (attempt_.phase == LoadPhase::cancelling) {
        attempt_.phase = LoadPhase::cancelled;
    }
    const auto* previousFocus = window()->focusWidget();
    const bool restoreFocus = previousFocus == cancel_ || previousFocus == status_
        || (replaced && previousFocus == inspect_);
    timer_->stop();
    refreshAttempt();
    if (replaced) {
        Q_EMIT profileContextChanged();
    }
    if (restoreFocus && isEnabled()) {
        (replaced && bind_->isEnabled() ? bind_ : load_)->setFocus(Qt::OtherFocusReason);
    }
    Q_EMIT becameIdle();
}

void DbcProfilePanel::refreshAttempt()
{
    QString description;
    StatusTone tone = StatusTone::neutral;
    const auto file = QFileInfo(attempt_.path).fileName();
    switch (attempt_.phase) {
    case LoadPhase::idle:
        break;
    case LoadPhase::loading:
        description = tr("Loading and validating %1…").arg(file);
        break;
    case LoadPhase::cancelling:
        description = tr("Cancelling DBC load · %1…").arg(file);
        break;
    case LoadPhase::succeeded:
        description = tr("DBC loaded · %1 messages · %2 notices · %3")
            .arg(profile_->data.loaded.profile.message_count()).arg(profile_->data.loaded.notices.size()).arg(file);
        tone = StatusTone::success;
        break;
    case LoadPhase::failed:
        description = profile_ ? tr("Load failed · %1 Previous DBC retained. File: %2").arg(attempt_.diagnostic(), file)
                               : tr("Load failed · %1 File: %2").arg(attempt_.diagnostic(), file);
        tone = StatusTone::error;
        break;
    case LoadPhase::cancelled:
        description = file.isEmpty() ? tr("DBC file selection cancelled.") : tr("DBC load cancelled · %1.").arg(file);
        if (profile_) {
            description = tr("%1 Previous DBC retained.").arg(description);
        }
        break;
    }
    DesktopTheme::setStatus(*status_, description, tone);
    status_->setToolTip(attempt_.path.isEmpty() ? description : tr("%1\n%2").arg(description, attempt_.path));
    status_->setVisible(!description.isEmpty());

    QStringList lines;
    if (profile_) {
        const auto path = QDir::toNativeSeparators(QString::fromStdWString(profile_->source.wstring()));
        profile_name_->setText(QFileInfo(path).fileName());
        profile_name_->setCursorPosition(0);
        profile_name_->setToolTip(path);
        lines << tr("Source: %1").arg(path) << tr("SHA-256: %1").arg(QString::fromStdString(profile_->data.sha256));
        for (const auto& notice : profile_->data.loaded.notices) {
            const auto message = notice.code == io::DbcNoticeCode::unresolved_value_labels
                ? tr("Unresolved VAL_ reference. The affected message is unsupported.")
                : tr("Accepted the final complete VAL_ at EOF without a terminator.");
            lines << tr("Line %1 · %2").arg(notice.line).arg(message);
        }
    }
    if (!description.isEmpty()) {
        if (!attempt_.path.isEmpty()) {
            lines << tr("Last attempt: %1").arg(attempt_.path);
        }
        lines << description;
    }
    const auto details = lines.join(QLatin1Char('\n'));
    if (details != details_->toPlainText()) {
        details_->setPlainText(details);
    }
    details_button_->setEnabled(!details.isEmpty());
    refreshWorkflow();
    Q_EMIT loadStateChanged();
}

void DbcProfilePanel::refreshWorkflow()
{
    const bool busy = active();
    const bool selected = !selected_interface_.isEmpty();
    const bool inspect = selected && selected_interface_ == bound_interface_;
    const bool canBind = profile_ && selected && !inspect && !busy;
    DesktopTheme::setStatus(*binding_, !profile_ ? tr("No DBC loaded") : bound_interface_.isEmpty()
        ? tr("Unbound") : tr("Bound to %1").arg(bound_interface_),
        bound_interface_.isEmpty() ? StatusTone::warning : StatusTone::success);
    binding_->setBound(!bound_interface_.isEmpty());
    binding_->setAccessibleName(binding_->text());
    binding_->setVisible(static_cast<bool>(profile_));
    if (importing_log_) {
        hint_->setText(tr("CAN log import in progress. Please wait."));
    } else if (log_availability_ == LogAvailability::no_log) {
        hint_->setText(tr("Open Log to select a CAN frame."));
    } else if (log_availability_ == LogAvailability::empty) {
        hint_->setText(tr("This log has no supported CAN frames. Open another log."));
    } else if (selected && !inspect) {
        hint_->setText(missingProfileHint());
    } else if (busy && !inspect) {
        hint_->setText(waitForBindingHint());
    } else if (!profile_) {
        hint_->setText(tr("Load a DBC to decode raw CAN bytes into signals."));
    } else if (!selected) {
        hint_->setText(bound_interface_.isEmpty() ? tr("Select a frame on the interface to bind.")
                                               : tr("Select a frame on %1 to inspect signals.").arg(bound_interface_));
    } else {
        hint_->setText(tr("The selected frame on %1 uses the active DBC.").arg(selected_interface_));
    }
    auto buttonInterface = selected_interface_;
    buttonInterface.replace(QLatin1Char('&'), QStringLiteral("&&"));
    bind_->setText(selected ? tr("Bind to %1").arg(buttonInterface) : tr("Bind to Selected Interface"));
    bind_->setAccessibleName(selected ? tr("Bind to %1").arg(selected_interface_) : bind_->text());
    bind_->setEnabled(canBind);
    bind_->setVisible(profile_ && !inspect);
    unbind_->setEnabled(!busy && !bound_interface_.isEmpty());
    inspect_->setVisible(inspect);
    busy_->setVisible(busy);
    load_->setEnabled(!busy);
    cancel_->setVisible(busy);
    cancel_->setEnabled(busy && attempt_.phase == LoadPhase::loading);

    const bool loadPrimary = log_availability_ != LogAvailability::no_log && !busy
        && (!profile_ || attempt_.phase == LoadPhase::failed);
    DesktopTheme::setPrimary(*load_, loadPrimary);
    DesktopTheme::setPrimary(*bind_, !loadPrimary && canBind);
    DesktopTheme::setPrimary(*inspect_, !loadPrimary && !busy && inspect);
    DesktopTheme::setPrimary(*cancel_, cancel_->isEnabled());
}

} // namespace adw::desktop
