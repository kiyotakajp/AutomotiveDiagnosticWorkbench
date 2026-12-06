#include <adw/application/export_session.hpp>

#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace adw::application {

struct ExportSession::Worker {
    Worker(std::filesystem::path destination, ExportSelection selection)
        : total(selection.size()),
          thread([this, destination = std::move(destination), selection = std::move(selection)]
                 (std::stop_token stop) mutable { run(destination, std::move(selection), stop); })
    {
    }

    void run(const std::filesystem::path& destination, ExportSelection selection, std::stop_token stop)
    {
        io::ExportReport report{io::ExportStatus::invalid_source};
        try {
            const core::FrameSequence frames{total, [&](core::FrameIndex row) -> const core::CanFrame& {
                const auto source = selection.applied ? (*selection.applied)[row] : row;
                if (source >= selection.log->size()
                    || (selection.applied && row != 0 && source <= (*selection.applied)[row - 1])) {
                    throw std::invalid_argument("Export indices must be increasing and within the selected log");
                }
                return selection.log->at(source).frame;
            }};
            report = io::export_candump(destination, frames, {stop, [this](io::ExportProgress written) {
                std::lock_guard lock(mutex);
                progress = written;
            }});
        } catch (const std::bad_alloc&) {
            report.status = io::ExportStatus::resource_error;
        } catch (...) {
            report.status = io::ExportStatus::invalid_source;
        }
        selection = {}; // Release a possibly replaced log before the GUI observes completion and joins.
        std::lock_guard lock(mutex);
        outcome = report;
    }

    const std::size_t total;
    std::mutex mutex;
    io::ExportProgress progress;
    std::optional<io::ExportReport> outcome;
    std::jthread thread; // Joins before synchronization state is released.
};

ExportSession::ExportSession() = default;
ExportSession::~ExportSession() = default;

bool ExportSession::start(std::filesystem::path destination, ExportSelection selection)
{
    if (worker_ || !selection.log || destination.empty()) {
        return false;
    }
    worker_ = std::make_unique<Worker>(std::move(destination), std::move(selection));
    return true;
}

void ExportSession::cancel()
{
    if (worker_) {
        worker_->thread.request_stop();
    }
}

ExportUpdate ExportSession::poll()
{
    if (!worker_) {
        return {};
    }
    ExportUpdate update;
    {
        std::lock_guard lock(worker_->mutex);
        update = {worker_->total, worker_->progress, worker_->outcome};
    }
    if (update.outcome) {
        worker_.reset();
    }
    return update;
}

} // namespace adw::application
