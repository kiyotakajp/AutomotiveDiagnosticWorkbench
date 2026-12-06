#include "threshold_dialog.hpp"
#include "can_frame_table_model.hpp"
#include "frame_display.hpp"
#include "desktop_language.hpp"
#include "traffic_table_view.hpp"

#include <QApplication>
#include <QComboBox>
#include <QPointer>
#include <QRegularExpression>
#include <QScrollBar>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSpinBox>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

namespace adw::desktop {
namespace {
QString number(double value)
{
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}

// Preserve a manually chosen reading position through a translated layout. Tab
// navigation to another control returns to following the keyboard reader.
class RuleScrollArea final : public QScrollArea {
public:
    RuleScrollArea()
    {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setFocusPolicy(Qt::NoFocus);
        auto* bar = verticalScrollBar();
        connect(bar, &QScrollBar::actionTriggered, this, [this, bar] {
            rememberPosition(bar->sliderPosition());
            readingControl_ = window()->focusWidget();
        });
        connect(bar, &QScrollBar::rangeChanged, this, [this] {
            if (manualPosition_) restoreAfterLayout();
        });
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* focus) {
            if (focus && isAncestorOf(focus) && focus != readingControl_)
                manualPosition_.reset();
        });
    }
    void restoreAfterLayout()
    {
        QTimer::singleShot(0, this, [this] {
            if (!isVisible()) return;
            if (manualPosition_) {
                const auto& place = *manualPosition_;
                auto* bar = verticalScrollBar();
                if (place.atEnd) {
                    bar->setValue(bar->maximum());
                } else if (place.anchor) {
                    int offset = place.viewportY;
                    if (place.fullyVisible && place.anchor->height() <= viewport()->height())
                        offset = qBound(0, offset, viewport()->height() - place.anchor->height());
                    bar->setValue(place.anchor->y() - offset);
                } else {
                    bar->setValue(place.scroll);
                }
            } else if (auto* focus = window()->focusWidget(); focus && widget()->isAncestorOf(focus)) {
                ensureWidgetVisible(focus, 4, 4);
            }
        });
    }
private:
    struct ReadingPosition {
        int scroll{};
        bool atEnd{};
        QPointer<QWidget> anchor;
        int viewportY{};
        bool fullyVisible{};
    };

    void rememberPosition(int scroll)
    {
        auto& place = manualPosition_.emplace();
        auto* bar = verticalScrollBar();
        place.scroll = scroll;
        if (scroll == bar->minimum()) return;
        place.atEnd = scroll == bar->maximum();
        if (place.atEnd) return;

        // actionTriggered precedes valueChanged. Locate the last fully readable
        // form item in the requested viewport, in content coordinates.
        const int height = viewport()->height();
        const auto* editor = qobject_cast<QLineEdit*>(window()->focusWidget());
        int best = 0;
        for (auto* item : widget()->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (!item->isVisible()) continue;
            const int top = item->y() - scroll;
            const int bottom = top + item->height();
            const int overlap = qMin(bottom, height) - qMax(top, 0);
            if (overlap <= 0) continue;
            const bool full = overlap == item->height();
            const int score = full ? height + bottom : overlap;
            // Keep the active input in view while the user can still read it in full.
            const bool editing = full && item == editor;
            if (editing || score > best || (score == best && item->focusPolicy() != Qt::NoFocus)) {
                best = score;
                place.anchor = item;
                place.viewportY = top;
                place.fullyVisible = full;
                if (editing) break;
            }
        }
    }
    std::optional<ReadingPosition> manualPosition_;
    QPointer<QWidget> readingControl_;
};
} // namespace

