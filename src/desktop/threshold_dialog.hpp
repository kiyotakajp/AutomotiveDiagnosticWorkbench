#pragma once

#include <adw/application/threshold_session.hpp>
#include <functional>
#include "localized_result_dialog.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableView;
class QTimer;

namespace adw::desktop {
class ThresholdTable;

class ThresholdDialog final : public LocalizedResultDialog {
    Q_OBJECT
public:
    explicit ThresholdDialog(QWidget* parent, QMenu* languageMenu);
    void setContext(std::shared_ptr<const application::TimeSeriesSnapshot> snapshot, const QString& title,
                    const QString& unit);

Q_SIGNALS:
    void showFrame(core::FrameIndex index);

private:
    void clearResults();
    void run();
    void poll();
    void navigate(bool confirmation);
    void enableNavigation();
    void renderStatus();
    enum class Status { idle, invalid, scanning, cancelled, failed, complete };
    std::function<void()> refreshText_;
    Status state_{Status::idle};
    core::ThresholdRule applied_{};
    application::ThresholdSession session_;
    std::shared_ptr<const application::TimeSeriesSnapshot> snapshot_;
    QString unit_;
    QLabel *signal_{}, *status_{}, *selection_{};
    QComboBox* direction_{};
    QLineEdit *threshold_{}, *hysteresis_{}, *dwell_{};
    QPushButton *run_{}, *cancel_{}, *cross_{}, *confirm_{};
    QTableView* table_{};
    ThresholdTable* model_{};
    QSpinBox* page_{};
    QTimer* timer_{};
};
} // namespace adw::desktop
