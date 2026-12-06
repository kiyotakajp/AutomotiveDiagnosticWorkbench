#include "desktop_language.hpp"
#include "signal_plot_panel.hpp"
#include "frame_display.hpp"
#include "signal_plot_view.hpp"
#include "threshold_dialog.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <ranges>

namespace adw::desktop {
namespace {

QLineEdit* field(const QString& objectName)
{
    auto* edit = new QLineEdit;
    edit->setObjectName(objectName);
    edit->setReadOnly(true);
    edit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    static_assert(std::in_range<int>(2 * io::dbc_max_line_bytes));
    edit->setMaxLength(static_cast<int>(2 * io::dbc_max_line_bytes));
    return edit;
}

QPushButton* button(const QString& objectName, const QString& text = {})
{
    auto* command = new QPushButton(text);
    command->setObjectName(objectName);
    return command;
}

QString errorText(const application::TimeSeriesSnapshotResult& result)
{
    if (const auto* input = std::get_if<application::TimeSeriesInputError>(&result)) {
        using enum application::TimeSeriesInputError;
        switch (*input) {
        case missing_log: return SignalPlotPanel::tr("Source log unavailable");
        case missing_profile: return SignalPlotPanel::tr("DBC profile unavailable");
        case unbound_profile:
        case interface_mismatch: return SignalPlotPanel::tr("DBC is not bound to this interface");
        }
    }
    using enum core::TimeSeriesError;
    switch (std::get<core::TimeSeriesError>(result)) {
    case cancelled: return SignalPlotPanel::tr("Plot cancelled");
    case resource_error: return SignalPlotPanel::tr("Not enough memory or worker resources");
    case unknown_message:
    case unknown_signal:
    case invalid_selection: return SignalPlotPanel::tr("Signal definition unavailable");
    case invalid_source:
    case frame_index_limit: return SignalPlotPanel::tr("Source log could not be read");
    case decoder_inconsistent: return SignalPlotPanel::tr("Inconsistent DBC result");
    }
    return {};
}

void fill(QLineEdit* edit, const QString& text)
{
    edit->setText(text);
    edit->setCursorPosition(0);
    edit->setToolTip(text);
}

} // namespace

SignalPlotPanel::SignalPlotPanel(application::TimeSeriesSession::Builder builder, QWidget* parent, QMenu* languageMenu)
    : QWidget(parent), session_(std::move(builder))
{
    setObjectName(QStringLiteral("signalPlotPanel"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 3, 4, 3);
    layout->setSpacing(4);
    auto* header = new QHBoxLayout;
    title_ = field(QStringLiteral("plotTitle"));
    collapse_ = button(QStringLiteral("collapsePlot"));
    collapse_->setCheckable(true);
    close_ = button(QStringLiteral("closePlot"));
    selector_ = new QComboBox;
    selector_->setObjectName(QStringLiteral("activePlotSignal"));

    selector_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    remove_ = button(QStringLiteral("removePlotSignal"));
    header->addWidget(selector_);
    header->addWidget(title_, 1);
    header->addWidget(remove_);
    connect(selector_, &QComboBox::activated, this, [this](int row) { activate(row); });
    connect(remove_, &QPushButton::clicked, this, &SignalPlotPanel::removeActive);
    header->addWidget(collapse_);
    header->addWidget(close_);
    layout->addLayout(header);

    body_ = new QWidget;
    auto* bodyLayout = new QVBoxLayout(body_);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(3);
    auto* state = new QHBoxLayout;
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("plotStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    status_->setWordWrap(true);
    progress_ = new QProgressBar;

    progress_->setRange(0, 0);
    progress_->setMaximumWidth(105);
    cancel_ = button(QStringLiteral("cancelPlot"));
    retry_ = button(QStringLiteral("retryPlot"));
    state->addWidget(status_, 1);
    state->addWidget(progress_);
    state->addWidget(cancel_);
    state->addWidget(retry_);
    bodyLayout->addLayout(state);

    view_ = new SignalPlotView;
    primary_ = view_;
    laneLayout_ = new QVBoxLayout;
    laneLayout_->setSpacing(1);
    laneLayout_->addWidget(primary_, 1);
    bodyLayout->addLayout(laneLayout_, 1);
    tools_ = new QWidget;
    auto* plotTools = new QHBoxLayout(tools_);
    plotTools->setContentsMargins(0, 0, 0, 0);
    auto* zoomIn = button(QStringLiteral("plotZoomIn"), QStringLiteral("+"));
    auto* zoomOut = button(QStringLiteral("plotZoomOut"), QStringLiteral("−"));
    auto* fit = button(QStringLiteral("plotFit"));

    for (auto* control : {zoomIn, zoomOut, fit}) {
        control->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        plotTools->addWidget(control);
    }
    hint_ = new QLabel;
    hint_->setObjectName(QStringLiteral("plotSourceHint"));
    hint_->setWordWrap(true);
    hint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    plotTools->addWidget(hint_, 1);
    bodyLayout->addWidget(tools_);

    auto* card = new QHBoxLayout;
    time_ = field(QStringLiteral("plotPointTime"));
    value_ = field(QStringLiteral("plotPointValue"));
    location_ = field(QStringLiteral("plotPointSource"));
    card->addWidget(time_, 2);
    card->addWidget(value_, 1);
    card->addWidget(location_, 1);
    bodyLayout->addLayout(card);
    auto* actions = new QHBoxLayout;
    go_ = button(QStringLiteral("goToPlotSource"));
    clear_filters_ = button(QStringLiteral("clearFiltersForPlotSource"));
    actions->addWidget(go_);
    actions->addWidget(clear_filters_);
    eventButton_ = button(QStringLiteral("openThresholdEvents"));
    actions->addWidget(eventButton_);
    events_ = new ThresholdDialog(this, languageMenu);
    connect(eventButton_, &QPushButton::clicked, this, [this] {
        events_->show();
        events_->raise();
        events_->activateWindow();
    });
    connect(events_, &QDialog::finished, this, [this] { eventButton_->setFocus(Qt::OtherFocusReason); });
    connect(events_, &ThresholdDialog::showFrame, this, [this](core::FrameIndex index) {
        monitorSelection(index);
        Q_EMIT sourceRequested(true, false);
    });
    actions->addStretch();
    bodyLayout->addLayout(actions);
    layout->addWidget(body_, 1);

    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &SignalPlotPanel::poll);
    connect(zoomIn, &QPushButton::clicked, this, [this] { view_->zoom(true); });
    connect(zoomOut, &QPushButton::clicked, this, [this] { view_->zoom(false); });
    connect(fit, &QPushButton::clicked, this, [this] { view_->fit(); });
    connect(close_, &QPushButton::clicked, this, &SignalPlotPanel::closeRequested);
    connect(collapse_, &QPushButton::toggled, this, &SignalPlotPanel::collapse);
    connectView(primary_);
    connect(go_, &QPushButton::clicked, this, [this] { Q_EMIT sourceRequested(true, false); });
    connect(clear_filters_, &QPushButton::clicked, this, [this] { Q_EMIT sourceRequested(true, true); });
    connect(retry_, &QPushButton::clicked, this, &SignalPlotPanel::start);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        session_.cancel();
        cancel_->setEnabled(false);
        setStatus([] { return tr("Cancelling…"); });
    });
    bindLanguage(this, [=, this] {
        setAccessibleName(tr("Signal plot panel"));
        title_->setAccessibleName(tr("Plotted signal and CAN source"));
        close_->setText(tr("Close Plot"));
        selector_->setAccessibleName(tr("Active plotted signal"));
        remove_->setText(tr("Remove signal"));
        progress_->setAccessibleName(tr("Plot preparation progress"));
        cancel_->setText(tr("Cancel"));
        retry_->setText(tr("Retry"));
        fit->setText(tr("Fit"));
        zoomIn->setAccessibleName(tr("Zoom in on signal plot"));
        zoomOut->setAccessibleName(tr("Zoom out of signal plot"));
        fit->setAccessibleName(tr("Fit full signal plot"));
        time_->setAccessibleName(tr("Plot point timestamp"));
        value_->setAccessibleName(tr("Plot point physical value or diagnostic"));
        location_->setAccessibleName(tr("Plot point CAN source frame and file line"));
        go_->setText(tr("Go to Source Frame"));
        clear_filters_->setText(tr("Clear Filters and Show Frame"));
        eventButton_->setText(tr("Threshold events…"));
        refreshLanguage();
    });
    dismiss();
}

