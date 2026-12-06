#include "desktop_language.hpp"
#include "signal_inspector.hpp"
#include "desktop_theme.hpp"
#include "frame_display.hpp"

#include <adw/io/dbc_parser.hpp>

#include <QAbstractTableModel>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QTableView>
#include <QVBoxLayout>

#include <cmath>
#include <utility>

namespace adw::desktop {
namespace {

enum Column { name, raw, physical, unit, label, status, column_count };

struct FrameStatus {
    QString text;
    StatusTone tone{};
};

FrameStatus frame_status(core::DbcFrameStatus value)
{
    using enum core::DbcFrameStatus;
    switch (value) {
    case decoded: return {SignalInspector::tr("Decoded"), StatusTone::success};
    case unknown_id: return {SignalInspector::tr("Unknown Message"), StatusTone::warning};
    case unsupported_message: return {SignalInspector::tr("Unsupported Message"), StatusTone::warning};
    case invalid_frame: return {SignalInspector::tr("Invalid Data"), StatusTone::error};
    case short_payload: return {SignalInspector::tr("Short Payload"), StatusTone::warning};
    case length_mismatch: return {SignalInspector::tr("Invalid Data (payload length mismatch)"), StatusTone::error};
    case resource_error: return {SignalInspector::tr("Unavailable Value (insufficient memory)"), StatusTone::error};
    }
    return {};
}

QString signal_status(core::DbcSignalStatus value)
{
    using enum core::DbcSignalStatus;
    switch (value) {
    case decoded: return SignalInspector::tr("Decoded");
    case value_label: return SignalInspector::tr("Unavailable Value (DBC label)");
    case unsupported: return SignalInspector::tr("Unsupported Signal");
    case physical_overflow: return SignalInspector::tr("Invalid Data (physical overflow)");
    }
    return {};
}

QLineEdit* readout(const QString& objectName)
{
    auto* field = new QLineEdit;
    field->setObjectName(objectName);
    field->setReadOnly(true);
    field->setMinimumWidth(0);
    field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    return field;
}

} // namespace

class SignalStatusMark final : public QLabel {
public:
    SignalStatusMark()
    {
        setFixedSize(14, 18);
        hide();
    }

    void setTone(StatusTone tone)
    {
        if (tone_ != tone) {
            tone_ = tone;
            DesktopTheme::setStatus(*this, {}, tone_);
            setVisible(tone_ != StatusTone::neutral);
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        // Use the label's theme color without asking the system for a fallback glyph.
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(7, 9);
        painter.setPen(QPen(palette().color(foregroundRole()), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        switch (tone_) {
        case StatusTone::success:
            painter.drawLine(QPointF(-4, 0), QPointF(-1, 3));
            painter.drawLine(QPointF(-1, 3), QPointF(4, -3));
            break;
        case StatusTone::warning:
            painter.drawLine(QPointF(0, -4), QPointF(0, 1));
            painter.drawPoint(QPointF(0, 4));
            break;
        case StatusTone::error:
            painter.drawLine(QPointF(-3, -3), QPointF(3, 3));
            painter.drawLine(QPointF(-3, 3), QPointF(3, -3));
            break;
        case StatusTone::neutral: break;
        }
    }

private:
    StatusTone tone_{StatusTone::neutral};
};

class SignalTableModel final : public QAbstractTableModel {
public:
    explicit SignalTableModel(QObject* parent) : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(decoded_.signals.size());
    }

    int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : column_count;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole) {
            switch (section) {
            case name: return SignalInspector::tr("Signal Name");
            case raw: return SignalInspector::tr("Exact Raw Value");
            case physical: return SignalInspector::tr("Physical Value");
            case unit: return SignalInspector::tr("Unit");
            case label: return SignalInspector::tr("Value Label");
            case status: return SignalInspector::tr("Decode Status");
            }
        }
        return QAbstractTableModel::headerData(section, orientation, role);
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.model() != this || index.row() >= rowCount()) {
            return {};
        }
        if (role == Qt::FontRole && (index.column() == raw || index.column() == physical)) {
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        }
        if (role != Qt::DisplayRole && role != Qt::ToolTipRole && role != Qt::AccessibleTextRole) {
            return {};
        }
        const auto& signal = decoded_.signals[static_cast<std::size_t>(index.row())];
        const auto& definition = message_->signals[signal.definition_index];
        switch (index.column()) {
        case name: return QString::fromStdString(definition.name);
        case raw:
            if (signal.raw) {
                return std::visit([](auto value) { return QString::number(value); }, *signal.raw);
            }
            return QStringLiteral("—");
        case physical:
            return signal.physical ? QVariant(QString::number(*signal.physical, 'g', QLocale::FloatingPointShortest))
                                   : QVariant(QStringLiteral("—"));
        case unit: return QString::fromStdString(definition.unit);
        case label:
            return signal.label_index ? QVariant(QString::fromStdString(definition.labels[*signal.label_index].label))
                                      : QVariant{};
        case status: return signal_status(signal.status);
        }
        return {};
    }

