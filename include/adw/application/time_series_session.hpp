#pragma once

#include <adw/application/time_series.hpp>

#include <functional>

namespace adw::application {

struct TimeSeriesRequest {
    std::shared_ptr<const CanLog> log;
    DbcProfilePtr profile;
    std::string bound_interface;
    core::TimeSeriesSelection selection;
    bool operator==(const TimeSeriesRequest&) const = default;
};

using TimeSeriesId = std::uint64_t;
struct TimeSeriesOutcome {
    TimeSeriesId id{};
    TimeSeriesSnapshotResult result;
};

// Owner-thread interface. Only owned data and the builder cross to the worker.
// An injected builder must be safe to destroy and finish after the session closes.
class TimeSeriesSession {
public:
    using Builder = std::function<TimeSeriesSnapshotResult(const TimeSeriesRequest&, std::stop_token)>;
    explicit TimeSeriesSession(Builder builder = {});
    ~TimeSeriesSession();
    TimeSeriesSession(const TimeSeriesSession&) = delete;
    TimeSeriesSession& operator=(const TimeSeriesSession&) = delete;

    [[nodiscard]] TimeSeriesId submit(TimeSeriesRequest request);
    void cancel();
    void invalidate();
    [[nodiscard]] bool active() const noexcept { return worker_ || ready_; }
    [[nodiscard]] std::optional<TimeSeriesOutcome> poll();

private:
    struct Job;
    struct Pending {
        TimeSeriesId id;
        TimeSeriesRequest request;
    };
    void launch(Pending pending);

    Builder builder_;
    TimeSeriesId current_{};
    bool cancelling_{};
    std::optional<Pending> pending_;
    std::optional<TimeSeriesOutcome> ready_;
    std::shared_ptr<Job> worker_;
};

} // namespace adw::application