class ThresholdTable final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    static constexpr int limit = CanFrameTableModel::page_size;

    void replace(std::optional<application::ThresholdOutcome> next)
    {
        beginResetModel();
        outcome_ = std::move(next);
        offset_ = 0;
        endResetModel();
    }
    void setPage(int page)
    {
        const int offset = (page - 1) * limit;
        if (offset != offset_ && offset >= 0 && offset < total()) {
            beginResetModel();
            offset_ = offset;
            endResetModel();
        }
    }
    int total() const
    {
        return outcome_ ? static_cast<int>(std::get<std::vector<core::ThresholdEvent>>(outcome_->result).size()) : 0;
    }
    const core::ThresholdEvent& event(int row) const
    {
        return std::get<std::vector<core::ThresholdEvent>>(outcome_->result).at(offset_ + row);
    }
    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : std::min(limit, total() - offset_);
    }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 6; }
    void translate(const QString& unit)
    {
        unit_ = unit;
        Q_EMIT headerDataChanged(Qt::Horizontal, 0, 5);
        if (rowCount()) Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, 5), {Qt::AccessibleTextRole});
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        const int sections = orientation == Qt::Vertical ? rowCount() : columnCount();
        if (role != Qt::DisplayRole || section < 0 || section >= sections) {
            return {};
        }
        if (orientation == Qt::Vertical) {
            return offset_ + section + 1;
        }
        static const char* const headers[] = {QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Crossing frame"), QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Crossing (s)"), QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Crossing value"),
                                               QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Confirmation frame"), QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Confirmation (s)"), QT_TRANSLATE_NOOP("adw::desktop::ThresholdDialog", "Confirmed value")};
        const auto heading = ThresholdDialog::tr(headers[section]);
        return section % 3 == 2 && !unit_.isEmpty() ? QStringLiteral("%1 (%2)").arg(heading, unit_) : heading;
    }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (index.isValid() && role == Qt::AccessibleTextRole)
            return headerData(index.column(), Qt::Horizontal, Qt::DisplayRole).toString()
                + QStringLiteral(" — ") + data(index, Qt::DisplayRole).toString();
        if (!index.isValid() || role != Qt::DisplayRole) {
            return {};
        }
        const auto& pair = event(index.row());
        const auto& point = index.column() < 3 ? pair.crossing : pair.confirmation;
        switch (index.column() % 3) {
        case 0: return qulonglong(point.frame_index) + 1;
        case 1: return display_timestamp(core::CanTimestamp(point.timestamp_ns));
        default: return number(point.physical);
        }
    }
private:
    std::optional<application::ThresholdOutcome> outcome_;
    int offset_{};
    QString unit_;
};