    const core::DbcSignalDefinition* plottable(int row) const
    {
        const auto& entry = decoded_.signals[static_cast<std::size_t>(row)];
        return entry.status == core::DbcSignalStatus::decoded && entry.physical && std::isfinite(*entry.physical)
            ? &message_->signals[entry.definition_index] : nullptr;
    }

    void replace(application::DbcProfilePtr profile = {}, core::DecodedDbcFrame frame = {})
    {
        if (!profile_ && !profile) {
            return;
        }
        // Reset releases accessible cells indexed against the preceding frame.
        beginResetModel();
        message_ = profile ? profile->data.loaded.profile.definition(frame.key) : nullptr;
        profile_ = std::move(profile);
        decoded_ = std::move(frame);
        endResetModel();
    }

private:
    application::DbcProfilePtr profile_;
    const core::DbcMessageDefinition* message_{}; // Owned by profile_.
    core::DecodedDbcFrame decoded_;
};

SignalInspector::SignalInspector(QWidget* parent) : QWidget(parent)
{
    setMinimumWidth(278);
    setAttribute(Qt::WA_StyledBackground);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 6, 6, 6);
    layout->setSpacing(5);
    heading_ = new QHBoxLayout;
    title_ = new QLabel;
    title_->setObjectName(QStringLiteral("inspectorTitle"));
    heading_->addWidget(title_);
    status_mark_ = new SignalStatusMark;
    heading_->addStretch(1);
    heading_->addWidget(status_mark_);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("signalFrameStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    status_->setWordWrap(true);
    status_->setMaximumWidth(152);
    heading_->addWidget(status_);
    layout->addLayout(heading_);

    source_ = readout(QStringLiteral("signalSourceFrame"));
    layout->addWidget(source_);
    auto* messageRow = new QHBoxLayout;
    auto* messageLabel = new QLabel;
    message_ = readout(QStringLiteral("signalSourceMessage"));
    messageLabel->setBuddy(message_);
    // An ASCII BO_ name fits within the parser's physical line limit.
    message_->setMaxLength(static_cast<int>(io::dbc_max_line_bytes));
    messageRow->addWidget(messageLabel);
    messageRow->addWidget(message_, 1);
    layout->addLayout(messageRow);
    auto* details = new QWidget;
    details->setObjectName(QStringLiteral("signalFrameDetails"));
    auto* detailLayout = new QVBoxLayout(details);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->setSpacing(3);
    payload_ = readout(QStringLiteral("signalSourcePayload"));
    detailLayout->addWidget(payload_);
    auto* lineRow = new QHBoxLayout;
    auto* lineLabel = new QLabel;
    dbc_line_ = readout(QStringLiteral("signalDbcSourceLine"));
    lineLabel->setBuddy(dbc_line_);
    lineRow->addWidget(lineLabel);
    lineRow->addWidget(dbc_line_, 1);
    detailLayout->addLayout(lineRow);
    details->hide();
    layout->addWidget(details);

    profile_hint_ = new QLabel;
    profile_hint_->setObjectName(QStringLiteral("signalProfileHint"));
    profile_hint_->setTextFormat(Qt::PlainText);
    profile_hint_->setWordWrap(true);
    profile_hint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(profile_hint_);
    auto* searchRow = new QHBoxLayout;
    search_ = new QLineEdit;
    // A valid UTF-8 name uses no more UTF-16 code units than input bytes.
    static_assert(std::in_range<int>(io::dbc_max_line_bytes));
    search_->setMaxLength(static_cast<int>(io::dbc_max_line_bytes));
    search_->setObjectName(QStringLiteral("findFrameSignal"));

    search_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    search_status_ = new QLabel;
    search_status_->setObjectName(QStringLiteral("signalSearchStatus"));
    search_status_->hide();
    find_next_ = new QPushButton;
    find_next_->setObjectName(QStringLiteral("findNextFrameSignal"));

    searchRow->addWidget(search_, 1);
    searchRow->addWidget(search_status_);
    searchRow->addWidget(find_next_);
    layout->addLayout(searchRow);
    auto* table = table_ = new QTableView;
    table->setObjectName(QStringLiteral("dbcSignalTable"));

    model_ = new SignalTableModel(table);
    table->setModel(model_);
    table->setAlternatingRowColors(true);
    table->setMinimumHeight(120);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setTabKeyNavigation(false);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setWordWrap(false);
    table->verticalHeader()->hide();
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->verticalHeader()->setDefaultSectionSize(25);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->setColumnWidth(name, 135);
    table->setColumnWidth(raw, 110);
    table->setColumnWidth(physical, 115);
    table->setColumnWidth(unit, 82);
    table->setColumnWidth(label, 128);
    table->setColumnWidth(status, 190);
    layout->addWidget(table, 1);
    selected_signal_ = readout(QStringLiteral("selectedSignalName"));
    selected_signal_->setMaxLength(static_cast<int>(io::dbc_max_line_bytes));

    selected_value_ = readout(QStringLiteral("selectedSignalValue"));
    selected_value_->setMaxLength(static_cast<int>(io::dbc_max_line_bytes) + 128);
    auto* selectedRow = new QHBoxLayout;
    selectedRow->addWidget(selected_signal_, 1);
    selectedRow->addWidget(selected_value_, 1);
    plot_ = new QPushButton;
    plot_->setObjectName(QStringLiteral("plotSignal"));
    plot_->setEnabled(false);
    selectedRow->addWidget(plot_);
    add_plot_ = new QPushButton;
    add_plot_->setObjectName(QStringLiteral("addPlotSignal"));

    add_plot_->hide();
    selectedRow->addWidget(add_plot_);
    connect(add_plot_, &QPushButton::clicked, this, &SignalInspector::addPlotRequested);
    layout->addLayout(selectedRow);

    actions_ = new QHBoxLayout;
    go_to_source_ = new QPushButton;
    go_to_source_->setObjectName(QStringLiteral("goToSignalSource"));
    details_button_ = new QPushButton;
    details_button_->setObjectName(QStringLiteral("toggleSignalFrameDetails"));
    details_button_->setCheckable(true);
    actions_->addWidget(go_to_source_);
    actions_->addWidget(details_button_);
    actions_->addStretch();
    layout->addLayout(actions_);
    connect(details_button_, &QPushButton::toggled, details, &QWidget::setVisible);
    connect(go_to_source_, &QPushButton::clicked, this, &SignalInspector::sourceRequested);
    connect(plot_, &QPushButton::clicked, this, &SignalInspector::plotRequested);
    connect(search_, &QLineEdit::textChanged, this, [this] { findSignal(false); });
    connect(search_, &QLineEdit::returnPressed, this, [this] { findSignal(true); });
    connect(find_next_, &QPushButton::clicked, this, [this] { findSignal(true); });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &SignalInspector::updateSignalSelection);
    connect(model_, &QAbstractItemModel::modelReset, this, [this] {
        updateSignalSelection();
        search_->setEnabled(model_->rowCount() != 0);
        findSignal(false);
    });
    bindLanguage(this, [=, this] {
        setAccessibleName(tr("Signal Inspector"));
        title_->setText(tr("Signal Inspector"));
        source_->setAccessibleName(tr("Source frame with timestamp and file line"));
        messageLabel->setText(tr("DBC Message"));
        message_->setAccessibleName(tr("DBC message name"));
        payload_->setAccessibleName(tr("Source CAN payload and DLC"));
        lineLabel->setText(tr("DBC Source Line"));
        dbc_line_->setAccessibleName(tr("DBC source line"));
        search_->setAccessibleName(tr("Find signal in this frame"));
        search_->setPlaceholderText(tr("Find signal in this frame"));
        search_status_->setText(tr("No match"));
        find_next_->setText(tr("Next"));
        find_next_->setAccessibleName(tr("Find next signal in this frame"));
        table->setAccessibleName(tr("Decoded CAN signals"));
        selected_signal_->setAccessibleName(tr("Full selected signal name"));
        selected_signal_->setPlaceholderText(tr("Select a signal for its full name"));
        selected_value_->setAccessibleName(tr("Selected signal physical value and exact raw value"));
        plot_->setText(tr("Plot signal"));
        add_plot_->setText(tr("Add to plot"));
        add_plot_->setAccessibleName(tr("Add selected signal to comparison"));
        go_to_source_->setText(tr("Go to Source Frame"));
        details_button_->setText(tr("Frame Details"));
        Q_EMIT model_->headerDataChanged(Qt::Horizontal, 0, column_count - 1);
        if (model_->rowCount()) {
            Q_EMIT model_->dataChanged(model_->index(0, 0), model_->index(model_->rowCount() - 1, column_count - 1));
        }
        updateSignalSelection();
    });
    clear();
}

