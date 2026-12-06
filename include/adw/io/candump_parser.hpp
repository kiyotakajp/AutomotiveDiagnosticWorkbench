#pragma once

#include <adw/core/can_frame.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

namespace adw::io {

inline constexpr std::size_t candump_max_line_bytes = 8192;

enum class CandumpIssueKind { malformed, unsupported };

enum class CandumpIssue {
    empty_line,
    line_too_long,
    invalid_timestamp,
    timestamp_out_of_range,
    invalid_interface,
    invalid_frame,
    invalid_identifier,
    invalid_payload_hex,
    odd_payload_digits,
    payload_too_long,
    unexpected_fields,
    can_fd,
    remote_frame,
    error_frame,
    can_xl,
    raw_dlc,
    direction_suffix,
    invalid_drop_count,
};

struct CandumpDiagnostic {
    std::uint64_t line_number;
    CandumpIssue issue;

    [[nodiscard]] CandumpIssueKind kind() const noexcept;
    [[nodiscard]] std::string_view message() const noexcept;
};

struct ParsedCandumpFrame {
    std::uint64_t line_number;
    core::CanFrame frame;
};

struct CandumpDropCount {
    std::uint64_t line_number;
    std::string socket_name;
    // Some candump versions print the unsigned 32-bit counters with %d.
    std::int64_t printed_increment;
    std::int64_t printed_total;
    [[nodiscard]] std::uint32_t increment() const { return static_cast<std::uint32_t>(printed_increment); }
    [[nodiscard]] std::uint32_t total() const { return static_cast<std::uint32_t>(printed_total); }
};

using CandumpLineResult = std::variant<ParsedCandumpFrame, CandumpDiagnostic, CandumpDropCount>;

// line_number is the physical, one-based line number. Returned data owns its storage.
[[nodiscard]] CandumpLineResult parse_candump_line(std::string_view line,
                                                   std::uint64_t line_number);

} // namespace adw::io
