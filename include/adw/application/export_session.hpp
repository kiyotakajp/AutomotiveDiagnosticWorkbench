#pragma once

#include <adw/application/import_session.hpp>
#include <adw/io/candump_exporter.hpp>

namespace adw::application {

struct ExportSelection {
    std::shared_ptr<const CanLog> log;
    // Null selects the whole log. An empty vector selects zero frames.
    std::shared_ptr<const std::vector<core::FrameIndex>> applied;

    [[nodiscard]] std::size_t size() const noexcept
    {
        return applied ? applied->size() : (log ? log->size() : 0);
    }
};

struct ExportUpdate {
    std::size_t total{};
    io::ExportProgress progress;
    std::optional<io::ExportReport> outcome;
};

// Call start, cancel and poll from one owner thread. The worker owns its immutable selection.
class ExportSession {
public:
    ExportSession();
    ~ExportSession();
    ExportSession(const ExportSession&) = delete;
    ExportSession& operator=(const ExportSession&) = delete;

    [[nodiscard]] bool start(std::filesystem::path destination, ExportSelection selection);
    void cancel();
    [[nodiscard]] bool active() const noexcept { return worker_ != nullptr; }
    [[nodiscard]] ExportUpdate poll();

private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace adw::application
