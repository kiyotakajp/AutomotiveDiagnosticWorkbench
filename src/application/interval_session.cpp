#include <adw/application/interval_session.hpp>

#include <atomic>
#include <thread>
#include <utility>

namespace adw::application {

struct IntervalSession::Job {
    std::uint64_t generation{};
    std::stop_source stop;
    std::atomic<bool> done{};
    core::IntervalResult result{core::IntervalError::failed};
};

IntervalSession::IntervalSession(Scanner scanner) : scanner_(std::move(scanner)) {}

IntervalSession::~IntervalSession()
{
    invalidate();
}

void IntervalSession::invalidate()
{
    ++generation_;
    ready_.reset();
    pending_.reset();
    if (worker_) worker_->stop.request_stop();
}

void IntervalSession::submit(std::shared_ptr<const CanLog> log, core::FrameIndex start, core::FrameIndex end)
{
    invalidate();
    Request request{std::move(log), start, end};
    if (worker_) pending_ = std::move(request);
    else launch(std::move(request));
}

void IntervalSession::launch(Request request)
{
    if (!request.log) {
        ready_ = core::IntervalError::invalid_index;
        return;
    }
    try {
        auto job = std::make_shared<Job>();
        job->generation = generation_;
        std::thread([job, request = std::move(request), scan = scanner_]() mutable {
            try {
                const core::FrameSequence frames{request.log->size(),
                    [&](core::FrameIndex i) -> const core::CanFrame& { return request.log->at(i).frame; }};
                job->result = scan(frames, request.start, request.end, job->stop.get_token());
            } catch (...) {
                job->result = core::IntervalError::failed;
            }
            request.log.reset();
            job->done.store(true, std::memory_order_release);
        }).detach();
        worker_ = std::move(job);
    } catch (...) {
        ready_ = core::IntervalError::failed;
    }
}

std::optional<core::IntervalResult> IntervalSession::poll()
{
    if (worker_ && worker_->done.load(std::memory_order_acquire)) {
        if (worker_->generation == generation_) ready_ = worker_->result;
        worker_.reset();
        if (auto next = std::exchange(pending_, {})) launch(std::move(*next));
    }
    return std::exchange(ready_, {});
}

} // namespace adw::application
