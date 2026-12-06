#include "desktop_language.hpp"
#include "analysis_widgets.hpp"

#include "can_frame_table_model.hpp"
#include "frame_display.hpp"
#include "traffic_table_view.hpp"

#include <QAbstractTableModel>
#include <QColor>
#include <QComboBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyleOptionComboBox>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace adw::desktop {
namespace {

enum Column { iface, identifier, format, count, share, bytes, dlc, first, last, repeats, backwards,
              min_interval, max_interval, mean_interval, frequency, column_count };

class StatisticsOrderBox final : public QComboBox {
public:
    QSize sizeHint() const override
    {
        auto hint = QComboBox::sizeHint();
        QStyleOptionComboBox option;
        initStyleOption(&option);
        option.rect.setSize(hint);
        const auto field = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
        int textWidth = 0;
        for (int i = 0; i < count(); ++i) {
            textWidth = std::max(textWidth, fontMetrics().horizontalAdvance(itemText(i)));
        }
        const int margin = style()->pixelMetric(QStyle::PM_FocusFrameHMargin, &option, this);
        hint.rwidth() += std::max(0, textWidth + 2 * margin - field.width());
        return hint;
    }

    QSize minimumSizeHint() const override { return sizeHint(); }
};

QLineEdit* make_input(QGridLayout& layout, int row, int column, const char* title,
                      const QString& name, const QString& example)
{
    auto* edit = new QLineEdit;
    edit->setObjectName(name);
    edit->setPlaceholderText(example);
    auto* label = new QLabel;
    bindLanguage(edit, [edit, label, title] {
        const auto text = FilterPanel::tr(title);
        edit->setAccessibleName(text);
        label->setText(text);
    });
    label->setBuddy(edit);
    layout.addWidget(label, row, column);
    layout.addWidget(edit, row, column + 1);
    layout.setColumnStretch(column + 1, 1);
    return edit;
}

} // namespace

FilterPanel::FilterPanel()
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    inputs_ = new QWidget;
    auto* controls = new QHBoxLayout(inputs_);
    controls->setContentsMargins(0, 0, 0, 0);
    auto* primary = new QGridLayout;
    interface_ = make_input(*primary, 0, 0, QT_TR_NOOP("Interface"), QStringLiteral("filterInterface"), QStringLiteral("can0"));
    id_ = make_input(*primary, 0, 2, QT_TR_NOOP("CAN ID (hex)"), QStringLiteral("filterId"), QStringLiteral("123"));
    controls->addLayout(primary);
    auto* more = new QPushButton;
    more->setObjectName(QStringLiteral("toggleAdvancedFilters"));
    more->setCheckable(true);
    controls->addWidget(more);

    auto* advanced = advanced_ = new QWidget;
    auto* fields = new QGridLayout(advanced);
    fields->setContentsMargins(0, 0, 0, 0);
    format_ = new QComboBox;
    format_->setObjectName(QStringLiteral("filterFormat"));

    format_->addItems({{}, {}, {}});
    auto* format_label = new QLabel;
    format_label->setBuddy(format_);
    fields->addWidget(format_label, 0, 0);
    fields->addWidget(format_, 0, 1);
    from_ = make_input(*fields, 0, 2, QT_TR_NOOP("Start (s)"), QStringLiteral("filterStart"), QStringLiteral("10.250"));
    through_ = make_input(*fields, 0, 4, QT_TR_NOOP("End (s)"), QStringLiteral("filterEnd"), QStringLiteral("10.750"));
    payload_ = make_input(*fields, 0, 6, QT_TR_NOOP("Payload (hex)"), QStringLiteral("filterPayload"), QStringLiteral("AA BB"));
    layout->addWidget(inputs_);
    layout->addWidget(advanced);
    advanced->hide();
    connect(more, &QPushButton::toggled, advanced, &QWidget::setVisible);

    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("analysisStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    controls->addWidget(status_, 2);
    progress_ = new QProgressBar;
    progress_->setObjectName(QStringLiteral("analysisProgress"));

    progress_->setFixedWidth(112);
    controls->addWidget(progress_);
    apply_ = new QPushButton;
    apply_->setObjectName(QStringLiteral("applyFilters"));
    clear_ = new QPushButton;
    clear_->setObjectName(QStringLiteral("clearFilters"));
    cancel_ = new QPushButton;
    cancel_->setObjectName(QStringLiteral("cancelAnalysis"));
    controls->addWidget(apply_);
    controls->addWidget(clear_);
    controls->addWidget(cancel_);

    for (auto* input : {interface_, id_, from_, through_, payload_}) {
        connect(input, &QLineEdit::textChanged, this, &FilterPanel::edited);
        connect(input, &QLineEdit::returnPressed, this, [this] { apply_->click(); });
    }
    connect(format_, &QComboBox::currentIndexChanged, this, &FilterPanel::edited);
    connect(apply_, &QPushButton::clicked, this, &FilterPanel::applyRequested);
    connect(clear_, &QPushButton::clicked, this, &FilterPanel::clearRequested);
    connect(cancel_, &QPushButton::clicked, this, &FilterPanel::cancelRequested);
    bindLanguage(this, [=, this] {
        format_->setItemText(0, tr("All"));
        format_->setItemText(1, tr("Standard"));
        format_->setItemText(2, tr("Extended"));
        status_->setText(status_text_ ? status_text_() : tr("Open a CAN log to analyze traffic."));
        more->setText(tr("More Filters"));
        format_->setAccessibleName(tr("CAN ID format"));
        format_label->setText(tr("ID format"));
        progress_->setAccessibleName(tr("Analysis progress"));
        apply_->setText(tr("Apply Filters"));
        clear_->setText(tr("Clear Filters"));
        cancel_->setText(tr("Cancel Analysis"));
    });
    setAvailable(false);
    setBusy(false);
}

