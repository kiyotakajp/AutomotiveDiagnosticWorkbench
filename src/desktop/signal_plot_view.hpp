#pragma once

#include <adw/application/time_series.hpp>

#include <QImage>
#include <QWidget>

namespace adw::desktop {

class SignalPlotView final : public QWidget {
    Q_OBJECT
public:
    struct Selection {
        bool gap{};
        std::size_t row{};
        bool operator==(const Selection&) const = default;
    };

    struct Interval {
        std::uint64_t first{}, last{};
        bool operator==(const Interval&) const = default;
    };
    [[nodiscard]] Interval dataExtent() const { return data_extent_; }
    [[nodiscard]] Interval timeline() const { return extent_; }
    [[nodiscard]] QRectF plotRect() const;
    [[nodiscard]] Interval viewport() const { return view_; }
    void setScalePeers(std::vector<const application::TimeSeriesSnapshot*> peers);
    [[nodiscard]] std::pair<double, double> valueRange() const { return {low_, high_}; }
    void setTimeline(Interval extent, Interval window);

    explicit SignalPlotView(QWidget* parent = nullptr);
    void setSeries(const application::TimeSeriesSnapshot* snapshot, QString unit = {});
    void selectFrame(core::FrameIndex index);
    void clearSelection();
    void fit();
    void zoom(bool in);
    [[nodiscard]] std::optional<Selection> selection() const { return selection_; }
    [[nodiscard]] core::FrameIndex sourceIndex(Selection item) const;

Q_SIGNALS:
    void pointChosen();
    void viewportChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void changeEvent(QEvent*) override;
    bool event(QEvent*) override;

private:
    using Key = std::pair<std::int64_t, core::FrameIndex>;


    [[nodiscard]] Key key(Selection item) const;
    [[nodiscard]] QPointF position(Selection item) const;
    [[nodiscard]] std::optional<Selection> nearest(QPointF cursor) const;
    void step(int direction);
    void choose(Selection item);
    void zoomAt(bool in, double fraction);
    void pan(Interval initial, double fraction);
    void place(std::uint64_t first, std::uint64_t span);
    void rebuild(QRectF plot);
    void invalidate();
    void updateAxisMetrics();
    [[nodiscard]] int axisFooterHeight() const;
    int tickHeight_{};
    int captionHeight_{};

    const application::TimeSeriesSnapshot* snapshot_{};
    std::vector<const application::TimeSeriesSnapshot*> scalePeers_;
    QString unit_;
    std::optional<Selection> selection_;
    Interval data_extent_, extent_, view_, drag_view_;
    QPointF pressed_;
    bool pressing_{}, dragging_{};
    double low_{}, high_{1};
    QImage cache_;
};

[[nodiscard]] QString gapDescription(const core::TimeSeriesGap& gap);

} // namespace adw::desktop