void SignalPlotPanel::open(application::TimeSeriesRequest request, core::FrameIndex frame)
{
    resetLanes();
    prepare(std::move(request), frame);
}

bool SignalPlotPanel::canAdd() const
{
    return !lanes_.empty() && snapshot_ && !current_ && lanes_.size() < 4;
}

void SignalPlotPanel::add(application::TimeSeriesRequest request, core::FrameIndex frame)
{
    if (!canAdd() || request.log != request_->log || request.profile != request_->profile) {
        return;
    }
    for (int n = 0; n < static_cast<int>(lanes_.size()); ++n) {
        if (lanes_[n].request == request) {
            lanes_[n].lastFrame = frame;
            activate(n);
            return;
        }
    }
    prepare(std::move(request), frame);
}

void SignalPlotPanel::prepare(application::TimeSeriesRequest request, core::FrameIndex frame)
{
    request_ = std::move(request);
    initial_ = frame;
    const auto& [interface_name, message, signal_name] = request_->selection;
    unit_.clear();
    if (const auto* definition = request_->profile ? request_->profile->data.loaded.profile.definition(message) : nullptr) {
        const auto signal = std::ranges::find(definition->signals, signal_name, &core::DbcSignalDefinition::name);
        if (signal != definition->signals.end()) {
            unit_ = QString::fromStdString(signal->unit);
        }
    }
    fill(title_, plotTitle(*request_, unit_));
    view_ = lanes_.empty() ? primary_ : new SignalPlotView;
    auto* label = new QLabel(title_->text());
    label->setTextFormat(Qt::PlainText);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (view_ == primary_) {
        laneLayout_->insertWidget(0, label);
    } else {
        connectView(view_);
        laneLayout_->addWidget(label);
        laneLayout_->addWidget(view_, 1);
    }
    view_->setAccessibleName(title_->text());
    active_ = static_cast<int>(lanes_.size());
    lanes_.push_back({view_, label, *request_, title_->text(), unit_, {}, frame});
    selector_->addItem(title_->text());
    selector_->setCurrentIndex(active_);
    show();
    collapse_->setChecked(false);
    start();
}

