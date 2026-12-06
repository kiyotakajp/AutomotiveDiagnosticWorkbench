#pragma once

#include <adw/core/traffic_analysis.hpp>

#include <filesystem>
#include <system_error>

namespace adw::io {

enum class ExportStatus {
    completed, cancelled, invalid_destination, destination_exists, invalid_source, frame_limit,
    invalid_frame, create_error, write_error, flush_error, close_error, publish_error, resource_error,
};

enum class ExportFrameIssue { timestamp, interface_name, id_format, identifier, payload_length };

struct ExportFrameError {
    std::size_t position; // 1-based position in the selected sequence.
    ExportFrameIssue issue;
};

struct ExportProgress {
    std::size_t frames{};
    std::uint64_t bytes{};
};

struct ExportReport {
    ExportStatus status;
    ExportProgress progress; // Written to staging. Only completed means this call published a file.
    std::optional<ExportFrameError> invalid;
    std::error_code error;
    std::error_code cleanup_error;
};

struct ExportControl {
    std::stop_token stop;
    std::function<void(ExportProgress)> progress;
};

// Exports in sequence order. The caller keeps the frames accessible during this synchronous operation.
// The destination must be new. Cancellation takes effect until publication begins.
[[nodiscard]] ExportReport export_candump(const std::filesystem::path& destination,
    const core::FrameSequence& frames, const ExportControl& control = {});

} // namespace adw::io
