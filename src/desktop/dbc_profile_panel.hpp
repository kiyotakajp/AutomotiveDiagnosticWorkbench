#pragma once

#include <functional>

#include "desktop_theme.hpp"

#include <adw/application/dbc_profile_session.hpp>

#include <QWidget>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTimer;

namespace adw::desktop {

class BindingIndicator;

[[nodiscard]] std::variant<application::HashedDbc, io::DbcLoadIssue>
loadHashedDbc(const std::filesystem::path& path, std::stop_token stop);

class DbcProfilePanel final : public QWidget {
    Q_OBJECT
public:
    enum class LogAvailability { no_log, empty, has_frames };

    explicit DbcProfilePanel(application::DbcProfileSession::Loader loader, QWidget* parent = nullptr);
    void choose();
    [[nodiscard]] bool open(const QString& fileName);
    void cancel();
    [[nodiscard]] bool active() const noexcept { return session_.active(); }
    [[nodiscard]] bool canChoose() const noexcept { return isEnabled() && !active(); }
    void setLogContext(bool importing, LogAvailability availability);
    void setTargetInterface(const QString& interfaceName);
    void clearBinding();
    void applyAppearance(std::optional<Appearance> appearance);
    [[nodiscard]] application::DbcProfilePtr boundProfile(const QString& interfaceName) const;
    [[nodiscard]] QString missingProfileHint() const;

Q_SIGNALS:
    void profileContextChanged();
    void loadStateChanged();
    void inspectRequested();
    void becameIdle();

private:
    enum class LoadPhase { idle, loading, cancelling, succeeded, failed, cancelled };
    struct LoadAttempt {
        LoadPhase phase{};
        QString path;
        std::function<QString()> diagnostic;
    };

    static QString explanation(const io::DbcLoadIssue& issue);
    [[nodiscard]] QString waitForBindingHint() const;
    void bindSelectedInterface();
    void poll();
    void refreshAttempt();
    void refreshWorkflow();

    application::DbcProfileSession session_;
    application::DbcProfilePtr profile_;
    QString selected_interface_;
    QString bound_interface_;
    LoadAttempt attempt_;
    bool importing_log_{};
    LogAvailability log_availability_{LogAvailability::no_log};
    QLineEdit* profile_name_{};
    QLabel* status_{};
    BindingIndicator* binding_{};
    QLabel* hint_{};
    QProgressBar* busy_{};
    FocusRingButton* load_{};
    FocusRingButton* bind_{};
    FocusRingButton* inspect_{};
    QPushButton* unbind_{};
    FocusRingButton* cancel_{};
    QPushButton* details_button_{};
    QPlainTextEdit* details_{};
    QTimer* timer_{};
};

} // namespace adw::desktop