void SignalInspector::setCompactHeader(QHBoxLayout& pinned, bool compact)
{
    auto* bar = pinned.parentWidget();
    if (compact == (go_to_source_->parentWidget() == bar)) {
        return;
    }
    const bool hadFocus = go_to_source_->hasFocus();
    if (compact) {
        bar->show();
        pinned.insertWidget(0, title_);
        pinned.addWidget(go_to_source_);
    } else {
        heading_->insertWidget(0, title_);
        actions_->insertWidget(0, go_to_source_);
        QWidget::setTabOrder(add_plot_, go_to_source_);
        QWidget::setTabOrder(go_to_source_, details_button_);
        bar->hide();
    }
    title_->show();
    go_to_source_->show();
    if (hadFocus) {
        go_to_source_->setFocus(Qt::OtherFocusReason);
    }
}

void SignalInspector::revealFocusedSourceCommand(QScrollArea& workspace)
{
    if (go_to_source_->hasFocus() && workspace.isAncestorOf(go_to_source_)) {
        workspace.ensureWidgetVisible(go_to_source_, 0, 0);
    }
}

void SignalInspector::clear()
{
    source_->clear();
    source_->setPlaceholderText(tr("Select a CAN frame to inspect its source and signals"));
    message_->clear();
    dbc_line_->clear();
    payload_->clear();
    profile_hint_->clear();
    profile_hint_->hide();
    setFrameStatus(tr("No Frame Selected"), StatusTone::neutral);
    go_to_source_->setEnabled(false);
    details_button_->setChecked(false);
    details_button_->setEnabled(false);
    search_->setEnabled(false);
    find_next_->setEnabled(false);
    model_->replace();
}