QString SignalPlotPanel::plotTitle(const application::TimeSeriesRequest& request, const QString& unit)
{
    const auto& [interface_name, message, signal_name] = request.selection;
    const auto title = tr("%1 · %2 · %3 %4")
        .arg(QString::fromStdString(signal_name), QString::fromStdString(interface_name),
             message.format == core::CanIdFormat::standard ? tr("Standard") : tr("Extended"),
             display_can_id(message.id, message.format));
    return unit.isEmpty() ? title : title + QStringLiteral(" · ") + unit;
}

void SignalPlotPanel::refreshLanguage()
{
    collapse_->setText(collapse_->isChecked() ? tr("Expand") : tr("Collapse"));
    for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
        auto& lane = lanes_[i];
        lane.title = plotTitle(lane.request, lane.unit);
        lane.label->setText(lane.title);
        lane.view->setAccessibleName(lane.title);
        selector_->setItemText(i, lane.title);
        if (i == active_) fill(title_, lane.title);
    }
    events_->setContext(snapshot_, title_->text(), unit_);
    if (status_text_) {
        const auto text = status_text_();
        status_->setText(text);
        status_->setToolTip(text);
    }
    const bool hidden = !clear_filters_->isHidden();
    updateCard();
    setSourceHidden(hidden);
    if (snapshot_ && !source()) hint_->setText(tr("The selected frame has no point for this signal."));
}

void SignalPlotPanel::refreshControls()
{
    eventButton_->setEnabled(snapshot_ && !snapshot_->series.samples.empty() && !current_);
    events_->setContext(snapshot_, title_->text(), unit_);
    const bool multi = lanes_.size() > 1;
    selector_->setVisible(multi);
    selector_->setEnabled(!current_ && snapshot_);
    remove_->setVisible(multi);
    Q_EMIT comparisonAvailable(canAdd());
    for (const auto& lane : lanes_) {
        lane.label->setVisible(multi);
        lane.view->setEnabled(!current_);
    }
}

void SignalPlotPanel::connectView(SignalPlotView* view)
{
    connect(view, &SignalPlotView::viewportChanged, this, [this, view] {
        for (auto& lane : lanes_) {
            if (lane.view != view && lane.snapshot) {
                lane.view->setTimeline(view->timeline(), view->viewport());
            }
        }
    });
    connect(view, &SignalPlotView::pointChosen, this, [this, view] {
        if (current_) {
            return;
        }
        for (int n = 0; n < static_cast<int>(lanes_.size()); ++n) {
            if (lanes_[n].view == view) {
                if (const auto item = view->selection()) {
                    lanes_[n].lastFrame = view->sourceIndex(*item);
                }
                if (active_ == n) {
                    updateCard();
                    Q_EMIT sourceRequested(false, false);
                } else {
                    activate(n);
                }
                return;
            }
        }
    });
}