std::variant<core::TrafficFilter, core::FilterError> FilterPanel::read() const
{
    std::optional<core::CanIdFormat> format;
    if (format_->currentIndex() != 0) {
        format = format_->currentIndex() == 1 ? core::CanIdFormat::standard : core::CanIdFormat::extended;
    }
    return core::parse_filter({interface_->text().toStdString(), id_->text().toStdString(), format,
                               from_->text().toStdString(), through_->text().toStdString(), payload_->text().toStdString()});
}

void FilterPanel::reset()
{
    const QSignalBlocker guard(this);
    for (auto* input : {interface_, id_, from_, through_, payload_}) {
        input->clear();
    }
    format_->setCurrentIndex(0);
}

void FilterPanel::setAvailable(bool available)
{
    inputs_->setEnabled(available);
    advanced_->setEnabled(available);
    apply_->setEnabled(available);
    clear_->setEnabled(available);
}

void FilterPanel::setBusy(bool busy)
{
    cancel_->setEnabled(busy);
    progress_->setVisible(busy);
    if (busy) {
        progress_->setRange(0, 0);
    }
}

void FilterPanel::setStatus(std::function<QString()> status)
{
    status_text_ = std::move(status);
    status_->setText(status_text_());
}

void FilterPanel::setProgress(const application::AnalysisUpdate& update)
{
    setStatus([phase = update.phase] {
        return phase == application::AnalysisPhase::search ? tr("Searching the CAN log…")
                                                          : tr("Calculating whole-log statistics…");
    });
    if (update.total == 0 || update.scanned >= update.total) {
        progress_->setRange(0, 0);
    } else {
        progress_->setRange(0, 100);
        progress_->setValue(static_cast<int>(100 * update.scanned / update.total));
    }
}

class TrafficStatisticsModel final : public QAbstractTableModel {
public:
    explicit TrafficStatisticsModel(QObject* parent) : QAbstractTableModel(parent)
    {
        connect(&DesktopLanguage::instance(), &DesktopLanguage::languageChanged, this, [this] {
            Q_EMIT headerDataChanged(Qt::Horizontal, 0, column_count - 1);
            if (rowCount({}) > 0) {
                Q_EMIT dataChanged(index(0, 0), index(rowCount({}) - 1, column_count - 1),
                                   {Qt::DisplayRole, Qt::ToolTipRole});
            }
        });
    }

