#include <adw/io/candump_parser.hpp>

#include "candump_fields.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

namespace adw::io {
namespace {

using Issue = CandumpIssue;
constexpr std::string_view horizontal_space = " \t";
constexpr std::string_view hex_digits = "0123456789ABCDEFabcdef";
constexpr std::uint32_t standard_id_max = 0x7FF;
constexpr std::uint32_t extended_id_max = 0x1FFFFFFF;
constexpr std::uint32_t error_flag = 0x20000000;

std::string_view next_token(std::string_view& input)
{
    const auto start = input.find_first_not_of(horizontal_space);
    if (start == std::string_view::npos) {
        input = {};
        return {};
    }
    input.remove_prefix(start);
    const auto end = input.find_first_of(horizontal_space);
    const auto token = input.substr(0, end);
    input.remove_prefix(token.size());
    return token;
}

template <typename Integer>
bool read_hex(std::string_view text, Integer& value)
{
    if (text.empty()) {
        return false;
    }
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value, 16);
    return result.ec == std::errc{} && result.ptr == end;
}

bool take_prefix(std::string_view& line, std::string_view prefix)
{
    if (!line.starts_with(prefix)) return false;
    line.remove_prefix(prefix.size());
    return true;
}

bool take_counter(std::string_view& line, std::int64_t& value)
{
    if (line.empty()) return false;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), value);
    if (error != std::errc{} || value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::uint32_t>::max()) return false;
    const auto digits = line.substr(0, static_cast<std::size_t>(end - line.data()));
    if ((digits.size() > 1 && digits.front() == '0') || digits.starts_with("-0")) return false;
    line.remove_prefix(digits.size());
    return true;
}

CandumpLineResult read_drop_count(std::string_view line, std::uint64_t line_number)
{
    const CandumpDiagnostic invalid{line_number, Issue::invalid_drop_count};
    line = line.substr(0, line.find_last_not_of(horizontal_space) + 1);
    std::int64_t increment{}, total{};
    if (!take_prefix(line, " dropped ") || !take_counter(line, increment) || increment == 0) return invalid;
    if (!take_prefix(line, increment == 1 ? " CAN frame on '" : " CAN frames on '")) return invalid;
    constexpr std::string_view ending = "' socket (total drops ";
    const auto delimiter = line.find(ending);
    if (delimiter == line.npos) return invalid;
    const auto socket = line.substr(0, delimiter);
    if (!detail::valid_interface(socket)) return invalid;
    line.remove_prefix(delimiter + ending.size());
    if (!take_counter(line, total) || line != ")") return invalid;
    return CandumpDropCount{line_number, std::string{socket}, increment, total};
}

std::optional<Issue> read_timestamp(std::string_view token, core::CanTimestamp& timestamp)
{
    if (token.size() < 3 || token.front() != '(' || token.back() != ')') {
        return Issue::invalid_timestamp;
    }
    token.remove_prefix(1);
    token.remove_suffix(1);
    const auto dot = token.find('.');
    if (dot == std::string_view::npos || dot == 0) {
        return Issue::invalid_timestamp;
    }
    const auto whole = token.substr(0, dot);
    const auto fraction = token.substr(dot + 1);
    if (fraction.size() != 6 && fraction.size() != 9) {
        return Issue::invalid_timestamp;
    }
    std::uint64_t seconds{};
    std::uint64_t nanos{};
    const auto* whole_end = whole.data() + whole.size();
    const auto* fraction_end = fraction.data() + fraction.size();
    const auto seconds_result = std::from_chars(whole.data(), whole_end, seconds);
    const auto nanos_result = std::from_chars(fraction.data(), fraction_end, nanos);
    if (seconds_result.ptr != whole_end || nanos_result.ptr != fraction_end
        || nanos_result.ec != std::errc{}) {
        return Issue::invalid_timestamp;
    }
    if (fraction.size() == 6) {
        nanos *= 1'000;
    }
    constexpr std::uint64_t nanos_per_second = 1'000'000'000;
    constexpr auto max_ns = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (seconds_result.ec == std::errc::result_out_of_range
        || seconds > (max_ns - nanos) / nanos_per_second) {
        return Issue::timestamp_out_of_range;
    }
    timestamp = core::CanTimestamp{static_cast<std::int64_t>(seconds * nanos_per_second + nanos)};
    return std::nullopt;
}

