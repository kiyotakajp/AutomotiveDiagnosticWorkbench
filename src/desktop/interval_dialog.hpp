#pragma once

#include <adw/application/interval_session.hpp>
#include "localized_result_dialog.hpp"

class QLabel;
class QTimer;
class QMenu;

namespace adw::desktop {

class IntervalField;

class IntervalDialog final : public LocalizedResultDialog {
    Q_OBJECT
public:
    IntervalDialog(QWidget* parent, QMenu& languageMenu, application::IntervalSession::Scanner scanner);
    void setLog(std::shared_ptr<const application::CanLog> log);
    void markStart(core::FrameIndex index);
    void markEnd(core::FrameIndex index);
    [[nodiscard]] bool hasStart() const { return start_.has_value(); }
    [[nodiscard]] QString statusText() const;

Q_SIGNALS:
    void measurementReady();
    void scanFinished();

private:
    enum class State { noStart, startMarked, sameFrame, otherInterface, measuring, complete, failed };
    State state_{State::noStart};
    void renderMarks();
    void clearEnd();
    void poll();
    application::IntervalSession session_;
    std::shared_ptr<const application::CanLog> log_;
    std::optional<core::FrameIndex> start_;
    std::optional<core::FrameIndex> end_;
    IntervalField* start_bytes_{};
    IntervalField* end_bytes_{};
    IntervalField* start_label_{};
    IntervalField* end_label_{};
    IntervalField* duration_{};
    IntervalField* count_{};
    QLabel* status_{};
    QTimer* timer_{};
};

} // namespace adw::desktop
