#pragma once

#include <adw/io/candump_importer.hpp>

#include <memory>

namespace adw::application {

class CanLog {
public:
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] const io::ParsedCandumpFrame& at(std::size_t row) const;

private:
    friend class ImportSession;
    friend class ComparisonSession;
    void appendBatch(io::FrameBatch batch);
    std::vector<io::FrameBatch> batches_;
    std::size_t size_{};
};

struct ImportOutcome {
    std::filesystem::path path;
    io::ImportReport report;
    std::optional<CanLog> log; // Present only for a completed operation, including an empty log.
};

struct ImportUpdate {
    io::ImportProgress progress;
    std::optional<ImportOutcome> outcome;
};

enum class ImportActivity { idle, running, waiting_for_consumer, finished };

// Use start, cancel and poll from one owner thread. Only the worker reads the file.
class ImportSession {
public:
    ImportSession();
    ~ImportSession();
    ImportSession(const ImportSession&) = delete;
    ImportSession& operator=(const ImportSession&) = delete;

    [[nodiscard]] bool start(std::filesystem::path path, io::ImportLimits limits = {});
    void cancel();
    [[nodiscard]] bool active() const noexcept { return worker_ != nullptr; }
    // Observe producer state without consuming a batch or changing the operation.
    [[nodiscard]] ImportActivity activity() const;
    [[nodiscard]] ImportUpdate poll();

private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
    CanLog staged_;
    std::filesystem::path path_;
    bool cancel_requested_{};
};

} // namespace adw::application