ThresholdDialog::ThresholdDialog(QWidget* parent, QMenu* languageMenu) : LocalizedResultDialog(parent, languageMenu)
{
    setObjectName(QStringLiteral("thresholdDialog"));
    setAttribute(Qt::WA_WindowPropagation);
    resize(810, 550);
    auto* outer = new QVBoxLayout(this);
    auto* scroll = new RuleScrollArea;
    outer->addWidget(scroll);
    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("thresholdFields"));
    scroll->setWidget(content);
    auto* layout = new QVBoxLayout(content);
    const auto label = [&](const char* name) {
        auto* text = new QLabel;
        text->setObjectName(QString::fromLatin1(name));
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        layout->addWidget(text);
        return text;
    };
    signal_ = label("eventSignal");
    auto* guide = label("eventGuide");
    auto* form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    layout->addLayout(form);
    direction_ = new QComboBox;
    direction_->setObjectName(QStringLiteral("eventDirection"));
    direction_->addItems({QString{}, QString{}});
    auto addField = [form](QWidget* input) {
        auto* caption = new QLabel;
        caption->setWordWrap(true);
        caption->setBuddy(input);
        form->addRow(caption, input);
        return caption;
    };
    auto* directionLabel = addField(direction_);
    const auto edit = [&](const char* name, const QString& initial) {
        auto* input = new QLineEdit(initial);
        input->setObjectName(QString::fromLatin1(name));
        connect(input, &QLineEdit::textChanged, this, &ThresholdDialog::clearResults);
        return input;
    };
    threshold_ = edit("eventThreshold", {});
    hysteresis_ = edit("eventHysteresis", QStringLiteral("0"));
    dwell_ = edit("eventDwell", QStringLiteral("0"));
    auto* levelLabel = addField(threshold_);
    auto* marginLabel = addField(hysteresis_);
    auto* dwellLabel = addField(dwell_);
    connect(direction_, &QComboBox::currentIndexChanged, this, &ThresholdDialog::clearResults);
    const auto button = [](const char* name) {
        auto* b = new QPushButton;
        b->setAutoDefault(false);
        b->setObjectName(QString::fromLatin1(name));
        return b;
    };
    auto* format = label("eventRuleHint");
    auto* actions = new QHBoxLayout;
    run_ = button("findEvents");
    cancel_ = button("cancelEvents");
    actions->addWidget(run_);
    actions->addWidget(cancel_);
    layout->addLayout(actions);
    status_ = label("eventStatus");
    table_ = new TrafficTableView;
    table_->setObjectName(QStringLiteral("eventTable"));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setTabKeyNavigation(false);
    model_ = new ThresholdTable(this);
    table_->setModel(model_);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->setMinimumHeight(105);
    layout->addWidget(table_, 1);
    page_ = new QSpinBox;
    page_->setObjectName(QStringLiteral("eventPage"));
    page_->setRange(1, 1);
    layout->addWidget(page_, 0, Qt::AlignLeft);
    selection_ = label("eventSelection");
    cross_ = button("eventCrossingFrame");
    confirm_ = button("eventConfirmationFrame");
    auto* nav = new QFormLayout;
    nav->setRowWrapPolicy(QFormLayout::WrapLongRows);
    nav->addRow(cross_, confirm_);
    layout->addLayout(nav);
    auto* close = button("closeEvents");
    outer->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    refreshText_ = [=, this] {
        setWindowTitle(tr("Threshold events"));
        guide->setText(tr("Crossing is the first sample at or beyond the threshold. Confirmation is the first sample still beyond or at it after the dwell time."));
        format->setText(tr("For another crossing, the signal must return by the re-arm margin. Use a decimal point (0.5). For 0.1 s enter 100000000 in the dwell field."));
        directionLabel->setText(tr("&Direction"));
        direction_->setItemText(0, tr("Rising"));
        direction_->setItemText(1, tr("Falling"));
        const auto withUnit = [this](const QString& text) {
            return unit_.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, unit_);
        };
        levelLabel->setText(withUnit(tr("&Threshold")));
        marginLabel->setText(withUnit(tr("Re-arm margin (hysteresis)")));
        dwellLabel->setText(tr("D&well (ns)"));
        const auto spoken = [](const QLabel* label) {
            static const QRegularExpression shortcut(QStringLiteral("\\(&[A-Za-z]\\)"));
            return label->text().remove(shortcut).remove('&');
        };
        direction_->setAccessibleName(spoken(directionLabel));
        threshold_->setAccessibleName(spoken(levelLabel));
        hysteresis_->setAccessibleName(marginLabel->text());
        dwell_->setAccessibleName(spoken(dwellLabel));
        threshold_->setPlaceholderText(tr("e.g. 5"));
        hysteresis_->setPlaceholderText(tr("e.g. 0.5"));
        dwell_->setPlaceholderText(tr("100000000 = 0.1 s"));
        run_->setText(tr("Find events"));
        cancel_->setText(tr("Cancel scan"));
        close->setText(tr("Close"));
        cross_->setText(tr("Show crossing frame"));
        confirm_->setText(tr("Show confirmation frame"));
        table_->setAccessibleName(tr("Observed threshold events"));
        page_->setPrefix(tr("Page "));
        page_->setAccessibleName(tr("Event page"));
        model_->translate(unit_);
        renderStatus();
        enableNavigation();
        scroll->restoreAfterLayout();
    };
    bindLanguage(this, [this] { refreshText_(); });
    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &ThresholdDialog::poll);
    connect(run_, &QPushButton::clicked, this, &ThresholdDialog::run);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        clearResults();
        state_ = Status::cancelled;
        renderStatus();
    });
    connect(this, &QDialog::finished, this, &ThresholdDialog::clearResults);
    connect(page_, &QSpinBox::valueChanged, this, [this](int n) {
        model_->setPage(n);
        if (model_->rowCount()) table_->selectRow(0);
    });
    connect(table_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &ThresholdDialog::enableNavigation);
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ThresholdDialog::enableNavigation);
    connect(cross_, &QPushButton::clicked, this, [this] { navigate(false); });
    connect(confirm_, &QPushButton::clicked, this, [this] { navigate(true); });
    clearResults();
}

void ThresholdDialog::setContext(std::shared_ptr<const application::TimeSeriesSnapshot> snapshot, const QString& title,
                                 const QString& unit)
{
    signal_->setText(title);
    if (snapshot_ == snapshot) return;
    snapshot_ = std::move(snapshot);
    unit_ = unit;
    clearResults();
    refreshText_();
    if (!snapshot_) hide();
}

void ThresholdDialog::clearResults()
{
    session_.invalidate();
    model_->replace({});
    page_->setRange(1, 1);
    page_->setEnabled(false);
    enableNavigation();
    run_->setEnabled(snapshot_ && !snapshot_->series.samples.empty());
    cancel_->setEnabled(false);
    state_ = Status::idle;
    renderStatus();
}