void SignalInspector::focusSignals()
{
    QWidget* target = model_->rowCount() > 0 ? static_cast<QWidget*>(table_) : source_;
    if (target == table_ && !table_->currentIndex().isValid()) {
        table_->setCurrentIndex(model_->index(0, name));
    }
    target->setFocus(Qt::OtherFocusReason);
}

bool SignalInspector::focusSignal(const std::string& signalName)
{
    const auto expected = QString::fromStdString(signalName);
    for (int row = 0; row < model_->rowCount(); ++row) {
        const auto index = model_->index(row, name);
        if (index.data().toString() == expected) {
            table_->setCurrentIndex(index);
            table_->scrollTo(index);
            table_->setFocus(Qt::OtherFocusReason);
            return true;
        }
    }
    return false;
}

void SignalInspector::findSignal(bool next)
{
    const auto query = search_->text().trimmed();
    const int count = model_->rowCount();
    find_next_->setEnabled(count != 0 && !query.isEmpty());
    search_status_->hide();
    if (!find_next_->isEnabled()) {
        return;
    }
    const int current = table_->currentIndex().row();
    const int first = next ? current + 1 : 0;
    for (int offset = 0; offset < count; ++offset) {
        const auto match = model_->index((first + offset) % count, name);
        if (match.data().toString().contains(query, Qt::CaseInsensitive)) {
            table_->setCurrentIndex(match);
            table_->scrollTo(match);
            return;
        }
    }
    search_status_->show();
}

