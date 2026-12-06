#pragma once

#include <adw/application/import_session.hpp>
#include <adw/core/traffic_analysis.hpp>

#include <QAbstractTableModel>

namespace adw::desktop {

class CanFrameTableModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    static constexpr int page_size = 512;

    explicit CanFrameTableModel(QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

    void replace(std::shared_ptr<const application::CanLog> log);
    [[nodiscard]] bool setMatches(std::shared_ptr<const std::vector<core::FrameIndex>> matches);
    [[nodiscard]] std::shared_ptr<const std::vector<core::FrameIndex>> appliedMatches() const { return matches_; }
    [[nodiscard]] int sourceFrameCount() const;
    [[nodiscard]] core::FrameIndex sourceIndex(int row) const;
    [[nodiscard]] int frameCount() const;
    [[nodiscard]] int pageCount() const;
    [[nodiscard]] int page() const { return page_; }
    [[nodiscard]] int firstRow() const { return page_ * page_size; }
    void setPage(int page);

private:
    std::shared_ptr<const application::CanLog> log_;
    std::shared_ptr<const std::vector<core::FrameIndex>> matches_;
    int page_{};
};

} // namespace adw::desktop
