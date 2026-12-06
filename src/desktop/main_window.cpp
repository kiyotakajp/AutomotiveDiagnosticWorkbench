#include "desktop_language.hpp"
#include "main_window.hpp"
#include "analysis_widgets.hpp"
#include "can_frame_table_model.hpp"
#include "comparison_panel.hpp"
#include "dbc_profile_panel.hpp"
#include "import_display.hpp"
#include "diagnostic_text.hpp"
#include "localized_result_dialog.hpp"
#include "interval_dialog.hpp"
#include "signal_inspector.hpp"
#include "signal_plot_panel.hpp"

#include <QAction>
#include <QActionGroup>
#include <QCloseEvent>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace adw::desktop {
namespace {

using io::ImportStatus;

class Workspace final : public QWidget {
public:
    using QWidget::QWidget;

    int heightForWidth(int width) const override
    {
        // The scroll area needs the height required for wrapped text. The views
        // can shrink down to their layout minimums and scroll their own rows.
        return layout()->minimumHeightForWidth(width);
    }
};

class StatusContent final : public QWidget {
protected:
    bool event(QEvent* event) override
    {
        const bool handled = QWidget::event(event);
        if (layout() && (event->type() == QEvent::LayoutRequest || event->type() == QEvent::Resize)) {
            // QStatusBar otherwise sizes its permanent row at the layout's preferred width.
            // Use the visible width so a one-line translation only occupies one line.
            const int required = layout()->heightForWidth(width());
            if (required >= 0 && (minimumHeight() != required || maximumHeight() != required)) {
                setFixedHeight(required);
            }
        }
        return handled;
    }
};

QString number(std::uint64_t value)
{
    return QLocale().toString(static_cast<qulonglong>(value));
}

} // namespace

QString importErrorMessage(io::ImportStatus status)
{
    switch (status) {
    case ImportStatus::not_found: return MainWindow::tr("The selected file was not found.");
    case ImportStatus::access_denied: return MainWindow::tr("Access denied. Check permissions or close the application that has locked the file.");
    case ImportStatus::not_regular_file: return MainWindow::tr("Choose a regular file.");
    case ImportStatus::open_error: return MainWindow::tr("The selected file could not be opened.");
    case ImportStatus::read_error: return MainWindow::tr("The file could not be read to completion.");
    case ImportStatus::size_changed: return MainWindow::tr("The file size changed during import. Open a completed capture.");
    case ImportStatus::file_limit: return MainWindow::tr("The file exceeds the %1 MiB limit.").arg(number(io::import_max_bytes / (1024 * 1024)));
    case ImportStatus::frame_limit: return MainWindow::tr("The capture exceeds the %1-frame limit.").arg(number(io::import_max_frames));
    case ImportStatus::resource_error: return MainWindow::tr("There is not enough memory to import this file.");
    case ImportStatus::completed:
    case ImportStatus::cancelled:
        return {};
    }
    return {};
}

namespace {

QString issueText(io::CandumpIssue issue)
{
    using Issue = io::CandumpIssue;
    switch (issue) {
    case Issue::empty_line: return MainWindow::tr("Empty candump line");
    case Issue::line_too_long: return MainWindow::tr("Candump line exceeds the 8192-byte limit");
    case Issue::invalid_timestamp: return MainWindow::tr("Expected a timestamp in (seconds.fraction) with 6 or 9 fractional digits");
    case Issue::timestamp_out_of_range: return MainWindow::tr("Timestamp exceeds the signed 64-bit nanosecond range");
    case Issue::invalid_interface: return MainWindow::tr("Invalid or missing CAN interface name");
    case Issue::invalid_frame: return MainWindow::tr("Invalid or missing compact candump frame");
    case Issue::invalid_identifier: return MainWindow::tr("CAN identifier width, hex digits or value are invalid");
    case Issue::invalid_payload_hex: return MainWindow::tr("Payload contains a non-hexadecimal character");
    case Issue::odd_payload_digits: return MainWindow::tr("Payload must contain two hexadecimal digits per byte");
    case Issue::payload_too_long: return MainWindow::tr("Payload exceeds the limit for its frame format");
    case Issue::unexpected_fields: return MainWindow::tr("Unexpected fields after the candump frame");
    case Issue::can_fd: return MainWindow::tr("CAN FD frames are unsupported");
    case Issue::remote_frame: return MainWindow::tr("CAN remote transmission request (RTR) frames are unsupported");
    case Issue::error_frame: return MainWindow::tr("SocketCAN error frames are unsupported");
    case Issue::can_xl: return MainWindow::tr("CAN XL frames are unsupported");
    case Issue::raw_dlc: return MainWindow::tr("Classical CAN raw DLC extensions are unsupported");
    case Issue::direction_suffix: return MainWindow::tr("Candump direction suffixes are unsupported");
    case Issue::invalid_drop_count: return MainWindow::tr("Invalid candump DROPCOUNT notice");
    }
    return MainWindow::tr("Unknown candump issue");
}

QString filter_error(core::FilterError error)
{
    switch (error) {
    case core::FilterError::identifier: return MainWindow::tr("Enter a hex CAN ID within the selected format's range.");
    case core::FilterError::start_time: return MainWindow::tr("Enter a valid start time in seconds, with up to nine decimal digits.");
    case core::FilterError::end_time: return MainWindow::tr("Enter a valid end time in seconds, with up to nine decimal digits.");
    case core::FilterError::time_order: return MainWindow::tr("The end time must be at or after the start time.");
    case core::FilterError::payload: return MainWindow::tr("Enter up to eight complete hex bytes, for example AA BB.");
    }
    return {};
}

} // namespace

MainWindow::MainWindow() : MainWindow(loadHashedDbc) {}

MainWindow::MainWindow(application::DbcProfileSession::Loader dbcLoader)
    : MainWindow(std::move(dbcLoader), {})
{
}