void SignalInspector::setComparisonAvailable(bool available)
{
    add_plot_->setVisible(available);
    add_plot_->setEnabled(plot_->isEnabled());
}

void SignalInspector::updateSignalSelection()
{
    const auto rows = table_->selectionModel()->selectedRows(name);
    plot_->setEnabled(!rows.isEmpty() && model_->plottable(rows.front().row()));
    add_plot_->setEnabled(plot_->isEnabled());
    if (rows.isEmpty()) {
        selected_signal_->clear();
        selected_value_->clear();
        return;
    }
    const auto selected = rows.front();
    selected_signal_->setText(selected.data().toString());
    selected_signal_->setCursorPosition(0);
    const auto physicalValue = selected.siblingAtColumn(physical).data().toString();
    const auto units = selected.siblingAtColumn(unit).data().toString();
    const auto rawValue = selected.siblingAtColumn(raw).data().toString();
    const auto measured = units.isEmpty() || physicalValue == QStringLiteral("—")
        ? physicalValue : physicalValue + QLatin1Char(' ') + units;
    selected_value_->setText(tr("%1 · Raw %2").arg(measured, rawValue));
    selected_value_->setCursorPosition(0);
}

std::optional<std::string> SignalInspector::selectedPlotSignal() const
{
    const auto rows = table_->selectionModel()->selectedRows(name);
    if (!rows.isEmpty()) {
        if (const auto* definition = model_->plottable(rows.front().row())) {
            return definition->name;
        }
    }
    return {};
}

void SignalInspector::setProfileHint(const QString& hint)
{
    profile_hint_->setText(hint);
    profile_hint_->setVisible(!hint.isEmpty());
}

void SignalInspector::setFrameStatus(const QString& text, StatusTone tone)
{
    status_mark_->setTone(tone);
    DesktopTheme::setStatus(*status_, text, tone);
}

void SignalInspector::showFrame(const io::ParsedCandumpFrame& source, core::FrameIndex index,
                                core::CanTimestamp origin, application::DbcProfilePtr profile,
                                const QString& missingProfileHint, bool languageOnly)
{
    const auto& frame = source.frame;
    const auto payload = display_payload(frame);
    source_->setText(tr("Frame %1 · Line %2 · %3 · %4 %5 · %6 s · Relative %7 s · Data %8")
        .arg(static_cast<std::uint64_t>(index) + 1).arg(source.line_number)
        .arg(QString::fromStdString(frame.interface_name),
             frame.id_format == core::CanIdFormat::extended ? tr("Extended") : tr("Standard"),
             display_can_id(frame.id, frame.id_format), display_timestamp(frame.timestamp),
             display_relative_timestamp(frame.timestamp, origin), payload));
    source_->setCursorPosition(0);
    payload_->setText(tr("DLC %1 · Data %2").arg(frame.payload_size).arg(payload));
    payload_->setCursorPosition(0);
    go_to_source_->setEnabled(true);
    details_button_->setEnabled(true);
    message_->clear();
    dbc_line_->clear();
    setProfileHint(profile ? QString{} : missingProfileHint);
    if (!profile) {
        setFrameStatus(tr("Missing Profile"), StatusTone::warning);
        model_->replace();
        return;
    }
    const auto& definitions = profile->data.loaded.profile;
    auto decoded = core::decode_frame(definitions, frame);
    if (const auto* definition = definitions.definition(decoded.key)) {
        message_->setText(QString::fromStdString(definition->name));
        message_->setCursorPosition(0);
        dbc_line_->setText(QString::number(definition->line));
        if (decoded.status == core::DbcFrameStatus::short_payload) {
            setProfileHint(tr("Payload has %1 of the %2 bytes required by the DBC message.")
                .arg(frame.payload_size).arg(static_cast<unsigned>(definition->payload_size)));
        }
    }
    const auto result = frame_status(decoded.status);
    setFrameStatus(result.text, result.tone);
    if (!languageOnly) model_->replace(std::move(profile), std::move(decoded));
}

} // namespace adw::desktop