void ThresholdDialog::run()
{
    clearResults();
    if (!snapshot_) return;
    bool tOk{}, hOk{}, dOk{};
    const auto t = threshold_->text().trimmed().toDouble(&tOk);
    const auto h = hysteresis_->text().trimmed().toDouble(&hOk);
    const auto digits = dwell_->text().trimmed();
    const auto ns = digits.toULongLong(&dOk);
    const core::ThresholdRule rule{direction_->currentIndex() == 0 ? core::ThresholdDirection::rising :
        core::ThresholdDirection::falling, t, h, ns};
    if (!tOk || !hOk || !dOk || digits.startsWith('-') || !core::valid_threshold_rule(rule)) {
        state_ = Status::invalid;
        renderStatus();
        return;
    }
    session_.submit({snapshot_, rule});
    cancel_->setEnabled(true);
    run_->setEnabled(false);
    state_ = Status::scanning;
    renderStatus();
    timer_->start();
}

void ThresholdDialog::poll()
{
    if (auto finished = session_.poll(); finished && finished->request.snapshot == snapshot_) {
        cancel_->setEnabled(false);
        run_->setEnabled(true);
        if (std::holds_alternative<std::vector<core::ThresholdEvent>>(finished->result)) {
            const auto rule = finished->request.rule;
            model_->replace(std::move(finished));
            const int n = model_->total();
            page_->setMaximum(n ? 1 + (n - 1) / ThresholdTable::limit : 1);
            page_->setEnabled(page_->maximum() > 1);
            applied_ = rule;
            state_ = Status::complete;
            if (n) table_->selectRow(0);
        } else {
            state_ = Status::failed;
        }
        renderStatus();
        enableNavigation();
    }
    if (!session_.active()) timer_->stop();
}

void ThresholdDialog::renderStatus()
{
    switch (state_) {
    case Status::idle: status_->clear(); break;
    case Status::invalid: status_->setText(tr("Use a decimal point (e.g. 0.5), a finite threshold, nonnegative hysteresis and whole nonnegative nanoseconds.")); break;
    case Status::scanning: status_->setText(tr("Scanning full signal series…")); break;
    case Status::cancelled: status_->setText(tr("Scan cancelled.")); break;
    case Status::failed: status_->setText(tr("Event scan failed. Check the series and available memory.")); break;
    case Status::complete:
        status_->setText(tr("Events found: %1 · %2 %3 %4 · hysteresis %5 · dwell %6 ns").arg(
            QString::number(model_->total()), applied_.direction == core::ThresholdDirection::rising ? tr("Rising") : tr("Falling"),
            number(applied_.threshold), unit_, number(applied_.hysteresis), QString::number(applied_.dwell_ns)));
        break;
    }
}

void ThresholdDialog::enableNavigation()
{
    const auto current = table_->currentIndex();
    const bool selected = current.isValid() && table_->selectionModel()->isSelected(current);
    cross_->setEnabled(selected);
    confirm_->setEnabled(selected);
    selection_->clear();
    cross_->setAccessibleName(cross_->text());
    confirm_->setAccessibleName(confirm_->text());
    if (!selected) return;
    const auto& event = model_->event(current.row());
    const auto describe = [this](const auto& sample) {
        return tr("Frame %1 · %2 s · %3 %4").arg(QString::number(qulonglong(sample.frame_index) + 1),
            display_timestamp(core::CanTimestamp(sample.timestamp_ns)), number(sample.physical), unit_).trimmed();
    };
    const auto crossing = describe(event.crossing);
    const auto confirmed = describe(event.confirmation);
    selection_->setText(tr("Crossing: %1\nConfirmation: %2").arg(crossing, confirmed));
    cross_->setAccessibleName(cross_->text() + QStringLiteral(" — ") + crossing);
    confirm_->setAccessibleName(confirm_->text() + QStringLiteral(" — ") + confirmed);
}

void ThresholdDialog::navigate(bool confirmation)
{
    const auto current = table_->currentIndex();
    if (!current.isValid() || !table_->selectionModel()->isSelected(current)) {
        return;
    }
    const auto& event = model_->event(current.row());
    const auto source = confirmation ? event.confirmation.frame_index : event.crossing.frame_index;
    hide();
    parentWidget()->window()->activateWindow();
    Q_EMIT showFrame(source);
}

} // namespace adw::desktop
