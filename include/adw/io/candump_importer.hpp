#pragma once

#include <adw/io/candump_parser.hpp>

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <optional>
#include <stop_token>
#include <vector>

namespace adw::io {

inline constexpr std::size_t import_batch_frames = 4096;
inline constexpr std::size_t import_max_frames = 1'000'000;
inline constexpr std::size_t import_max_diagnostics = 128;
inline constexpr std::uint64_t import_max_bytes = 512ULL * 1024 * 1024;

using FrameBatch = std::vector<ParsedCandumpFrame>;

struct ImportLimits {
    std::size_t frames{import_max_frames};
    std::size_t diagnostics{import_max_diagnostics};
    std::uint64_t bytes{import_max_bytes};
};

enum class ImportStatus {
    completed, cancelled, not_found, access_denied, not_regular_file, open_error,
    read_error, size_changed, file_limit, frame_limit, resource_error,
};

struct ImportProgress {
    std::uint64_t bytes_read{};
    std::optional<std::uint64_t> total_bytes;
    std::uint64_t lines{};
    std::uint64_t accepted{};
    std::uint64_t malformed{};
    std::uint64_t unsupported{};
    std::uint64_t drop_count_notices{};
};

struct ImportReport {
    ImportStatus status{ImportStatus::completed};
    ImportProgress progress;
    // First non-frame entries, in physical line order, under one shared limit.
    std::vector<std::variant<CandumpDiagnostic, CandumpDropCount>> diagnostics;
};

struct ImportCallbacks {
    // Batches are provisional until the report is completed. Return false to cancel.
    std::function<bool(FrameBatch)> on_frames;
    std::function<void(const ImportProgress&)> on_progress;
};

[[nodiscard]] ImportReport import_candump(std::istream& input, const ImportCallbacks& callbacks,
                                         std::stop_token stop = {}, const ImportLimits& limits = {});
[[nodiscard]] ImportReport import_candump(const std::filesystem::path& path,
                                         const ImportCallbacks& callbacks,
                                         std::stop_token stop = {}, const ImportLimits& limits = {});

} // namespace adw::io
