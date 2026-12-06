#pragma once

#include <adw/application/comparison_session.hpp>
#include <QWidget>
#include <functional>

class QAction;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableView;
class QTimer;

namespace adw::desktop {

class ComparisonModel;

class ComparisonPanel final : public QWidget {
    Q_OBJECT
public:
    ComparisonPanel(QAction& openAction, application::ComparisonSession::Comparator comparator);
    void setLog(std::shared_ptr<const application::CanLog> log, const QString& path);
    [[nodiscard]] bool open(const QString& path);
    void cancel();
    void focusTable();

private:
    void poll();
    void sizeColumns();
    void updatePage();
    void updateRange();
    void updateSources();
    void setStatus(std::function<QString()> render);

    application::ComparisonSession session_;
    application::ComparisonSource a_;
    QString attempted_;
    bool cancelling_{};
    std::function<QString()> statusText_;
    ComparisonModel* model_{};
    QTableView* table_{};
    QLabel* range_{};
    QSpinBox* page_{};
    QLabel* status_{};
    QLabel* source_a_{};
    QLabel* source_b_{};
    QLineEdit* path_a_{};
    QLineEdit* path_b_{};
    QPushButton* cancel_{};
    QTimer* timer_{};
};

} // namespace adw::desktop