void SignalPlotPanel::synchronizeTime()
{
    std::optional<SignalPlotView::Interval> bounds;
    for (auto& lane : lanes_) {
        if (!lane.snapshot || (lane.snapshot->series.samples.empty() && lane.snapshot->series.gaps.empty())) {
            continue;
        }
        const auto range = lane.view->dataExtent();
        bounds = bounds ? SignalPlotView::Interval{std::min(bounds->first, range.first),
                                                   std::max(bounds->last, range.last)} : range;
    }
    if (bounds) {
        for (auto& lane : lanes_) {
            std::vector<const application::TimeSeriesSnapshot*> peers;
            for (const auto& peer : lanes_) {
                if (peer.snapshot && peer.view != lane.view && !lane.unit.isEmpty() && peer.unit == lane.unit) {
                    peers.push_back(peer.snapshot.get());
                }
            }
            lane.view->setScalePeers(std::move(peers));
            lane.view->setTimeline(*bounds, *bounds);
        }
    }
}

void SignalPlotPanel::activate(int index)
{
    auto& lane = lanes_.at(index);
    if (!lane.snapshot) {
        return;
    }
    active_ = index;
    selector_->setCurrentIndex(index);
    request_ = lane.request;
    snapshot_ = lane.snapshot;
    unit_ = lane.unit;
    view_ = lane.view;
    fill(title_, lane.title);
    showSampleCounts();
    if (lane.lastFrame) {
        view_->selectFrame(*lane.lastFrame);
    }
    updateCard();
    refreshControls();
    Q_EMIT sourceChanged();
    if (source()) {
        Q_EMIT sourceRequested(false, false);
    }
}

void SignalPlotPanel::removeActive()
{
    if (lanes_.size() < 2) {
        return;
    }
    session_.invalidate();
    current_.reset();
    for (auto& remaining : lanes_) {
        remaining.view->setScalePeers({});
    }
    auto& lane = lanes_[active_];
    lane.view->setSeries(nullptr);
    lane.view->hide();
    if (lane.view != primary_) {
        delete lane.view;
    }
    delete lane.label;
    lanes_.erase(lanes_.begin() + active_);
    selector_->removeItem(active_);
    retry_->hide();
    cancel_->hide();
    progress_->hide();
    activate(std::min(active_, static_cast<int>(lanes_.size()) - 1));
    tools_->show();
    synchronizeTime();
}

void SignalPlotPanel::resetLanes()
{
    for (auto& lane : lanes_) {
        lane.view->setScalePeers({});
    }
    for (auto& lane : lanes_) {
        lane.view->setSeries(nullptr);
        if (lane.view != primary_) {
            delete lane.view;
        }
        delete lane.label;
    }
    lanes_.clear();
    selector_->clear();
    view_ = primary_;
    view_->hide();
    active_ = 0;
    refreshControls();
}

void SignalPlotPanel::start()
{
    if (!request_) {
        return;
    }
    clearSeries();
    setStatus([] { return tr("Preparing signal series…"); });
    progress_->show();
    cancel_->setEnabled(true);
    cancel_->show();
    retry_->hide();
    current_ = session_.submit(*request_);
    refreshControls();
    timer_->start();
}

void SignalPlotPanel::dismiss()
{
    invalidateRequest();
    hide();
}

void SignalPlotPanel::invalidateRequest()
{
    // Keep polling even when hidden so the session can release the finished job.
    session_.invalidate();
    request_.reset();
    current_.reset();
    initial_.reset();
    resetLanes();
    clearSeries();
}

void SignalPlotPanel::contextChanged(const std::shared_ptr<const application::CanLog>& log,
                                     const application::DbcProfilePtr& profile)
{
    if (!request_ || (request_->log == log && request_->profile == profile)) {
        return;
    }
    const auto previous = request_->profile ? QString::fromStdWString(request_->profile->source.filename().wstring()) : QString{};
    invalidateRequest();
    progress_->hide();
    cancel_->hide();
    retry_->hide();
    setStatus([previous] {
        return tr("Plot unavailable. The log or DBC binding changed (%1). Choose a signal again.").arg(previous);
    });
}

void SignalPlotPanel::clearSeries()
{
    view_->setSeries(nullptr);
    snapshot_.reset();
    events_->setContext({}, {}, {});
    eventButton_->setEnabled(false);
    view_->hide();
    tools_->hide();
    updateCard();
}

void SignalPlotPanel::setStatus(std::function<QString()> render)
{
    status_text_ = std::move(render);
    const auto text = status_text_();
    status_->setText(text);
    status_->setToolTip(text);
}

