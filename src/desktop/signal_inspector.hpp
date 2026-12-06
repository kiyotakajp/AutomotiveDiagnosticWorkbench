#pragma once

#include <adw/application/dbc_profile_session.hpp>
#include <adw/core/traffic_analysis.hpp>
#include <adw/io/candump_parser.hpp>

#include <QWidget>

class QLabel;
class QHBoxLayout;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QTableView;

namespace adw::desktop {

class SignalTableModel;
class SignalStatusMark;
enum class StatusTone;

class SignalInspector final : public QWidget {
    Q_OBJECT
public:
    explicit SignalInspector(QWidget* parent = nullptr);
    void clear();
    void setCompactHeader(QHBoxLayout& pinned, bool compact);
    void revealFocusedSourceCommand(QScrollArea& workspace);
    void setComparisonAvailable(bool available);
    void focusSignals();
    bool focusSignal(const std::string& name);
    [[nodiscard]] std::optional<std::string> selectedPlotSignal() const;
    void setProfileHint(const QString& hint);
    void showFrame(const io::ParsedCandumpFrame& source, core::FrameIndex index, core::CanTimestamp origin,
                   application::DbcProfilePtr profile, const QString& missingProfileHint = {}, bool languageOnly = false);

Q_SIGNALS:
    void sourceRequested();
    void plotRequested();
    void addPlotRequested();

private:
    void findSignal(bool next);
    void updateSignalSelection();
    void setFrameStatus(const QString& text, StatusTone tone);

    QLineEdit* source_{};
    QLineEdit* message_{};
    QLineEdit* dbc_line_{};
    QLineEdit* payload_{};
    QLineEdit* search_{};
    QLineEdit* selected_signal_{};
    QLineEdit* selected_value_{};
    QLabel* status_{};
    SignalStatusMark* status_mark_{};
    QLabel* profile_hint_{};
    QLabel* search_status_{};
    QPushButton* find_next_{};
    QPushButton* details_button_{};
    QPushButton* go_to_source_{};
    QLabel* title_{};
    QHBoxLayout* heading_{};
    QHBoxLayout* actions_{};
    QPushButton* plot_{};
    QPushButton* add_plot_{};
    QTableView* table_{};
    SignalTableModel* model_{};
};

} // namespace adw::desktop
