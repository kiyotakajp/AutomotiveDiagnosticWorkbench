#pragma once

#include <adw/application/time_series.hpp>
#include <adw/core/threshold_events.hpp>
#include <functional>

namespace adw::application {

struct ThresholdRequest {
    std::shared_ptr<const TimeSeriesSnapshot> snapshot;
    core::ThresholdRule rule;
};

struct ThresholdOutcome {
    ThresholdRequest request;
    core::ThresholdResult result;
};

// Owner-thread API. One running scan, one replaceable request.
class ThresholdSession {
public:
    using Detector = std::function<core::ThresholdResult(const core::TimeSeries&, const core::ThresholdRule&, std::stop_token)>;
    explicit ThresholdSession(Detector detector = core::detect_threshold_events);
    ~ThresholdSession();
    ThresholdSession(const ThresholdSession&) = delete;
    ThresholdSession& operator=(const ThresholdSession&) = delete;
    void submit(ThresholdRequest request);
    void invalidate();
    [[nodiscard]] bool active() const { return worker_ || ready_; }
    [[nodiscard]] std::optional<ThresholdOutcome> poll();

private:
    struct Job;
    void launch(ThresholdRequest request);
    Detector detector_;
    std::shared_ptr<Job> worker_;
    std::optional<ThresholdRequest> pending_;
    std::optional<ThresholdOutcome> ready_;
    std::uint64_t generation_{};
};

} // namespace adw::application
