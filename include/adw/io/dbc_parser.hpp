#pragma once

#include <adw/core/dbc_decoder.hpp>

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string_view>

namespace adw::io {

inline constexpr std::size_t dbc_max_file_bytes = 8 * 1024 * 1024;
inline constexpr std::size_t dbc_max_line_bytes = 64 * 1024;
inline constexpr std::size_t dbc_max_messages = 4096;
inline constexpr std::size_t dbc_max_signals = 32768;
inline constexpr std::size_t dbc_max_signals_per_message = 512;
inline constexpr std::size_t dbc_max_value_labels = 65536;
inline constexpr std::size_t dbc_max_notices = 64;

enum class DbcLoadError {
    open_error, read_error, file_too_large, line_too_long, definition_limit, invalid_encoding,
    syntax_error, unsupported_directive, unsupported_attribute, invalid_profile, resource_error, cancelled
};

// Loading reports the first fatal diagnostic. Line zero identifies a file-level error.
struct DbcLoadIssue {
    DbcLoadError code{};
    std::size_t line{};
    std::optional<core::DbcDefinitionError> definition_error;
};

enum class DbcNoticeCode { unresolved_value_labels, value_labels_terminated_by_eof };

struct DbcNotice {
    DbcNoticeCode code{};
    std::size_t line{};
};

struct LoadedDbc {
    core::DbcProfile profile;
    std::vector<DbcNotice> notices;
};

using DbcLoadResult = std::variant<LoadedDbc, DbcLoadIssue>;

struct DbcLoadControl {
    std::stop_token stop;
    // Invoked synchronously for each accepted block of original file bytes.
    // The view is valid only during this call.
    std::function<void(std::string_view)> bytes_read;
};

[[nodiscard]] DbcLoadResult load_dbc(const std::filesystem::path& path);
[[nodiscard]] DbcLoadResult load_dbc(const std::filesystem::path& path, const DbcLoadControl& control);

} // namespace adw::io