MainWindow::MainWindow(application::DbcProfileSession::Loader dbcLoader, application::TimeSeriesSession::Builder plotBuilder,
                       application::ComparisonSession::Comparator comparator, application::IntervalSession::Scanner intervalScanner)
{

    resize(QSize(1160, 730).boundedTo(screen()->availableGeometry().size() - QSize(32, 48)));
    setMinimumSize(360, 260);

    auto* fileMenu = menuBar()->addMenu(QString{});
    open_action_ = fileMenu->addAction(QString{});
    open_action_->setObjectName(QStringLiteral("openLogAction"));
    open_action_->setShortcut(QKeySequence::Open);
    comparison_action_ = fileMenu->addAction(QString{});
    comparison_action_->setObjectName(QStringLiteral("openComparisonAction"));
    connect(comparison_action_, &QAction::triggered, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Open Comparison Log B"), {},
            tr("CAN logs (*.candump *.log *.txt);;All files (*)"));
        if (!path.isEmpty()) (void)openComparison(path);
    });
    auto* loadDbcAction = fileMenu->addAction(QString{});
    loadDbcAction->setObjectName(QStringLiteral("loadDbcAction"));
    auto* viewMenu = menuBar()->addMenu(QString{});
    auto* languageMenu = DesktopLanguage::instance().addMenu(*viewMenu);
    auto* inspectorAction = viewMenu->addAction(QString{});
    inspectorAction->setObjectName(QStringLiteral("showSignalInspector"));
    inspectorAction->setCheckable(true);
    inspectorAction->setChecked(true);
    auto* appearanceMenu = viewMenu->addMenu(QString{});
    auto* appearances = new QActionGroup(appearanceMenu);
    const auto addAppearance = [&](const char* label, const QString& name, Appearance appearance) {
        auto* action = appearanceMenu->addAction(QString{});
        bindLanguage(action, [action, label] { action->setText(tr(label)); });
        action->setObjectName(name);
        action->setCheckable(true);
        action->setChecked(appearance_ == appearance);
        appearances->addAction(action);
        connect(action, &QAction::triggered, this, [this, appearance] {
            if (appearance_ != appearance) {
                appearance_ = appearance;
                applyAppearance();
            }
        });
    };
    addAppearance(QT_TR_NOOP("&Graphite"), QStringLiteral("graphiteAppearance"), Appearance::graphite);
    addAppearance(QT_TR_NOOP("&Light"), QStringLiteral("lightAppearance"), Appearance::light);
    auto* systemContrast = appearanceMenu->addAction(QString{});
    systemContrast->setEnabled(false);
    connect(appearanceMenu, &QMenu::aboutToShow, this, [systemContrast] {
        systemContrast->setVisible(DesktopTheme::windowsContrastTheme());
    });

    auto* workspace = new Workspace(this);
    workspace->setObjectName(QStringLiteral("workspace"));
    auto* layout = workspace_layout_ = new QVBoxLayout(workspace);
    auto* scroll = workspace_scroll_ = new QScrollArea;
    scroll->setObjectName(QStringLiteral("workspaceScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(workspace);
    auto* central = new QWidget;
    auto* centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    auto* pinned = new QWidget;
    inspector_header_ = new QHBoxLayout(pinned);
    inspector_header_->setContentsMargins(8, 2, 8, 2);
    inspector_header_->addStretch();
    pinned->hide();
    centralLayout->addWidget(pinned);
    centralLayout->addWidget(scroll, 1);
    setCentralWidget(central);

    auto* commands = new QHBoxLayout;
    open_button_ = new FocusRingButton;
    open_button_->setObjectName(QStringLiteral("openLogButton"));
    cancel_button_ = new QPushButton;
    cancel_button_->setObjectName(QStringLiteral("cancelImportButton"));
    auto* file_label = new QLabel;
    file_path_ = new QLineEdit;
    file_path_->setObjectName(QStringLiteral("loadedLogPath"));
    file_path_->setReadOnly(true);

    commands->addWidget(open_button_);
    commands->addWidget(cancel_button_);
    commands->addWidget(file_label);
    commands->addWidget(file_path_, 1);
    layout->addLayout(commands);

    progress_counts_ = new QLabel;
    progress_counts_->setObjectName(QStringLiteral("importCounts"));
    progress_counts_->setTextFormat(Qt::PlainText);
    progress_counts_->setMinimumWidth(1);
    progress_counts_->setWordWrap(true);
    progress_bar_ = new QProgressBar;
    progress_bar_->setObjectName(QStringLiteral("importProgress"));
    progress_bar_->setMaximumWidth(200);
    progress_bar_->setMinimumWidth(130);

    createExportControls(*fileMenu, *layout);
    fileMenu->addSeparator();
    auto* exitAction = fileMenu->addAction(QString{});
    exitAction->setObjectName(QStringLiteral("exitAction"));
    exitAction->setShortcut(QKeySequence::Quit);
    connect(exitAction, &QAction::triggered, this, &QWidget::close);

    dbc_ = new DbcProfilePanel(dbcLoader ? std::move(dbcLoader) : loadHashedDbc, this);
    layout->addWidget(dbc_);
    DesktopTheme::setPrimary(*open_button_, true);
    connect(loadDbcAction, &QAction::triggered, dbc_, &DbcProfilePanel::choose);
    connect(dbc_, &DbcProfilePanel::becameIdle, this, [this] {
        if (close_when_idle_) {
            close();
        }
    });
    filters_ = new FilterPanel;
    layout->addWidget(filters_);
    auto* tabs = traffic_tabs_ = new QTabWidget;
    tabs->setObjectName(QStringLiteral("trafficTabs"));
    auto* monitor = new QWidget;
    auto* monitor_layout = new QVBoxLayout(monitor);
    monitor_layout->setContentsMargins(5, 4, 5, 4);
    monitor_layout->setSpacing(4);
    tabs->addTab(monitor, QString{});
    statistics_ = new StatisticsPanel;
    tabs->addTab(statistics_, QString{});
    comparison_ = new ComparisonPanel(*comparison_action_, std::move(comparator));
    auto* comparisonScroll = new QScrollArea;
    comparisonScroll->setObjectName(QStringLiteral("comparisonScroll"));
    comparisonScroll->setFrameShape(QFrame::NoFrame);
    comparisonScroll->setWidgetResizable(true);
    comparisonScroll->setWidget(comparison_);
    tabs->addTab(comparisonScroll, QString{});
    auto* split = new QSplitter(Qt::Horizontal);
    split->setObjectName(QStringLiteral("diagnosticWorkspaceSplitter"));
    split->setHandleWidth(8);
    split->setChildrenCollapsible(false);
    tabs->setMinimumWidth(330);
    split->addWidget(tabs);
    plot_split_ = new QSplitter(Qt::Vertical);
    plot_split_->setObjectName(QStringLiteral("signalPlotSplitter"));
    plot_split_->setChildrenCollapsible(false);
    plot_split_->setHandleWidth(8);
    plot_split_->addWidget(split);
    plot_ = new SignalPlotPanel(std::move(plotBuilder), nullptr, languageMenu);
    plot_split_->addWidget(plot_);
    plot_split_->setStretchFactor(0, 3);
    plot_split_->setStretchFactor(1, 2);
    layout->addWidget(plot_split_, 1);

    auto* pages = new QHBoxLayout;
    frame_range_ = new QLabel;
    frame_range_->setObjectName(QStringLiteral("frameRange"));
    first_page_ = new QPushButton(QStringLiteral("«"));
    first_page_->setObjectName(QStringLiteral("firstFramePage"));
    previous_page_ = new QPushButton(QStringLiteral("‹"));
    previous_page_->setObjectName(QStringLiteral("previousFramePage"));
    next_page_ = new QPushButton(QStringLiteral("›"));
    next_page_->setObjectName(QStringLiteral("nextFramePage"));
    last_page_ = new QPushButton(QStringLiteral("»"));
    last_page_->setObjectName(QStringLiteral("lastFramePage"));
    page_number_ = new QSpinBox;
    page_number_->setObjectName(QStringLiteral("framePage"));
    page_number_->setKeyboardTracking(false);
    page_number_->setMinimumWidth(64);
    auto* page_label = new QLabel;
    page_label->setBuddy(page_number_);
    for (auto* button : {first_page_, previous_page_, next_page_, last_page_}) {
        button->setFixedWidth(34);
    }
    frame_range_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    pages->addWidget(frame_range_, 1);
    pages->addWidget(first_page_);
    pages->addWidget(previous_page_);
    pages->addWidget(page_label);
    pages->addWidget(page_number_);
    pages->addWidget(next_page_);
    pages->addWidget(last_page_);
    table_ = new FrameTableView;
    table_->setMinimumHeight(116);
    table_->setObjectName(QStringLiteral("frameTable"));
    model_ = new CanFrameTableModel(table_);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setTabKeyNavigation(false);
    table_->setShowGrid(false);
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);

    table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    monitor_layout->addWidget(table_, 1);
    monitor_layout->addLayout(pages);

    interval_ = new IntervalDialog(this, *languageMenu, std::move(intervalScanner));
    connect(interval_, &IntervalDialog::measurementReady, this, &MainWindow::observedIntervalReady);
    connect(interval_, &IntervalDialog::scanFinished, this, [this] {
        if (interval_owns_status_) statusBar()->showMessage(interval_->statusText());
    });
    connect(interval_, &QDialog::finished, this, [this] {
        table_->setFocus(Qt::OtherFocusReason);
        statusBar()->showMessage(operation_text_());
    });
    auto* monitorMenu = menuBar()->addMenu(QString{});
    mark_start_ = monitorMenu->addAction(QString{});
    mark_start_->setObjectName(QStringLiteral("markIntervalStartAction"));
    mark_start_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_1));
    mark_end_ = monitorMenu->addAction(QString{});
    mark_end_->setObjectName(QStringLiteral("markIntervalEndAction"));
    mark_end_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_2));
    show_interval_ = monitorMenu->addAction(QString{});
    show_interval_->setObjectName(QStringLiteral("showObservedIntervalAction"));
    table_->addActions({mark_start_, mark_end_, show_interval_});
    table_->setContextMenuPolicy(Qt::ActionsContextMenu);
    connect(mark_start_, &QAction::triggered, this, [this] {
        if (const auto index = selectedFrameIndex()) {
            interval_->markStart(*index);
            showIntervalStatus();
            updateIntervalActions();
        }
    });
    connect(mark_end_, &QAction::triggered, this, [this] {
        if (const auto index = selectedFrameIndex()) {
            interval_->markEnd(*index);
            showIntervalStatus();
        }
    });
    connect(show_interval_, &QAction::triggered, this, [this] {
        interval_->show();
        interval_->raise();
        interval_->activateWindow();
        // The Monitor menu temporarily replaces the current operation's status tip.
        statusBar()->showMessage(operation_text_());
    });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &MainWindow::updateIntervalActions);
    connect(model_, &QAbstractItemModel::modelReset, this, &MainWindow::updateIntervalActions);
    connect(tabs, &QTabWidget::currentChanged, this, &MainWindow::updateIntervalActions);

    auto* diagnostics = new LocalizedResultDialog(this, languageMenu);
    diagnostics->setObjectName(QStringLiteral("importDiagnosticsDialog"));
    diagnostics->resize(640, 300);
    auto* diagnostic_layout = new QVBoxLayout(diagnostics);
    diagnostic_layout->setSpacing(7);
    diagnostic_summary_ = new QLabel;
    diagnostic_summary_->setObjectName(QStringLiteral("diagnosticsSummary"));
    diagnostic_summary_->setWordWrap(true);
    diagnostic_summary_->setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
    diagnostic_summary_->setFocusPolicy(Qt::StrongFocus);
    diagnostic_layout->addWidget(diagnostic_summary_);
    diagnostic_hint_ = new QLabel;
    diagnostic_hint_->setObjectName(QStringLiteral("diagnosticsHint"));
    diagnostic_hint_->setWordWrap(true);
    diagnostic_hint_->setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
    diagnostic_hint_->setFocusPolicy(Qt::StrongFocus);
    diagnostic_hint_->hide();
    diagnostic_layout->addWidget(diagnostic_hint_);
    diagnostic_details_ = new DiagnosticText;
    diagnostic_details_->setObjectName(QStringLiteral("diagnosticsDetails"));
    diagnostic_details_->setReadOnly(true);
    diagnostic_details_->setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
    diagnostic_details_->setTabChangesFocus(true);
    diagnostic_details_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diagnostic_layout->addWidget(diagnostic_details_);
    auto* diagnosticsButton = new QPushButton;
    diagnosticsButton->setObjectName(QStringLiteral("showImportDiagnostics"));
    auto* diagnosticsAction = viewMenu->addAction(QString{});
    diagnosticsAction->setObjectName(QStringLiteral("showImportDiagnosticsAction"));
    connect(diagnosticsButton, &QPushButton::clicked, diagnosticsAction, &QAction::trigger);
    connect(diagnosticsAction, &QAction::triggered, diagnostics, [this, diagnostics] {
        diagnostics->show();
        diagnostics->raise();
        diagnostics->activateWindow();
        diagnostic_details_->setFocus(Qt::OtherFocusReason);
    });
    inspector_ = new SignalInspector;
    inspector_->setObjectName(QStringLiteral("signalInspector"));
    // Restoring the footer changes the workspace minimum size. Its splitters
    // can finish laying out after the first attempt to reveal the button.
    for (auto* bar : {scroll->horizontalScrollBar(), scroll->verticalScrollBar()}) {
        connect(bar, &QScrollBar::rangeChanged, inspector_, [this] {
            inspector_->revealFocusedSourceCommand(*workspace_scroll_);
        }, Qt::QueuedConnection);
    }
    connect(dbc_, &DbcProfilePanel::loadStateChanged, this, [this, loadDbcAction] {
        loadDbcAction->setEnabled(dbc_->canChoose());
        DesktopTheme::setPrimary(*open_button_, !log_ && !dbc_->active());
        if (const auto index = selectedFrameIndex();
            index && !dbc_->boundProfile(QString::fromStdString(log_->at(*index).frame.interface_name))) {
            inspector_->setProfileHint(dbc_->missingProfileHint());
        }
    });
    split->addWidget(inspector_);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setSizes({790, 380});
    connect(inspectorAction, &QAction::toggled, this, [this](bool visible) {
        inspector_->setVisible(visible);
        updateInspectorHeader();
    });

    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        updateInspector();
        if (!selecting_plot_source_ && plot_->request()) {
            if (const auto frame = selectedFrameIndex()) {
                plot_reveal_.reset();
                plot_->monitorSelection(*frame);
            }
        }
    });
    connect(model_, &QAbstractItemModel::modelAboutToBeReset, this, [this] {
        dbc_->setTargetInterface({});
        inspector_->clear();
    });
    connect(dbc_, &DbcProfilePanel::profileContextChanged, this, [this] {
        updateInspector();
        updatePlotContext();
    });
    connect(dbc_, &DbcProfilePanel::inspectRequested, this, [this, tabs, monitor, inspectorAction] {
        tabs->setCurrentWidget(monitor);
        inspectorAction->setChecked(true);
        inspector_->focusSignals();
        if (auto* focused = inspector_->focusWidget()) {
            workspace_scroll_->ensureWidgetVisible(focused, 0, 8);
        }
    });
    connect(inspector_, &SignalInspector::sourceRequested, this, [this, tabs, monitor] {
        tabs->setCurrentWidget(monitor);
        revealSourceFrame();
    });
    connect(inspector_, &SignalInspector::plotRequested, this, [this] { openPlot(false); });
    connect(inspector_, &SignalInspector::addPlotRequested, this, [this] { openPlot(true); });
    connect(plot_, &SignalPlotPanel::comparisonAvailable, inspector_, &SignalInspector::setComparisonAvailable);
    connect(plot_, &SignalPlotPanel::closeRequested, this, &MainWindow::closePlot);
    connect(plot_, &SignalPlotPanel::sourceRequested, this, &MainWindow::navigatePlotSource);
    connect(plot_, &SignalPlotPanel::sourceChanged, this, &MainWindow::updatePlotSourceVisibility);
    connect(plot_, &SignalPlotPanel::collapseChanged, this, [this](bool collapsed) {
        if (collapsed) {
            expanded_plot_height_ = plot_->height();
        }
        const int height = collapsed ? plot_->sizeHint().height() : expanded_plot_height_;
        plot_->setMaximumHeight(collapsed ? height : QWIDGETSIZE_MAX);
        plot_split_->setSizes({std::max(0, plot_split_->height() - height), height});
    });

    statusBar()->setObjectName(QStringLiteral("operationStatus"));
    auto* statusContent = new StatusContent;
    status_layout_ = new QBoxLayout(QBoxLayout::LeftToRight, statusContent);
    status_layout_->setSizeConstraint(QLayout::SetNoConstraint);
    status_layout_->setContentsMargins(0, 0, 0, 0);
    status_layout_->setSpacing(3);
    auto* message = new QLabel;
    message->setObjectName(QStringLiteral("operationMessage"));
    message->setTextFormat(Qt::PlainText);
    message->setMinimumWidth(1);
    message->setWordWrap(true);
    status_layout_->addWidget(message, 1);
    auto* details = new QHBoxLayout;
    details->setContentsMargins(0, 0, 0, 0);
    contrast_status_ = new QLabel;
    details->addWidget(progress_counts_, 1);
    details->addWidget(progress_bar_);
    details->addWidget(contrast_status_);
    details->addWidget(diagnosticsButton);
    status_layout_->addLayout(details, 1);
    statusBar()->addPermanentWidget(statusContent, 1);
    connect(statusBar(), &QStatusBar::messageChanged, message, &QLabel::setText);
    setOperationStatus([] { return tr("Open a candump log to inspect its CAN frames."); });
    progress_bar_->setRange(0, 100);
    progress_bar_->setValue(0);
    progress_bar_->hide();
    setImportControls(false);
    updatePageControls();
    updateExportActions();

    connect(open_action_, &QAction::triggered, this, &MainWindow::chooseLog);
    connect(open_button_, &QPushButton::clicked, this, &MainWindow::chooseLog);
    connect(cancel_button_, &QPushButton::clicked, this, &MainWindow::cancelImport);
    connect(page_number_, &QSpinBox::valueChanged, this, [this](int page) { showPage(page - 1); });
    connect(first_page_, &QPushButton::clicked, this, [this] { showPage(0); });
    connect(previous_page_, &QPushButton::clicked, this, [this] { showPage(model_->page() - 1); });
    connect(next_page_, &QPushButton::clicked, this, [this] { showPage(model_->page() + 1); });
    connect(last_page_, &QPushButton::clicked, this, [this] { showPage(model_->pageCount() - 1); });
    const auto addPageShortcut = [](QWidget* host, Qt::Key key, QPushButton* button) {
        auto* shortcut = new QShortcut(QKeySequence(Qt::CTRL | key), host, [button] { button->click(); });
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        return shortcut;
    };
    addPageShortcut(monitor, Qt::Key_PageUp, previous_page_);
    addPageShortcut(monitor, Qt::Key_PageDown, next_page_);
    for (QWidget* host : {static_cast<QWidget*>(inspector_), pinned}) {
        auto* previous = addPageShortcut(host, Qt::Key_PageUp, previous_page_);
        auto* next = addPageShortcut(host, Qt::Key_PageDown, next_page_);
        const auto update = [tabs, monitor, previous, next] {
            previous->setEnabled(tabs->currentWidget() == monitor);
            next->setEnabled(tabs->currentWidget() == monitor);
        };
        connect(tabs, &QTabWidget::currentChanged, this, update);
        update();
    }
    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &MainWindow::pollImport);
    analysis_timer_ = new QTimer(this);
    analysis_timer_->setInterval(16);
    connect(analysis_timer_, &QTimer::timeout, this, &MainWindow::pollAnalysis);
    connect(filters_, &FilterPanel::applyRequested, this, &MainWindow::applyFilters);
    connect(filters_, &FilterPanel::clearRequested, this, [this] {
        filters_->reset();
        startAnalysis({});
    });
    connect(filters_, &FilterPanel::cancelRequested, this, &MainWindow::cancelAnalysis);
    connect(filters_, &FilterPanel::edited, this, [this] {
        cancelAnalysis();
        filters_->setStatus([] { return tr("Filters edited. Apply Filters to update the results."); });
    });
    bindLanguage(this, [=, this] {
        setWindowTitle(tr("Automotive Diagnostic Workbench"));
        fileMenu->setTitle(tr("&File"));
        open_action_->setText(tr("&Open CAN Log…"));
        comparison_action_->setText(tr("Open &Comparison Log B…"));
        loadDbcAction->setText(tr("Load &DBC…"));
        viewMenu->setTitle(tr("&View"));
        inspectorAction->setText(tr("Show Signal &Inspector"));
        appearanceMenu->setTitle(tr("&Appearance"));
        systemContrast->setText(tr("Windows contrast theme is active"));
        open_button_->setText(tr("Open Log"));
        cancel_button_->setText(tr("Cancel Import"));
        file_label->setText(tr("Loaded log"));
        file_path_->setPlaceholderText(tr("No CAN log open"));
        file_path_->setAccessibleName(tr("Loaded CAN log path"));
        progress_bar_->setAccessibleName(tr("Import progress"));
        exitAction->setText(tr("E&xit"));
        tabs->setTabText(tabs->indexOf(monitor), tr("CAN Monitor"));
        tabs->setTabText(tabs->indexOf(statistics_), tr("Statistics"));
        tabs->setTabText(tabs->indexOf(comparisonScroll), tr("Comparison"));
        split->setAccessibleName(tr("CAN Monitor and Signal Inspector divider"));
        plot_split_->setAccessibleName(tr("Signal plot height divider"));
        first_page_->setAccessibleName(tr("First CAN frame page"));
        previous_page_->setAccessibleName(tr("Previous CAN frame page"));
        next_page_->setAccessibleName(tr("Next CAN frame page"));
        last_page_->setAccessibleName(tr("Last CAN frame page"));
        for (auto* button : {first_page_, previous_page_, next_page_, last_page_}) {
            button->setToolTip(button->accessibleName());
        }
        page_number_->setAccessibleName(tr("CAN frame page number"));
        page_label->setText(tr("&Page"));
        table_->setAccessibleName(tr("Imported CAN frames"));
        table_->verticalHeader()->setToolTip(tr("Frame number in the original log"));
        monitorMenu->setTitle(tr("&Monitor"));
        mark_start_->setText(tr("Mark Interval &Start"));
        mark_end_->setText(tr("Mark Interval &End"));
        show_interval_->setText(tr("Show Observed &Interval…"));
        diagnostics->setWindowTitle(tr("Import Diagnostics"));
        diagnosticsAction->setText(tr("Import Diagnostics"));
        diagnostic_hint_->setText(tr("DROPCOUNT reports frames lost at the receiving socket. The notice gives the counter change and total; the missing CAN IDs and times are unknown."));
        diagnostic_details_->setAccessibleName(tr("Import diagnostics with source line numbers"));
        diagnostic_details_->setPlaceholderText(tr("Line diagnostics will appear here after import."));
        diagnosticsButton->setText(tr("Import Diagnostics"));
        contrast_status_->setText(tr("Windows contrast theme"));
        if (operation_text_) statusBar()->showMessage(operation_text_());
        if (progress_text_) {
            progress_counts_->setText(progress_text_());
            progress_counts_->setToolTip(progress_counts_->text());
        }
        updatePageControls();
        updateInspector(true);
        if (diagnostic_report_) showDiagnostics(*diagnostic_report_, true);
        else diagnostic_summary_->setText(tr("No log imported"));
    });
    applyAppearance();
}