std::optional<Issue> check_hex_bytes(std::string_view text, std::size_t max_bytes)
{
    if (text.size() % 2 != 0) {
        return Issue::odd_payload_digits;
    }
    if (text.size() / 2 > max_bytes) {
        return Issue::payload_too_long;
    }
    if (text.find_first_not_of(hex_digits) != std::string_view::npos) {
        return Issue::invalid_payload_hex;
    }
    return std::nullopt;
}

bool valid_raw_dlc(std::string_view value)
{
    return value.size() == 1 && std::string_view{"9ABCDEFabcdef"}.find(value.front()) != std::string_view::npos;
}

Issue inspect_remote(std::string_view text)
{
    // text begins with the R marker.
    if (text.size() == 1 || (text.size() == 2 && text[1] >= '0' && text[1] <= '8')) {
        return Issue::remote_frame;
    }
    if (text.size() == 4 && text.substr(1, 2) == "8_" && valid_raw_dlc(text.substr(3))) {
        return Issue::remote_frame;
    }
    return Issue::invalid_frame;
}

Issue inspect_can_xl(std::uint32_t vcid_and_priority, std::string_view text)
{
    if ((vcid_and_priority & 0xFFFU) > standard_id_max) {
        return Issue::invalid_identifier;
    }
    // Two hex digits for flags, two for SDT and eight for the acceptance field.
    if (text.size() <= 15 || text[2] != ':' || text[5] != ':' || text[14] != '#') {
        return Issue::invalid_frame;
    }
    std::uint32_t flags{}, sdt{}, acceptance_field{};
    if (!read_hex(text.substr(0, 2), flags) || !(flags & 0x80U)
        || !read_hex(text.substr(3, 2), sdt) || !read_hex(text.substr(6, 8), acceptance_field)) {
        return Issue::invalid_frame;
    }
    return check_hex_bytes(text.substr(15), 2048).value_or(Issue::can_xl);
}

std::optional<Issue> read_frame(std::string_view token, core::CanFrame& frame)
{
    const auto delimiter = token.find('#');
    if (delimiter == std::string_view::npos) {
        return Issue::invalid_frame;
    }
    std::uint32_t id{};
    if (!read_hex(token.substr(0, delimiter), id)) {
        return Issue::invalid_identifier;
    }
    const auto data = token.substr(delimiter + 1);
    if (delimiter == 5) {
        return inspect_can_xl(id, data);
    }
    if (delimiter == 8 && id >= error_flag && id <= (error_flag | extended_id_max)) {
        return check_hex_bytes(data, core::classical_can_max_payload).value_or(Issue::error_frame);
    }

    if (delimiter == 3 && id <= standard_id_max) {
        frame.id_format = core::CanIdFormat::standard;
    } else if (delimiter == 8 && id <= extended_id_max) {
        frame.id_format = core::CanIdFormat::extended;
    } else {
        return Issue::invalid_identifier;
    }

    if (data.starts_with('#')) {
        if (data.size() < 2 || hex_digits.find(data[1]) == std::string_view::npos) {
            return Issue::invalid_frame;
        }
        return check_hex_bytes(data.substr(2), 64).value_or(Issue::can_fd);
    }
    if (data.starts_with('R') || data.starts_with('r')) {
        return inspect_remote(data);
    }
    const auto raw_dlc = data.find('_');
    if (raw_dlc != std::string_view::npos) {
        if (raw_dlc != core::classical_can_max_payload * 2 || !valid_raw_dlc(data.substr(raw_dlc + 1))) {
            return Issue::invalid_frame;
        }
        return check_hex_bytes(data.substr(0, raw_dlc), core::classical_can_max_payload)
            .value_or(Issue::raw_dlc);
    }
    if (const auto issue = check_hex_bytes(data, core::classical_can_max_payload)) {
        return issue;
    }
    frame.id = id;
    frame.payload_size = data.size() / 2;
    for (std::size_t i = 0; i < frame.payload_size; ++i) {
        const auto* byte = data.data() + (i * 2);
        std::from_chars(byte, byte + 2, frame.payload[i], 16);
    }
    return std::nullopt;
}

} // namespace

