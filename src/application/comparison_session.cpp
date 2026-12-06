#include <adw/application/comparison_session.hpp>

#include <atomic>
#include <stdexcept>
#include <thread>
#include <utility>

namespace adw::application {
namespace {

core::FrameSequence frames(const CanLog& log)
{
    return {log.size(), [&log](core::FrameIndex i) -> const core::CanFrame& { return log.at(i).frame; }};
}

} // namespace

struct ComparisonSession::Job {
    std::uint64_t generation{};
    std::stop_source stop;
    std::atomic<ComparisonPhase> phase{ComparisonPhase::importing};
    std::atomic<std::size_t> scanned{};
    std::atomic<bool> done{};
    ComparisonOutcome outcome;
};

ComparisonSession::ComparisonSession(Comparator comparator) : comparator_(std::move(comparator)) {}

ComparisonSession::~ComparisonSession()
{
    cancel();
}

void ComparisonSession::cancel()
{
    ++generation_;
    pending_.reset();
    ready_.reset();
    if (worker_) worker_->stop.request_stop();
}

void ComparisonSession::submit(ComparisonSource a, std::filesystem::path path_b, io::ImportLimits limits)
{
    if (!a.log) throw std::invalid_argument("Comparison requires an imported recording A");
    cancel();
    Request request{std::move(a), std::move(path_b), limits};
    if (worker_) {
        pending_.emplace(std::move(request));
    } else {
        launch(std::move(request));
    }
}

void ComparisonSession::launch(Request request)
{
    try {
        auto job = std::make_shared<Job>();
        job->generation = generation_;
        std::thread([job, request = std::move(request), compare = comparator_]() mutable {
            const auto stop = job->stop.get_token();
            auto& outcome = job->outcome;
            try {
                auto b = std::make_shared<CanLog>();
                outcome.import = io::import_candump(request.path_b, {
                    [&](io::FrameBatch batch) {
                        b->appendBatch(std::move(batch));
                        return !stop.stop_requested();
                    }, {}}, stop, request.limits);
                if (outcome.import.status == io::ImportStatus::completed) {
                    job->phase.store(ComparisonPhase::comparing, std::memory_order_release);
                    auto traffic = compare(frames(*request.a.log), frames(*b), {stop, [&](std::size_t scanned) {
                        job->scanned.store(scanned, std::memory_order_relaxed);
                    }});
                    if (traffic && !stop.stop_requested()) {
                        outcome.snapshot = std::make_shared<const ComparisonSnapshot>(ComparisonSnapshot{
                            std::move(request.a), {std::move(request.path_b), std::move(b)}, std::move(*traffic)});
                        outcome.status = ComparisonStatus::completed;
                    } else {
                        outcome.status = ComparisonStatus::cancelled;
                    }
                } else {
                    outcome.status = outcome.import.status == io::ImportStatus::cancelled
                        ? ComparisonStatus::cancelled : ComparisonStatus::import_error;
                }
            } catch (...) {
                outcome.status = ComparisonStatus::failed;
            }
            request.a.log.reset();
            job->done.store(true, std::memory_order_release);
        }).detach();
        worker_ = std::move(job);
    } catch (...) {
        ready_.emplace();
    }
}

ComparisonUpdate ComparisonSession::poll()
{
    ComparisonUpdate update;
    if (worker_ && worker_->done.load(std::memory_order_acquire)) {
        // Take all snapshots from the finished worker, even if its detached
        // thread is still returning when the owner discards a stale result.
        auto outcome = std::move(worker_->outcome);
        if (worker_->generation == generation_) ready_.emplace(std::move(outcome));
        worker_.reset();
        if (auto next = std::exchange(pending_, {})) launch(std::move(*next));
    }
    if (worker_ && worker_->generation == generation_) {
        update.phase = worker_->phase.load(std::memory_order_acquire);
        update.scanned = worker_->scanned.load(std::memory_order_relaxed);
    }
    update.outcome = std::exchange(ready_, {});
    return update;
}

} // namespace adw::application
