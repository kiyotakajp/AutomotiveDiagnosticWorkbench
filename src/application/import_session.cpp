#include <adw/application/import_session.hpp>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace adw::application {

const io::ParsedCandumpFrame& CanLog::at(std::size_t row) const
{
    return batches_.at(row / io::import_batch_frames).at(row % io::import_batch_frames);
}

void CanLog::appendBatch(io::FrameBatch batch)
{
    batches_.push_back(std::move(batch));
    size_ += batches_.back().size();
}

struct ImportSession::Worker {
    Worker(const std::filesystem::path& path, const io::ImportLimits& limits)
        : thread([this, path, limits](std::stop_token stop) { run(path, limits, stop); })
    {
    }

    void run(const std::filesystem::path& path, const io::ImportLimits& limits, std::stop_token stop)
    {
        io::ImportReport report;
        try {
            const io::ImportCallbacks callbacks{
                [this, stop](io::FrameBatch batch) {
                    std::unique_lock lock(mutex);
                    waiting_for_consumer = count == batches.size();
                    const bool room = space.wait(lock, stop, [this] { return count < batches.size(); });
                    waiting_for_consumer = false;
                    if (!room || stop.stop_requested()) {
                        return false;
                    }
                    batches[count++] = std::move(batch);
                    return true;
                },
                [this](const io::ImportProgress& value) {
                    std::lock_guard lock(mutex);
                    progress = value;
                },
            };
            report = io::import_candump(path, callbacks, stop, limits);
        } catch (const std::bad_alloc&) {
            report.status = io::ImportStatus::resource_error;
            report.progress = progress;
        } catch (...) {
            report.status = io::ImportStatus::read_error;
            report.progress = progress;
        }

        std::lock_guard lock(mutex);
        progress = report.progress;
        outcome.emplace(std::move(report));
    }

    std::mutex mutex;
    std::condition_variable_any space;
    std::array<io::FrameBatch, 4> batches;
    std::size_t count{};
    bool waiting_for_consumer{};
    io::ImportProgress progress;
    std::optional<io::ImportReport> outcome;
    std::jthread thread; // Joins before the queue and its synchronization primitives are destroyed.
};

ImportSession::ImportSession() = default;
ImportSession::~ImportSession() = default;

bool ImportSession::start(std::filesystem::path path, io::ImportLimits limits)
{
    if (worker_) {
        return false;
    }
    const auto frames = std::min(limits.frames, io::import_max_frames);
    staged_.batches_.reserve((frames + io::import_batch_frames - 1) / io::import_batch_frames);
    path_ = std::move(path);
    cancel_requested_ = false;
    worker_ = std::make_unique<Worker>(path_, limits);
    return true;
}

void ImportSession::cancel()
{
    if (worker_) {
        cancel_requested_ = true;
        worker_->thread.request_stop();
    }
}

ImportActivity ImportSession::activity() const
{
    if (!worker_) {
        return ImportActivity::idle;
    }
    std::lock_guard lock(worker_->mutex);
    if (worker_->outcome) {
        return ImportActivity::finished;
    }
    return worker_->waiting_for_consumer ? ImportActivity::waiting_for_consumer : ImportActivity::running;
}

ImportUpdate ImportSession::poll()
{
    if (!worker_) {
        return {};
    }
    auto& worker = *worker_;
    decltype(worker.batches) batches;
    io::ImportProgress progress;
    std::optional<io::ImportReport> outcome;
    std::size_t count{};
    {
        std::lock_guard lock(worker.mutex);
        count = std::exchange(worker.count, 0);
        for (std::size_t i = 0; i < count; ++i) {
            batches[i] = std::move(worker.batches[i]);
        }
        progress = worker.progress;
        outcome = std::move(worker.outcome);
    }
    worker.space.notify_one();

    if (!cancel_requested_ && (!outcome || outcome->status == io::ImportStatus::completed)) {
        for (std::size_t i = 0; i < count; ++i) {
            staged_.appendBatch(std::move(batches[i]));
        }
    }
    if (!outcome) {
        return {.progress = progress};
    }

    worker_.reset();
    if (cancel_requested_) {
        outcome->status = io::ImportStatus::cancelled;
    }
    ImportOutcome finished{std::move(path_), std::move(*outcome), std::nullopt};
    if (finished.report.status == io::ImportStatus::completed) {
        finished.log.emplace(std::move(staged_));
    }
    staged_ = {};
    return {.progress = progress, .outcome = std::move(finished)};
}

} // namespace adw::application