void SignalPlotPanel::showSampleCounts()
{
    setStatus([samples = snapshot_->series.samples.size(), gaps = snapshot_->series.gaps.size()] {
        return samples ? tr("%1 samples · %2 gaps").arg(samples).arg(gaps)
                       : tr("No numeric samples · %1 gaps").arg(gaps);
    });
}

void SignalPlotPanel::poll()
{
    if (auto outcome = session_.poll(); outcome && outcome->id == current_ && request_) {
        current_.reset();
        progress_->hide();
        cancel_->hide();
        if (auto* ready = std::get_if<application::TimeSeriesSnapshot>(&outcome->result)) {
            snapshot_ = std::make_shared<const application::TimeSeriesSnapshot>(std::move(*ready));
            const auto& series = snapshot_->series;
            showSampleCounts();
            view_->setSeries(&*snapshot_, unit_);
            view_->setVisible(!series.samples.empty() || !series.gaps.empty());
            tools_->setVisible(view_->isVisibleTo(body_));
            lanes_[active_].snapshot = snapshot_;
            synchronizeTime();
            if (initial_) {
                view_->selectFrame(*initial_);
            }
            if (series.samples.empty() && !series.gaps.empty() && !view_->selection()) {
                view_->selectFrame(series.gaps.front().frame_index);
            }
            updateCard();
            Q_EMIT sourceChanged();
            refreshControls();
        } else {
            const auto file = request_->profile ? QString::fromStdWString(request_->profile->source.filename().wstring()) : QString{};
            setStatus([error = std::move(outcome->result), file] {
                return tr("%1 · %2").arg(errorText(error), file.isEmpty() ? tr("No DBC profile") : file);
            });
            retry_->show();
        }
    }
    if (!session_.active()) {
        timer_->stop();
    }
}

void SignalPlotPanel::monitorSelection(core::FrameIndex frame)
{
    initial_ = frame;
    if (snapshot_) {
        view_->selectFrame(frame);
        updateCard();
        if (!source()) {
            hint_->setText(tr("The selected frame has no point for this signal."));
        }
    }
}

std::optional<core::FrameIndex> SignalPlotPanel::source() const
{
    if (const auto item = view_->selection()) {
        return view_->sourceIndex(*item);
    }
    return {};
}

void SignalPlotPanel::updateCard()
{
    const auto frame = source();
    QString stamp, value, location;
    if (frame) {
        lanes_[active_].lastFrame = *frame;
        const auto& record = snapshot_->log->at(*frame);
        const auto when = record.frame.timestamp;
        const auto origin = snapshot_->log->at(0).frame.timestamp;
        stamp = tr("%1 s").arg(display_timestamp(when));
        if (origin.count() != 0) {
            stamp += tr(" · Relative %1 s").arg(display_relative_timestamp(when, origin));
        }
        const auto item = *view_->selection();
        if (item.gap) {
            value = gapDescription(snapshot_->series.gaps[item.row]);
        } else {
            value = QString::number(snapshot_->series.samples[item.row].physical, 'g', QLocale::FloatingPointShortest);
            if (!unit_.isEmpty()) {
                value += QStringLiteral(" ") + unit_;
            }
        }
        location = tr("Frame %1 · Line %2").arg(static_cast<qulonglong>(*frame) + 1).arg(record.line_number);
    }
    fill(time_, stamp);
    fill(value_, value);
    fill(location_, location);
    setSourceHidden(false);
}

void SignalPlotPanel::setSourceHidden(bool hidden)
{
    const auto frame = source();
    hint_->setText(frame && hidden ? tr("Frame %1 is hidden by the applied filters.").arg(static_cast<qulonglong>(*frame) + 1)
                                  : QString{});
    go_->setEnabled(frame.has_value() && !hidden);
    go_->setVisible(!frame || !hidden);
    clear_filters_->setVisible(frame && hidden);
}

void SignalPlotPanel::collapse(bool collapsed)
{
    body_->setVisible(!collapsed);
    collapse_->setText(collapsed ? tr("Expand") : tr("Collapse"));
    setSizePolicy(QSizePolicy::Expanding, collapsed ? QSizePolicy::Maximum : QSizePolicy::Preferred);
    layout()->activate();
    updateGeometry();
    Q_EMIT collapseChanged(collapsed);
}

QWidget* SignalPlotPanel::focusTarget() const
{
    return view_->isVisible() ? static_cast<QWidget*>(view_) : close_;
}

} // namespace adw::desktop