    int rowCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : std::min(page_size, groupCount() - page_ * page_size);
    }

    int columnCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : column_count;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || (role != Qt::DisplayRole && role != Qt::ToolTipRole)
            || section < 0 || section >= column_count) {
            return {};
        }
        const QString headings[] = {StatisticsPanel::tr("Interface"), StatisticsPanel::tr("CAN ID"), StatisticsPanel::tr("ID format"), StatisticsPanel::tr("Frames"), StatisticsPanel::tr("Share (%)"),
            StatisticsPanel::tr("Payload (B)"), StatisticsPanel::tr("DLC min–max"), StatisticsPanel::tr("First (s)"), StatisticsPanel::tr("Last (s)"), StatisticsPanel::tr("Repeated timestamps"),
            StatisticsPanel::tr("Backward steps"), StatisticsPanel::tr("Min interval (ns)"), StatisticsPanel::tr("Max interval (ns)"),
            StatisticsPanel::tr("Mean interval (ns)"), StatisticsPanel::tr("Frequency (Hz)")};
        return headings[section];
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.model() != this || index.row() >= rowCount({}) || index.column() >= column_count) {
            return {};
        }
        const auto& group = statistics_->groups[groupIndex(index.row())];
        if (role == Qt::ForegroundRole && index.column() == backwards && group.backwards_steps != 0
            && warning_.isValid()) {
            return warning_;
        }
        if (role == Qt::ToolTipRole && index.column() >= backwards) {
            if (group.backwards_steps != 0) {
                return StatisticsPanel::tr("Timestamps go backwards in file order. Interval and frequency metrics are unavailable.");
            }
            if (index.column() >= min_interval && group.count < 2) {
                return StatisticsPanel::tr("At least two frames are required.");
            }
            if (index.column() == frequency && group.first == group.last) {
                return StatisticsPanel::tr("Frequency is unavailable for a zero time span.");
            }
        }
        if (role != Qt::DisplayRole) {
            return {};
        }
        switch (index.column()) {
        case iface: return QString::fromStdString(statistics_->interfaces[group.interface_index]);
        case identifier: return display_can_id(group.id, group.format);
        case format: return group.format == core::CanIdFormat::standard ? StatisticsPanel::tr("Standard") : StatisticsPanel::tr("Extended");
        case count: return group.count;
        case share: return QLocale().toString(static_cast<double>(statistics_->share(group) * 100), 'g', 7);
        case bytes: return QVariant::fromValue(static_cast<qulonglong>(group.payload_bytes));
        case dlc: return StatisticsPanel::tr("%1–%2").arg(group.min_payload).arg(group.max_payload);
        case first: return display_timestamp(group.first);
        case last: return display_timestamp(group.last);
        case repeats: return group.duplicate_timestamps;
        case backwards: return group.backwards_steps;
        default: break;
        }
        const auto timing = group.timing();
        if (!timing) {
            return StatisticsPanel::tr("N/A");
        }
        switch (index.column()) {
        case min_interval: return QVariant::fromValue(static_cast<qulonglong>(timing->min_interval_ns));
        case max_interval: return QVariant::fromValue(static_cast<qulonglong>(timing->max_interval_ns));
        case mean_interval: return QLocale().toString(static_cast<double>(timing->mean_interval_ns), 'g', 12);
        case frequency: return timing->frequency_hz
            ? QLocale().toString(static_cast<double>(*timing->frequency_hz), 'g', 8) : StatisticsPanel::tr("N/A");
        default: return {};
        }
    }

    void replace(std::shared_ptr<const core::TrafficStatistics> statistics)
    {
        if (statistics_ != statistics) {
            beginResetModel();
            statistics_ = std::move(statistics);
            page_ = 0;
            endResetModel();
        }
    }

    void setPage(int page)
    {
        if (page >= 0 && page < pageCount() && page != page_) {
            beginResetModel();
            page_ = page;
            endResetModel();
        }
    }

    void setOrder(int order)
    {
        beginResetModel();
        order_ = order;
        page_ = 0;
        endResetModel();
    }

    int page() const { return page_; }
    int groupCount() const { return statistics_ ? static_cast<int>(statistics_->groups.size()) : 0; }
    int pageCount() const { return (groupCount() + page_size - 1) / page_size; }

    void setWarningColor(const QColor& color)
    {
        if (warning_ != color) {
            warning_ = color;
            const int rows = rowCount({});
            if (rows != 0) {
                Q_EMIT dataChanged(index(0, backwards), index(rows - 1, backwards), {Qt::ForegroundRole});
            }
        }
    }

private:
    std::size_t groupIndex(int row) const
    {
        const int offset = page_ * page_size + row;
        if (order_ == 2) {
            return offset;
        }
        return statistics_->by_count[order_ == 0 ? offset : groupCount() - 1 - offset];
    }

    static constexpr int page_size = CanFrameTableModel::page_size;
    std::shared_ptr<const core::TrafficStatistics> statistics_;
    int page_{};
    int order_{};
    QColor warning_;
};

