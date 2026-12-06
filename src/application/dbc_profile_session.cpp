#include <adw/application/dbc_profile_session.hpp>

#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace adw::application {

struct DbcProfileSession::Worker {
    Worker(Request request, Loader loader)
        : thread([this, request = std::move(request), loader = std::move(loader)](std::stop_token stop) mutable {
            auto result = run(request, loader, stop);
            std::lock_guard lock(mutex);
            outcome.emplace(std::move(result));
        })
    {
    }

    static DbcProfileOutcome run(Request& request, const Loader& loader, std::stop_token stop)
    {
        try {
            auto loaded = loader(request.source, stop);
            if (auto* issue = std::get_if<io::DbcLoadIssue>(&loaded)) {
                return {request.id, *issue};
            }
            return {request.id, std::make_shared<const DbcProfileSnapshot>(
                DbcProfileSnapshot{std::move(request.source), std::get<HashedDbc>(std::move(loaded))})};
        } catch (const std::bad_alloc&) {
            return {request.id, io::DbcLoadIssue{io::DbcLoadError::resource_error, 0}};
        } catch (...) {
            return {request.id, DbcSessionError::worker_failed};
        }
    }

    std::mutex mutex;
    std::optional<DbcProfileOutcome> outcome;
    std::jthread thread; // Joins before the shared result and mutex are destroyed.
};

DbcProfileSession::DbcProfileSession(Loader loader) : loader_(std::move(loader))
{
    if (!loader_) {
        throw std::invalid_argument("DBC profile session requires a loader");
    }
}

DbcProfileSession::~DbcProfileSession() = default;

DbcProfileId DbcProfileSession::submit(std::filesystem::path source)
{
    launch_failure_.reset();
    Request request{++current_, std::move(source)};
    if (worker_) {
        worker_->thread.request_stop();
        pending_ = std::move(request);
    } else {
        launch(std::move(request));
    }
    return current_;
}

void DbcProfileSession::cancel()
{
    ++current_;
    pending_.reset();
    launch_failure_.reset();
    if (worker_) {
        worker_->thread.request_stop();
    }
}

void DbcProfileSession::launch(Request request)
{
    const auto id = request.id;
    try {
        worker_ = std::make_unique<Worker>(std::move(request), loader_);
    } catch (const std::bad_alloc&) {
        launch_failure_ = DbcProfileOutcome{id, io::DbcLoadIssue{io::DbcLoadError::resource_error, 0}};
    } catch (...) {
        launch_failure_ = DbcProfileOutcome{id, DbcSessionError::start_failed};
    }
}

std::optional<DbcProfileOutcome> DbcProfileSession::poll()
{
    if (!worker_) {
        return std::exchange(launch_failure_, {});
    }
    std::optional<DbcProfileOutcome> finished;
    {
        std::lock_guard lock(worker_->mutex);
        finished = std::move(worker_->outcome);
    }
    if (!finished) {
        return {};
    }
    worker_.reset();
    if (auto pending = std::exchange(pending_, {})) {
        launch(std::move(*pending));
    }
    return finished->id == current_ ? std::move(finished) : std::nullopt;
}

} // namespace adw::application