void MainWindow::revealSourceFrame()
{
    const auto rows = table_->selectionModel()->selectedRows();
    if (rows.isEmpty()) {
        return;
    }
    const auto current = table_->currentIndex();
    const auto target = current.row() == rows.front().row() ? current : rows.front();
    table_->setFocus(Qt::OtherFocusReason);
    table_->scrollTo(target, QAbstractItemView::PositionAtCenter);

    // scrollTo reveals the cell inside the table. The workspace can clip the
    // table itself while the Inspector is in view in a compact window.
    const auto* viewport = table_->viewport();
    const auto cell = table_->visualRect(target).intersected(viewport->rect());
    if (!cell.isEmpty()) {
        const auto center = viewport->mapTo(workspace_scroll_->widget(), cell.center());
        workspace_scroll_->ensureVisible(center.x(), center.y(), (cell.width() + 1) / 2, (cell.height() + 1) / 2);
    }
}

void MainWindow::applyAppearance()
{
    compact_ = width() < 1500 || height() < 800;
    const bool contrast = DesktopTheme::windowsContrastTheme();
    const auto active = contrast ? std::nullopt : std::optional{appearance_};
    const int margin = *compact_ ? 16 : 28;
    workspace_layout_->setContentsMargins(margin, *compact_ ? 11 : 16, margin, 12);
    workspace_layout_->setSpacing(*compact_ ? 5 : 8);
    DesktopTheme::apply(*this, active, *compact_);
    open_button_->applyAppearance(active);
    dbc_->applyAppearance(active);
    table_->applyAppearance(active, *compact_);
    statistics_->setWarningColor(DesktopTheme::warningColor(active));
    open_button_->setMinimumHeight(!log_ && !contrast ? 40 : 0);
    contrast_status_->setVisible(contrast);
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    if (status_layout_) {
        status_layout_->setDirection(width() < 1000 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    }
    updateInspectorHeader();
    if (compact_ && *compact_ != (width() < 1500 || height() < 800)) {
        applyAppearance();
    }
}

void MainWindow::updateInspectorHeader()
{
    if (!inspector_) return;
    auto* focus = focusWidget();
    const bool compact = height() < 300 && !inspector_->isHidden();
    const bool returningFocus = !compact && focus && focus->hasFocus()
        && inspector_header_->parentWidget()->isAncestorOf(focus);
    inspector_->setCompactHeader(*inspector_header_, compact);
    if (returningFocus) {
        // Reparenting schedules a layout pass. Reveal the new geometry only
        // while this control still owns the user's focus in the workspace.
        QTimer::singleShot(0, focus, [this] {
            inspector_->revealFocusedSourceCommand(*workspace_scroll_);
        });
    }
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
#ifdef Q_OS_WIN
    const auto event = static_cast<const MSG*>(message)->message;
    if (compact_ && (event == WM_THEMECHANGED || event == WM_SYSCOLORCHANGE || event == WM_SETTINGCHANGE)
        && (DesktopTheme::windowsContrastTheme() || styleSheet().isEmpty())) {
        QTimer::singleShot(0, this, &MainWindow::applyAppearance);
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::chooseLog()
{
    const auto fileName = QFileDialog::getOpenFileName(this, tr("Open CAN Log"), {},
        tr("CAN logs (*.candump *.log *.txt);;All files (*)"));
    if (!fileName.isEmpty()) {
        (void)openLog(fileName);
    }
}

bool MainWindow::openComparison(const QString& fileName)
{
    if (fileName.isEmpty() || !log_ || import_.active() || close_when_idle_) return false;
    if (!comparison_->open(fileName)) return false;
    traffic_tabs_->setCurrentIndex(2);
    comparison_->focusTable();
    return true;
}

bool MainWindow::openDbc(const QString& fileName)
{
    return !close_when_idle_ && dbc_->open(fileName);
}

std::optional<core::FrameIndex> MainWindow::selectedFrameIndex() const
{
    const auto rows = table_->selectionModel()->selectedRows();
    if (!log_ || rows.isEmpty() || !rows.front().isValid() || rows.front().row() >= model_->rowCount()) {
        return {};
    }
    return model_->sourceIndex(rows.front().row());
}

void MainWindow::updateInspector(bool languageOnly)
{
    const auto index = selectedFrameIndex();
    if (!index) {
        dbc_->setTargetInterface({});
        inspector_->clear();
        return;
    }
    const auto& source = log_->at(*index);
    const auto interfaceName = QString::fromStdString(source.frame.interface_name);
    dbc_->setTargetInterface(interfaceName);
    inspector_->showFrame(source, *index, log_->at(0).frame.timestamp, dbc_->boundProfile(interfaceName),
                          dbc_->missingProfileHint(), languageOnly);
}

void MainWindow::openPlot(bool append)
{
    const auto frame = selectedFrameIndex();
    auto signal = inspector_->selectedPlotSignal();
    if (!frame || !signal) {
        return;
    }
    const auto& source = log_->at(*frame).frame;
    auto profile = dbc_->boundProfile(QString::fromStdString(source.interface_name));
    if (!profile) {
        return;
    }
    plot_reveal_.reset();
    application::TimeSeriesRequest request{log_, std::move(profile), source.interface_name,
        {source.interface_name, {source.id_format, source.id}, std::move(*signal)}};
    if (append) {
        plot_->add(std::move(request), *frame);
    } else {
        plot_->open(std::move(request), *frame);
    }
    const int total = plot_split_->height();
    const int plotHeight = std::clamp(total / 2, 211, 300);
    plot_split_->setSizes({std::max(0, total - plotHeight), plotHeight});
    auto* target = plot_->focusTarget();
    target->setFocus(Qt::OtherFocusReason);
    workspace_scroll_->ensureWidgetVisible(target);
}

void MainWindow::closePlot()
{
    bool returned = false;
    if (const auto* request = plot_->request(); request && inspector_->isVisible()) {
        if (const auto frame = selectedFrameIndex()) {
            const auto& source = log_->at(*frame).frame;
            if (source.interface_name == request->selection.interface_name
                && core::DbcFrameKey{source.id_format, source.id} == request->selection.message) {
                returned = inspector_->focusSignal(request->selection.signal_name);
            }
        }
    }
    plot_->dismiss();
    plot_reveal_.reset();
    if (returned) {
        if (auto* target = inspector_->focusWidget()) {
            workspace_scroll_->ensureWidgetVisible(target);
        }
    } else {
        traffic_tabs_->setCurrentIndex(0);
        table_->setFocus(Qt::OtherFocusReason);
        workspace_scroll_->ensureWidgetVisible(table_);
    }
}

void MainWindow::updatePlotContext()
{
    if (const auto* request = plot_->request()) {
        plot_->contextChanged(log_, dbc_->boundProfile(QString::fromStdString(request->bound_interface)));
        if (!plot_->request()) {
            plot_reveal_.reset();
        }
    }
}

std::optional<int> MainWindow::displayedPosition(core::FrameIndex frame) const
{
    if (!log_ || frame >= log_->size()) {
        return {};
    }
    if (const auto matches = model_->appliedMatches()) {
        const auto found = std::ranges::lower_bound(*matches, frame);
        if (found == matches->end() || *found != frame) {
            return {};
        }
        return static_cast<int>(found - matches->begin());
    }
    return static_cast<int>(frame);
}

void MainWindow::updatePlotSourceVisibility()
{
    if (const auto frame = plot_->source()) {
        plot_->setSourceHidden(!displayedPosition(*frame));
    }
}

void MainWindow::navigatePlotSource(bool focus, bool clearFilters)
{
    plot_reveal_.reset();
    const auto frame = plot_->source();
    if (!frame) {
        return;
    }
    if (const auto position = displayedPosition(*frame)) {
        selectSourceFrame(*frame, *position, focus);
    } else {
        plot_->setSourceHidden(true);
        if (clearFilters) {
            filters_->reset();
            startAnalysis({});
            if (analysis_id_) {
                plot_reveal_ = PlotReveal{*analysis_id_, *frame};
            }
        }
    }
}

void MainWindow::selectSourceFrame(core::FrameIndex frame, int position, bool focus)
{
    QScopedValueRollback guard(selecting_plot_source_, true);
    traffic_tabs_->setCurrentIndex(0);
    showPage(position / CanFrameTableModel::page_size);
    const auto row = position % CanFrameTableModel::page_size;
    if (row >= model_->rowCount() || model_->sourceIndex(row) != frame) {
        return;
    }
    table_->selectionModel()->setCurrentIndex(model_->index(row, 0),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    if (focus) {
        revealSourceFrame();
    } else {
        table_->scrollTo(model_->index(row, 0), QAbstractItemView::PositionAtCenter);
    }
}

bool MainWindow::openLog(const QString& fileName)
{
    if (fileName.isEmpty() || import_.active() || close_when_idle_) {
        return false;
    }
    try {
        if (!import_.start(std::filesystem::path{fileName.toStdWString()})) {
            return false;
        }
    } catch (const std::exception&) {
        setOperationStatus([] { return tr("Could not start the import. Check the path and available memory."); });
        return false;
    }
    cancelling_ = false;
    cancelAnalysis();
    setImportControls(true);
    progress_text_ = [fileName] { return tr("Reading %1").arg(QDir::toNativeSeparators(fileName)); };
    progress_counts_->setText(progress_text_());
    progress_bar_->setRange(0, 0);
    progress_bar_->show();
    setOperationStatus([] { return tr("Importing CAN frames…"); });
    timer_->start();
    return true;
}

void MainWindow::showIntervalStatus()
{
    setOperationStatus([this] { return interval_->statusText(); });
    interval_owns_status_ = true;
}

void MainWindow::setOperationStatus(std::function<QString()> text)
{
    interval_owns_status_ = false;
    operation_text_ = std::move(text);
    statusBar()->showMessage(operation_text_());
}

void MainWindow::cancelImport()
{
    if (import_.active() && !cancelling_) {
        cancelling_ = true;
        cancel_button_->setEnabled(false);
        import_.cancel();
        setOperationStatus([] { return tr("Cancelling import…"); });
    }
}

QString dropCountSuffix(const io::ImportProgress& progress)
{
    return progress.drop_count_notices == 0 ? QString{} :
        MainWindow::tr(" · DROPCOUNT notices: %1").arg(number(progress.drop_count_notices));
}

void MainWindow::pollImport()
{
    auto update = import_.poll();
    const auto& info = update.progress;
    progress_text_ = [info] {
        return tr("%1 accepted     %2 malformed     %3 unsupported")
            .arg(number(info.accepted), number(info.malformed), number(info.unsupported)) + dropCountSuffix(info);
    };
    progress_counts_->setText(progress_text_());
    progress_counts_->setToolTip(progress_counts_->text());
    if (info.total_bytes && *info.total_bytes) {
        const auto fraction = std::min(info.bytes_read, *info.total_bytes);
        progress_bar_->setRange(0, 100);
        progress_bar_->setValue(static_cast<int>(100 * fraction / *info.total_bytes));
    }
    if (!update.outcome) {
        return;
    }
    timer_->stop();
    if (close_when_idle_) {
        close();
        return;
    }
    showOutcome(std::move(*update.outcome));
    setImportControls(false);
}

void MainWindow::showOutcome(application::ImportOutcome outcome)
{
    const auto status = outcome.report.status;
    progress_bar_->setRange(0, 100);
    progress_bar_->setValue(status == ImportStatus::completed ? 100 : 0);
    progress_bar_->hide();
    if (outcome.log) {
        try {
            log_ = std::make_shared<const application::CanLog>(std::move(*outcome.log));
        } catch (const std::bad_alloc&) {
            setOperationStatus([] { return tr("There is not enough memory to publish this log."); });
            return;
        }
        const auto path = QDir::toNativeSeparators(QString::fromStdWString(outcome.path.wstring()));
        open_button_->setMinimumHeight(0);
        DesktopTheme::setPrimary(*open_button_, false);
        file_path_->setText(path);
        file_path_->setCursorPosition(0);
        file_path_->setToolTip(path);
        comparison_->setLog(log_, path);
        interval_->setLog(log_);
        model_->replace(log_);
        updatePlotContext();
        dbc_->clearBinding();
        updateExportActions();
        table_->scrollToTop();
        updatePageControls();
        diagnostic_report_ = std::move(outcome.report);
        showDiagnostics(*diagnostic_report_);
        statistics_->replace({});
        filters_->setAvailable(true);
        filters_->reset();
        startAnalysis({});
        setOperationStatus([frames = model_->frameCount()] {
            return frames ? tr("Loaded %Ln CAN frames.", nullptr, frames)
                          : tr("Import complete. No supported Classical CAN frames found.");
        });
        return;
    }

    setOperationStatus([status, retained = bool(log_)] {
        const auto message = status == ImportStatus::cancelled ? tr("Import cancelled.") : importErrorMessage(status);
        return retained ? tr("%1 Previous log retained.").arg(message) : message;
    });
}

void MainWindow::showDiagnostics(const io::ImportReport& report, bool keepReadingPosition)
{
    const auto& progress = report.progress;
    const auto entries = progress.malformed + progress.unsupported + progress.drop_count_notices;
    diagnostic_summary_->setText(tr("%1 lines · %2 accepted · %3 malformed · %4 unsupported · DROPCOUNT notices: %5")
        .arg(number(progress.lines), number(progress.accepted), number(progress.malformed), number(progress.unsupported),
             number(progress.drop_count_notices)));
    QStringList lines;
    for (const auto& entry : report.diagnostics) {
        if (const auto* notice = std::get_if<io::CandumpDropCount>(&entry)) {
            const auto field = [](std::uint32_t value, std::int64_t printed) {
                const auto decimal = QString::number(value);
                return printed < 0 ? tr("%1 (printed %2)").arg(decimal, QString::number(printed)) : decimal;
            };
            lines.push_back(tr("Line %1 · DROPCOUNT · Socket %2 · Reported increment +%3 · Total %4").arg(
                number(notice->line_number), QString::fromStdString(notice->socket_name),
                field(notice->increment(), notice->printed_increment), field(notice->total(), notice->printed_total)));
            continue;
        }
        const auto& detail = std::get<io::CandumpDiagnostic>(entry);
        const auto kind = detail.kind() == io::CandumpIssueKind::malformed ? tr("Malformed") : tr("Unsupported");
        lines.push_back(tr("Line %1 · %2 · %3").arg(number(detail.line_number), kind,
            issueText(detail.issue)));
    }
    if (entries > report.diagnostics.size()) {
        const auto summary = progress.drop_count_notices
            ? tr("Showing %1 of %2 diagnostic entries.") : tr("Showing %1 of %2 issues.");
        lines.push_back(summary.arg(number(report.diagnostics.size()), number(entries)));
    }
    diagnostic_hint_->setVisible(progress.drop_count_notices != 0);
    diagnostic_details_->display(lines.empty() ? tr("No rejected lines.") : lines.join(QLatin1Char('\n')), keepReadingPosition);
}

void MainWindow::setImportControls(bool active)
{
    updateIntervalActions();
    open_action_->setEnabled(!active);
    open_button_->setEnabled(!active);
    cancel_button_->setEnabled(active);
    comparison_action_->setEnabled(!active && log_ && !close_when_idle_);
    filters_->setAvailable(!active && log_);
    using Availability = DbcProfilePanel::LogAvailability;
    const auto availability = !log_ ? Availability::no_log
        : log_->size() == 0 ? Availability::empty : Availability::has_frames;
    dbc_->setLogContext(active, availability);
}

void MainWindow::updateIntervalActions()
{
    const bool available = log_ && !import_.active() && !close_when_idle_;
    const bool selected = available && traffic_tabs_->currentIndex() == 0 && selectedFrameIndex().has_value();
    mark_start_->setEnabled(selected);
    mark_end_->setEnabled(selected && interval_->hasStart());
    show_interval_->setEnabled(available);
}

void MainWindow::showPage(int page)
{
    if (page < 0 || page >= model_->pageCount() || page == model_->page()) {
        return;
    }
    model_->setPage(page);
    table_->scrollToTop();
    updatePageControls();
}

void MainWindow::updatePageControls()
{
    const int pages = model_->pageCount();
    const int page = model_->page();
    const QSignalBlocker guard(page_number_);
    page_number_->setRange(1, std::max(1, pages));
    page_number_->setValue(page + 1);
    page_number_->setEnabled(pages > 1);
    first_page_->setEnabled(page > 0);
    previous_page_->setEnabled(page > 0);
    next_page_->setEnabled(page + 1 < pages);
    last_page_->setEnabled(page + 1 < pages);
    const int first = model_->firstRow();
    frame_range_->setText(pages == 0 ? tr("No frames to display")
        : tr("Frames %1–%2 of %3 · Page %4 of %5")
            .arg(number(first + 1), number(first + model_->rowCount()), number(model_->frameCount()),
                 number(page + 1), number(pages)));
    frame_range_->setToolTip(frame_range_->text());
}

void MainWindow::applyFilters()
{
    auto request = filters_->read();
    if (auto* filter = std::get_if<core::TrafficFilter>(&request)) {
        startAnalysis(std::move(*filter));
    } else {
        filters_->setStatus([error = std::get<core::FilterError>(request)] { return filter_error(error); });
    }
}

void MainWindow::startAnalysis(core::TrafficFilter filter)
{
    plot_reveal_.reset();
    if (!log_ || import_.active() || close_when_idle_) {
        return;
    }
    analysis_id_ = analysis_.submit(log_, std::move(filter));
    filters_->setBusy(true);
    filters_->setStatus([] { return tr("Searching the CAN log…"); });
    analysis_timer_->start();
}

void MainWindow::cancelAnalysis()
{
    plot_reveal_.reset();
    if (analysis_.active()) {
        analysis_.cancel();
        analysis_id_.reset();
        filters_->setBusy(false);
        filters_->setStatus([] { return tr("Analysis cancelled. Previous results retained."); });
    }
}

void MainWindow::pollAnalysis()
{
    auto update = analysis_.poll();
    if (analysis_.active() && update.id == analysis_id_) {
        filters_->setProgress(update);
    }
    if (auto& outcome = update.outcome; outcome && outcome->id == analysis_id_) {
        const auto reveal = std::exchange(plot_reveal_, {});
        analysis_id_.reset();
        if (auto& result = outcome->result) {
            std::shared_ptr<const std::vector<core::FrameIndex>> matches;
            try {
                if (!result->unfiltered) {
                    matches = std::make_shared<const std::vector<core::FrameIndex>>(std::move(result->indices));
                }
            } catch (const std::bad_alloc&) {
                filters_->setStatus([] { return tr("There is not enough memory to display the new selection. Previous results retained."); });
                analysis_timer_->stop();
                filters_->setBusy(false);
                return;
            }
            if (model_->setMatches(std::move(matches))) {
                table_->scrollToTop();
                updatePageControls();
            }
            updatePlotSourceVisibility();
            if (reveal && reveal->analysis == outcome->id && plot_->source() == reveal->frame) {
                if (const auto position = displayedPosition(reveal->frame)) {
                    selectSourceFrame(reveal->frame, *position, true);
                }
            }
            updateExportActions();
            statistics_->replace(std::move(result->statistics));
            filters_->setStatus([matches = model_->frameCount(), total = model_->sourceFrameCount()] {
                return tr("Matches %1 of %Ln frames", nullptr, total).arg(number(matches));
            });
        } else if (outcome->status == application::AnalysisStatus::resource_error) {
            filters_->setStatus([] { return tr("There is not enough memory to analyze this log. Previous results retained."); });
        } else {
            filters_->setStatus([] { return tr("Analysis did not complete. Previous results retained."); });
        }
    }
    if (!analysis_.active()) {
        analysis_timer_->stop();
        filters_->setBusy(false);
        if (close_when_idle_ && !import_.active() && !export_.active()) {
            close();
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    interval_->setLog(log_);
    interval_->hide();
    comparison_->cancel();
    plot_->dismiss();
    plot_reveal_.reset();
    if (import_.active() || analysis_.active() || export_.active() || dbc_->active()) {
        close_when_idle_ = true;
        updateIntervalActions();
        cancelImport();
        cancelAnalysis();
        cancelExport();
        dbc_->cancel();
        dbc_->setEnabled(false);
        updateExportActions();
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

} // namespace adw::desktop
