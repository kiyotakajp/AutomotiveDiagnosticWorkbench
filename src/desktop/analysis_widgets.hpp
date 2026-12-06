#pragma once

#include <functional>

#include <adw/application/analysis_session.hpp>

#include <QWidget>

class QBoxLayout;
class QColor;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableView;

namespace adw::desktop {

class FilterPanel final : public QWidget {
    Q_OBJECT
public:
    FilterPanel();
    [[nodiscard]] std::variant<core::TrafficFilter, core::FilterError> read() const;
    void reset();
    void setAvailable(bool available);
    void setBusy(bool busy);
    void setStatus(std::function<QString()> status);
    void setProgress(const application::AnalysisUpdate& update);

Q_SIGNALS:
    void edited();
    void applyRequested();
    void clearRequested();
    void cancelRequested();

private:
    std::function<QString()> status_text_;
    QWidget* inputs_{};
    QWidget* advanced_{};
    QLineEdit* interface_{};
    QLineEdit* id_{};
    QComboBox* format_{};
    QLineEdit* from_{};
    QLineEdit* through_{};
    QLineEdit* payload_{};
    QPushButton* apply_{};
    QPushButton* clear_{};
    QPushButton* cancel_{};
    QLabel* status_{};
    QProgressBar* progress_{};
};

class TrafficStatisticsModel;

class StatisticsPanel final : public QWidget {
    Q_OBJECT
public:
    StatisticsPanel();
    void replace(std::shared_ptr<const core::TrafficStatistics> statistics);
    void setWarningColor(const QColor& color);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void goTo(int page);
    void updateControls();
    void arrangeControls();

    TrafficStatisticsModel* model_{};
    QBoxLayout* controls_{};
    QTableView* table_{};
    QComboBox* order_{};
    QPushButton* previous_{};
    QPushButton* next_{};
    QSpinBox* page_{};
    QLabel* range_{};
};

} // namespace adw::desktop
