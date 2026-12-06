#pragma once

#include <adw/application/import_session.hpp>
#include <adw/core/traffic_analysis.hpp>

namespace adw::application {

class IntervalSession {
public:
    using Scanner = std::function<core::IntervalResult(const core::FrameSequence&, core::FrameIndex,
                                                        core::FrameIndex, std::stop_token)>;
    explicit IntervalSession(Scanner scanner = core::measure_interval);
    ~IntervalSession();
    IntervalSession(const IntervalSession&) = delete;
    IntervalSession& operator=(const IntervalSession&) = delete;

    // Owner-thread API. Both endpoints refer to log; the worker keeps the snapshot alive.
    void submit(std::shared_ptr<const CanLog> log, core::FrameIndex start, core::FrameIndex end);
    void invalidate();
    [[nodiscard]] bool active() const { return worker_ || ready_; }
    [[nodiscard]] std::optional<core::IntervalResult> poll();

private:
    struct Request {
        std::shared_ptr<const CanLog> log;
        core::FrameIndex start, end;
    };
    struct Job;
    void launch(Request request);
    Scanner scanner_;
    std::shared_ptr<Job> worker_;
    std::optional<Request> pending_;
    std::optional<core::IntervalResult> ready_;
    std::uint64_t generation_{};
};

} // namespace adw::application