StatisticsPanel::StatisticsPanel()
{
    auto* layout = new QVBoxLayout(this);
    range_ = new QLabel;
    range_->setObjectName(QStringLiteral("statisticsRange"));
    range_->setWordWrap(true);
    range_->setMinimumWidth(1);
    layout->addWidget(range_);
    controls_ = new QBoxLayout(QBoxLayout::TopToBottom);
    auto* sortControls = new QHBoxLayout;
    auto* pageControls = new QHBoxLayout;
    controls_->addLayout(sortControls);
    controls_->addLayout(pageControls);
    layout->addLayout(controls_);
    order_ = new StatisticsOrderBox;
    order_->setObjectName(QStringLiteral("statisticsOrder"));
    order_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    order_->addItems({{}, {}, {}});
    auto* order_label = new QLabel;
    order_label->setBuddy(order_);
    sortControls->addWidget(order_label);
    sortControls->addWidget(order_, 1);
    previous_ = new QPushButton;
    pageControls->addWidget(previous_);
    page_ = new QSpinBox;
    page_->setObjectName(QStringLiteral("statisticsPage"));
    page_->setKeyboardTracking(false);
    auto* page_label = new QLabel;
    page_label->setBuddy(page_);
    pageControls->addWidget(page_label);
    pageControls->addWidget(page_);
    next_ = new QPushButton;
    pageControls->addWidget(next_);

    table_ = new TrafficTableView;
    table_->setObjectName(QStringLiteral("statisticsTable"));
    model_ = new TrafficStatisticsModel(table_);
    table_->setModel(model_);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setDefaultSectionSize(124);
    table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    for (const auto column : {first, last, repeats, backwards, min_interval, max_interval, mean_interval}) {
        table_->setColumnWidth(column, 165);
    }
    layout->addWidget(table_);
    connect(page_, &QSpinBox::valueChanged, this, [this](int page) { goTo(page - 1); });
    connect(previous_, &QPushButton::clicked, this, [this] { goTo(model_->page() - 1); });
    connect(next_, &QPushButton::clicked, this, [this] { goTo(model_->page() + 1); });
    connect(order_, &QComboBox::currentIndexChanged, this, [this](int order) {
        model_->setOrder(order);
        table_->scrollToTop();
        updateControls();
    });
    bindLanguage(this, [this, order_label, page_label] {
        order_label->setText(tr("Order"));
        order_->setAccessibleName(tr("Statistics order"));
        order_->setItemText(0, tr("Count: high to low"));
        order_->setItemText(1, tr("Count: low to high"));
        order_->setItemText(2, tr("First seen"));
        order_->setMinimumWidth(order_->minimumSizeHint().width());
        page_label->setText(tr("Page"));
        page_->setAccessibleName(tr("Statistics page number"));
        previous_->setText(tr("Previous"));
        previous_->setAccessibleName(tr("Previous statistics page"));
        next_->setText(tr("Next"));
        next_->setAccessibleName(tr("Next statistics page"));
        table_->setAccessibleName(tr("CAN traffic statistics"));
        updateControls();
        arrangeControls();
    });
}

void StatisticsPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    arrangeControls();
}

void StatisticsPanel::arrangeControls()
{
    const auto margins = layout()->contentsMargins();
    const int available = width() - margins.left() - margins.right();
    const int needed = controls_->itemAt(0)->sizeHint().width() + controls_->spacing()
        + controls_->itemAt(1)->sizeHint().width();
    controls_->setDirection(needed <= available ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
}

void StatisticsPanel::replace(std::shared_ptr<const core::TrafficStatistics> statistics)
{
    model_->replace(std::move(statistics));
    updateControls();
}

void StatisticsPanel::setWarningColor(const QColor& color)
{
    model_->setWarningColor(color);
}

void StatisticsPanel::goTo(int page)
{
    model_->setPage(page);
    table_->scrollToTop();
    updateControls();
}

void StatisticsPanel::updateControls()
{
    const auto index = model_->page() + 1;
    const auto pages = model_->pageCount();
    const QSignalBlocker guard(page_);
    page_->setRange(1, std::max(1, pages));
    page_->setValue(index);
    page_->setEnabled(pages > 1);
    previous_->setEnabled(index > 1);
    next_->setEnabled(index < pages);
    order_->setEnabled(pages != 0);
    range_->setText(pages == 0 ? tr("No CAN groups") : tr("Groups in whole log: %L1 · Page %L2 of %L3")
        .arg(model_->groupCount()).arg(index).arg(pages));
}

} // namespace adw::desktop
