#include <adw/application/analysis_session.hpp>

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace adw::application {
namespace {

bool is_unfiltered(const core::TrafficFilter& filter)
{
    return filter.interface_name.empty() && !filter.format && !filter.id && !filter.from
        && !filter.through && filter.payload.empty();
}

} // namespace

struct AnalysisSession::Worker {
    Worker(Request request, std::shared_ptr<const core::TrafficStatistics> cached)
        : id(request.id), log(std::move(request.log)),
          thread([this, filter = std::move(request.filter), cached = std::move(cached)]
                 (std::stop_token stop) mutable { run(filter, std::move(cached), stop); })
    {
    }

    void run(const core::TrafficFilter& filter,
             std::shared_ptr<const core::TrafficStatistics> statistics, std::stop_token stop)
    {
        AnalysisOutcome result{id, AnalysisStatus::cancelled, {}};
        try {
            const core::FrameSequence frames{log->size(),
                [this](core::FrameIndex row) -> const core::CanFrame& { return log->at(row).frame; }};
            const core::ScanControl control{stop,
                [this](std::size_t visited) { scanned.store(visited, std::memory_order_relaxed); }};
            auto indices = core::find_frames(frames, filter, control);
            if (indices && !statistics) {
                scanned.store(0, std::memory_order_relaxed);
                phase.store(AnalysisPhase::statistics, std::memory_order_release);
                if (auto full = core::summarize_traffic(frames, control)) {
                    statistics = std::make_shared<const core::TrafficStatistics>(std::move(*full));
                }
            }
            if (indices && statistics && !stop.stop_requested()) {
                result.status = AnalysisStatus::completed;
                result.result.emplace(AnalysisResult{std::move(*indices), std::move(statistics), is_unfiltered(filter)});
            }
        } catch (const std::bad_alloc&) {
            result.status = AnalysisStatus::resource_error;
        } catch (...) {
            result.status = AnalysisStatus::failed;
        }
        std::lock_guard lock(mutex);
        outcome.emplace(std::move(result));
    }

    AnalysisId id;
    std::shared_ptr<const CanLog> log;
    std::atomic<AnalysisPhase> phase{AnalysisPhase::search};
    std::atomic<std::size_t> scanned{};
    std::mutex mutex;
    std::optional<AnalysisOutcome> outcome;
    std::jthread thread; // Joins before shared state and the input log are destroyed.
};

AnalysisSession::AnalysisSession() = default;
AnalysisSession::~AnalysisSession() = default;

AnalysisId AnalysisSession::submit(std::shared_ptr<const CanLog> log, core::TrafficFilter filter)
{
    if (!log) {
        throw std::invalid_argument("Analysis requires an imported log");
    }
    launch_failure_.reset();
    Request request{++current_, std::move(log), std::move(filter)};
    if (worker_) {
        worker_->thread.request_stop();
        pending_ = std::move(request);
    } else {
        launch(std::move(request));
    }
    return current_;
}

void AnalysisSession::cancel()
{
    ++current_;
    pending_.reset();
    launch_failure_.reset();
    if (worker_) {
        worker_->thread.request_stop();
    }
}

void AnalysisSession::launch(Request request)
{
    if (statistics_log_.lock() != request.log) {
        statistics_log_ = request.log;
        statistics_.reset();
    }
    const auto id = request.id;
    try {
        worker_ = std::make_unique<Worker>(std::move(request), statistics_);
    } catch (const std::bad_alloc&) {
        launch_failure_ = AnalysisOutcome{id, AnalysisStatus::resource_error, {}};
    } catch (...) {
        launch_failure_ = AnalysisOutcome{id, AnalysisStatus::failed, {}};
    }
}

AnalysisUpdate AnalysisSession::poll()
{
    if (!worker_) {
        return {.outcome = std::exchange(launch_failure_, {})};
    }
    AnalysisUpdate update;
    update.id = worker_->id;
    update.phase = worker_->phase.load(std::memory_order_acquire);
    update.scanned = worker_->scanned.load(std::memory_order_relaxed);
    update.total = worker_->log->size();
    std::optional<AnalysisOutcome> finished;
    {
        std::lock_guard lock(worker_->mutex);
        finished = std::move(worker_->outcome);
    }
    if (!finished) {
        return update;
    }
    worker_.reset();
    if (finished->id == current_) {
        if (finished->result) {
            statistics_ = finished->result->statistics;
        }
        update.outcome = std::move(finished);
    } else {
        finished.reset();
    }
    if (auto pending = std::exchange(pending_, {})) {
        launch(std::move(*pending));
    }
    return update;
}

} // namespace adw::application