CandumpIssueKind CandumpDiagnostic::kind() const noexcept
{
    switch (issue) {
    case Issue::can_fd:
    case Issue::remote_frame:
    case Issue::error_frame:
    case Issue::can_xl:
    case Issue::raw_dlc:
    case Issue::direction_suffix:
        return CandumpIssueKind::unsupported;
    default:
        return CandumpIssueKind::malformed;
    }
}

std::string_view CandumpDiagnostic::message() const noexcept
{
    switch (issue) {
    case Issue::empty_line: return "Empty candump line";
    case Issue::line_too_long: return "Candump line exceeds the 8192-byte limit";
    case Issue::invalid_timestamp: return "Expected a timestamp in (seconds.fraction) with 6 or 9 fractional digits";
    case Issue::timestamp_out_of_range: return "Timestamp exceeds the signed 64-bit nanosecond range";
    case Issue::invalid_interface: return "Invalid or missing CAN interface name";
    case Issue::invalid_frame: return "Invalid or missing compact candump frame";
    case Issue::invalid_identifier: return "CAN identifier width, hex digits or value are invalid";
    case Issue::invalid_payload_hex: return "Payload contains a non-hexadecimal character";
    case Issue::odd_payload_digits: return "Payload must contain two hexadecimal digits per byte";
    case Issue::payload_too_long: return "Payload exceeds the limit for its frame format";
    case Issue::unexpected_fields: return "Unexpected fields after the candump frame";
    case Issue::can_fd: return "CAN FD frames are unsupported";
    case Issue::remote_frame: return "CAN remote transmission request (RTR) frames are unsupported";
    case Issue::error_frame: return "SocketCAN error frames are unsupported";
    case Issue::can_xl: return "CAN XL frames are unsupported";
    case Issue::raw_dlc: return "Classical CAN raw DLC extensions are unsupported";
    case Issue::direction_suffix: return "Candump direction suffixes are unsupported";
    case Issue::invalid_drop_count: return "Invalid candump DROPCOUNT notice";
    }
    return "Unknown candump issue";
}

CandumpLineResult parse_candump_line(std::string_view line, std::uint64_t line_number)
{
    if (line.size() > candump_max_line_bytes) {
        return CandumpDiagnostic{line_number, Issue::line_too_long};
    }
    constexpr std::string_view bom = "\xEF\xBB\xBF";
    if (line_number == 1 && line.starts_with(bom)) {
        line.remove_prefix(bom.size());
    }
    if (line.ends_with('\n')) {
        line.remove_suffix(1);
    }
    if (line.ends_with('\r')) {
        line.remove_suffix(1);
    }

    const auto timestamp = next_token(line);
    if (timestamp.empty()) {
        return CandumpDiagnostic{line_number, Issue::empty_line};
    }
    if (timestamp == "DROPCOUNT:") return read_drop_count(line, line_number);
    core::CanFrame frame;
    if (const auto issue = read_timestamp(timestamp, frame.timestamp)) {
        return CandumpDiagnostic{line_number, *issue};
    }
    const auto interface_name = next_token(line);
    if (!detail::valid_interface(interface_name)) {
        return CandumpDiagnostic{line_number, Issue::invalid_interface};
    }
    const auto frame_token = next_token(line);
    const auto direction = next_token(line);
    if ((!direction.empty() && direction != "R" && direction != "T") || !next_token(line).empty()) {
        return CandumpDiagnostic{line_number, Issue::unexpected_fields};
    }
    if (const auto issue = read_frame(frame_token, frame)) {
        return CandumpDiagnostic{line_number, *issue};
    }
    if (!direction.empty()) {
        return CandumpDiagnostic{line_number, Issue::direction_suffix};
    }
    frame.interface_name = interface_name;
    return ParsedCandumpFrame{line_number, std::move(frame)};
}

} // namespace adw::io
