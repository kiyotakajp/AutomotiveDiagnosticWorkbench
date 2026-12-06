#include <adw/application/threshold_session.hpp>

#include <atomic>
#include <thread>
#include <utility>

namespace adw::application {

struct ThresholdSession::Job {
    ThresholdRequest request;
    std::uint64_t generation{};
    std::stop_source stop;
    std::atomic<bool> done{};
    core::ThresholdResult result{core::ThresholdError::resource_error};
};

ThresholdSession::ThresholdSession(Detector detector) : detector_(std::move(detector)) {}

ThresholdSession::~ThresholdSession()
{
    invalidate();
}

void ThresholdSession::invalidate()
{
    ++generation_;
    pending_.reset();
    ready_.reset();
    if (worker_) {
        worker_->stop.request_stop();
    }
}

void ThresholdSession::submit(ThresholdRequest request)
{
    invalidate();
    if (worker_) {
        pending_ = std::move(request);
    } else {
        launch(std::move(request));
    }
}

void ThresholdSession::launch(ThresholdRequest request)
{
    if (!request.snapshot || !core::valid_threshold_rule(request.rule)) {
        const auto error = request.snapshot ? core::ThresholdError::invalid_rule : core::ThresholdError::invalid_series;
        ready_.emplace(ThresholdOutcome{std::move(request), error});
        return;
    }
    try {
        auto job = std::make_shared<Job>();
        job->request = request;
        job->generation = generation_;
        std::thread([job, detect = detector_] {
            try {
                job->result = detect(job->request.snapshot->series, job->request.rule, job->stop.get_token());
            } catch (...) {
                job->result = core::ThresholdError::resource_error;
            }
            job->done.store(true, std::memory_order_release);
        }).detach();
        worker_ = std::move(job);
    } catch (...) {
        ready_.emplace(ThresholdOutcome{std::move(request), core::ThresholdError::resource_error});
    }
}

std::optional<ThresholdOutcome> ThresholdSession::poll()
{
    if (worker_ && worker_->done.load(std::memory_order_acquire)) {
        auto finished = std::exchange(worker_, {});
        // Acquire above ends the worker's access to its request. Release stale
        // snapshot ownership here even if the detached thread is still returning.
        auto request = std::move(finished->request);
        if (finished->generation == generation_) {
            ready_.emplace(ThresholdOutcome{std::move(request), std::move(finished->result)});
        }
        if (auto next = std::exchange(pending_, {})) {
            launch(std::move(*next));
        }
    }
    return std::exchange(ready_, {});
}

} // namespace adw::application
