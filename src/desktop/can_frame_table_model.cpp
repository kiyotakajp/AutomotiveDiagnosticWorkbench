#include "desktop_language.hpp"
#include "can_frame_table_model.hpp"
#include "frame_display.hpp"

#include <QFontDatabase>

#include <algorithm>
#include <utility>

namespace adw::desktop {
namespace {

enum Column { timestamp, interface_name, identifier, id_type, length, payload, column_count };

} // namespace

CanFrameTableModel::CanFrameTableModel(QObject* parent) : QAbstractTableModel(parent)
{
    connect(&DesktopLanguage::instance(), &DesktopLanguage::languageChanged, this, [this] {
        Q_EMIT headerDataChanged(Qt::Horizontal, 0, column_count - 1);
        if (rowCount()) {
            Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, column_count - 1));
        }
    });
}

int CanFrameTableModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : std::min(page_size, frameCount() - firstRow());
}

int CanFrameTableModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : column_count;
}

QVariant CanFrameTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.model() != this || index.row() >= rowCount() || index.column() >= column_count) {
        return {};
    }
    const auto& parsed = log_->at(sourceIndex(index.row()));
    const auto& frame = parsed.frame;
    const bool extended = frame.id_format == core::CanIdFormat::extended;
    const auto column = index.column();
    if (role == Qt::ToolTipRole) {
        if (column == interface_name) {
            return tr("%1 · Source line %2").arg(QString::fromStdString(frame.interface_name),
                                                 QString::number(static_cast<qulonglong>(parsed.line_number)));
        }
        return tr("Source line %1").arg(static_cast<qulonglong>(parsed.line_number));
    }
    if (role == Qt::FontRole && (column == timestamp || column == identifier || column == length || column == payload)) {
        return QFontDatabase::systemFont(QFontDatabase::FixedFont);
    }
    if (role == Qt::TextAlignmentRole && column == length) {
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole) {
        return {};
    }
    switch (column) {
    case timestamp: return display_timestamp(frame.timestamp);
    case interface_name: return QString::fromStdString(frame.interface_name);
    case identifier: return display_can_id(frame.id, frame.id_format);
    case id_type: return extended ? tr("Extended") : tr("Standard");
    case length: return static_cast<int>(frame.payload_size);
    case payload: return display_payload(frame);
    default: return {};
    }
}

QVariant CanFrameTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation == Qt::Vertical && section >= 0 && section < rowCount()) {
        if (role == Qt::DisplayRole) {
            return sourceIndex(section) + 1;
        }
        if (role == Qt::ToolTipRole) {
            return tr("Frame number in the original log");
        }
    }
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole) {
        switch (section) {
        case timestamp: return tr("Timestamp (s)");
        case interface_name: return tr("Interface");
        case identifier: return tr("CAN ID (hex)");
        case id_type: return tr("ID Type");
        case length: return tr("DLC / Length");
        case payload: return tr("Data (hex)");
        default: return {};
        }
    }
    return QAbstractTableModel::headerData(section, orientation, role);
}

void CanFrameTableModel::replace(std::shared_ptr<const application::CanLog> log)
{
    beginResetModel();
    log_ = std::move(log);
    matches_.reset();
    page_ = 0;
    endResetModel();
}

bool CanFrameTableModel::setMatches(std::shared_ptr<const std::vector<core::FrameIndex>> matches)
{
    if (!matches_ && !matches) {
        return false;
    }
    beginResetModel();
    matches_ = std::move(matches);
    page_ = 0;
    endResetModel();
    return true;
}

int CanFrameTableModel::sourceFrameCount() const
{
    return log_ ? static_cast<int>(log_->size()) : 0;
}

core::FrameIndex CanFrameTableModel::sourceIndex(int row) const
{
    const auto offset = static_cast<core::FrameIndex>(firstRow() + row);
    return matches_ ? (*matches_)[offset] : offset;
}

int CanFrameTableModel::frameCount() const
{
    return matches_ ? static_cast<int>(matches_->size()) : sourceFrameCount();
}

int CanFrameTableModel::pageCount() const
{
    return (frameCount() + page_size - 1) / page_size;
}

void CanFrameTableModel::setPage(int page)
{
    if (page < 0 || page >= pageCount() || page == page_) {
        return;
    }
    // Qt's accessible table caches children by model index. Reset invalidates the old page.
    beginResetModel();
    page_ = page;
    endResetModel();
}

} // namespace adw::desktop
