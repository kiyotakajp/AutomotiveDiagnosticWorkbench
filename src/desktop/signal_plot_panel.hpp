#pragma once

#include <functional>

#include <adw/application/time_series_session.hpp>

#include <QWidget>

class QComboBox;
class QVBoxLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTimer;

class QMenu;

namespace adw::desktop {

class SignalPlotView;
class ThresholdDialog;

class SignalPlotPanel final : public QWidget {
    Q_OBJECT
public:
    explicit SignalPlotPanel(application::TimeSeriesSession::Builder builder = {}, QWidget* parent = nullptr, QMenu* languageMenu = nullptr);
    void open(application::TimeSeriesRequest request, core::FrameIndex frame);
    void add(application::TimeSeriesRequest request, core::FrameIndex frame);
    [[nodiscard]] bool canAdd() const;
    void dismiss();
    void contextChanged(const std::shared_ptr<const application::CanLog>& log, const application::DbcProfilePtr& profile);
    void monitorSelection(core::FrameIndex frame);
    void setSourceHidden(bool hidden);
    [[nodiscard]] const application::TimeSeriesRequest* request() const { return request_ ? &*request_ : nullptr; }
    [[nodiscard]] std::optional<core::FrameIndex> source() const;
    [[nodiscard]] QWidget* focusTarget() const;

Q_SIGNALS:
    void sourceRequested(bool focus, bool clearFilters);
    void sourceChanged();
    void comparisonAvailable(bool available);
    void closeRequested();
    void collapseChanged(bool collapsed);

private:
    struct Lane {
        SignalPlotView* view{};
        QLabel* label{};
        application::TimeSeriesRequest request;
        QString title, unit;
        std::shared_ptr<const application::TimeSeriesSnapshot> snapshot;
        std::optional<core::FrameIndex> lastFrame;
    };
    void prepare(application::TimeSeriesRequest request, core::FrameIndex frame);
    void activate(int index);
    void removeActive();
    void resetLanes();
    void refreshControls();
    void connectView(SignalPlotView* view);
    void synchronizeTime();
    void start();
    void invalidateRequest();
    void poll();
    void clearSeries();
    void updateCard();
    static QString plotTitle(const application::TimeSeriesRequest& request, const QString& unit);
    void refreshLanguage();
    void showSampleCounts();
    void setStatus(std::function<QString()> render);
    std::function<QString()> status_text_;
    void collapse(bool collapsed);

    application::TimeSeriesSession session_;
    std::optional<application::TimeSeriesRequest> request_;
    std::shared_ptr<const application::TimeSeriesSnapshot> snapshot_;
    std::vector<Lane> lanes_;
    int active_{};
    SignalPlotView* primary_{};
    QVBoxLayout* laneLayout_{};
    QComboBox* selector_{};
    QPushButton* remove_{};
    std::optional<application::TimeSeriesId> current_;
    std::optional<core::FrameIndex> initial_;
    QString unit_;
    QWidget* body_{};
    QLineEdit *title_{}, *time_{}, *value_{}, *location_{};
    QLabel *status_{}, *hint_{};
    QProgressBar* progress_{};
    QPushButton *cancel_{}, *retry_{}, *collapse_{}, *close_{}, *go_{}, *clear_filters_{};
    ThresholdDialog* events_{};
    QPushButton* eventButton_{};
    QWidget* tools_{};
    SignalPlotView* view_{};
    QTimer* timer_{};
};

} // namespace adw::desktop
