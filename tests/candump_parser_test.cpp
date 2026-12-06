#include <adw/io/candump_parser.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <variant>

namespace {

using adw::core::CanIdFormat;
using adw::io::CandumpDiagnostic;
using adw::io::CandumpIssue;
using adw::io::CandumpIssueKind;
using adw::io::CandumpLineResult;
using adw::io::ParsedCandumpFrame;
using adw::io::parse_candump_line;
using Issue = CandumpIssue;
using Kind = CandumpIssueKind;
using Format = CanIdFormat;

struct ExpectedFrame {
    std::int64_t nanos;
    std::string_view interface_name;
    std::uint32_t id;
    Format format;
    std::size_t size;
    std::array<std::uint8_t, adw::core::classical_can_max_payload> data{};
};

struct ExpectedIssue {
    Issue code;
    Kind kind{Kind::malformed};
};

class Checks {
public:
    void frame(const CandumpLineResult& result, const ExpectedFrame& expected, std::uint64_t line,
               std::string_view label)
    {
        const auto* parsed = std::get_if<ParsedCandumpFrame>(&result);
        if (!parsed) {
            fail(label, "Expected a CAN frame");
            return;
        }
        const auto& actual = parsed->frame;
        if (parsed->line_number != line || actual.timestamp.count() != expected.nanos
            || actual.interface_name != expected.interface_name || actual.id != expected.id
            || actual.id_format != expected.format || actual.payload_size != expected.size
            || actual.payload != expected.data) {
            fail(label, "Parsed fields differ from expected values");
        }
    }

    void issue(const CandumpLineResult& result, ExpectedIssue expected, std::uint64_t line,
               std::string_view label)
    {
        const auto* diagnostic = std::get_if<CandumpDiagnostic>(&result);
        if (!diagnostic) {
            fail(label, "Expected a diagnostic issue");
            return;
        }
        if (diagnostic->line_number != line || diagnostic->issue != expected.code
            || diagnostic->kind() != expected.kind || diagnostic->message().empty()) {
            fail(label, diagnostic->message());
        }
    }

    void fail(std::string_view label, std::string_view reason)
    {
        ++failures_;
        std::cerr << label << ": " << reason << '\n';
    }

    [[nodiscard]] int exit_code() const { return failures_ == 0 ? 0 : 1; }

private:
    int failures_{};
};

void check_lines(Checks& checks)
{
    struct ValidCase {
        std::string_view text;
        ExpectedFrame frame;
        std::uint64_t source_line{42};
    };
    const ValidCase valid[] = {
        {"(0.000000) can0 000#", {0, "can0", 0, Format::standard, 0}},
        {"(0.000000) can0 7FF#", {0, "can0", 0x7FF, Format::standard, 0}},
        {"(0.000000001) can0 00000000#", {1, "can0", 0, Format::extended, 0}},
        {"(0.000000) can0 1FFFFFFF#", {0, "can0", 0x1FFFFFFF, Format::extended, 0}},
        {"(0000000010.000001) can0 123#aB", {10'000'001'000, "can0", 0x123, Format::standard, 1, {0xAB}}},
        {"(0000000010.000001000) can0 00000123#AB", {10'000'001'000, "can0", 0x123, Format::extended, 1, {0xAB}}},
        {"(1700000000.123456789) can1 1fffffff#0011223344556677",
         {1'700'000'000'123'456'789, "can1", 0x1FFFFFFF, Format::extended, 8, {0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}}},
        {"\xEF\xBB\xBF \t(0.999999)\tBus-1  \t7ff#fF  \r\n", {999'999'000, "Bus-1", 0x7FF, Format::standard, 1, {0xFF}}, 1},
        {"(0.000000) abcdefghijklmno 001#\r", {0, "abcdefghijklmno", 1, Format::standard, 0}},
        {"(9223372036.854775) can0 123#", {9'223'372'036'854'775'000, "can0", 0x123, Format::standard, 0}},
        {"(9223372036.854775807) can0 123#", {std::numeric_limits<std::int64_t>::max(), "can0", 0x123, Format::standard, 0}},
    };
    for (const auto& item : valid) {
        checks.frame(parse_candump_line(item.text, item.source_line), item.frame, item.source_line, item.text);
    }

    struct IssueCase {
        std::string_view label;
        std::string_view text;
        ExpectedIssue expected;
    };
    const IssueCase issues[] = {
        {"empty", "", {Issue::empty_line}},
        {"blank CRLF", " \t\r\n", {Issue::empty_line}},
        {"late BOM", "\xEF\xBB\xBF(0.000000) can0 123#", {Issue::invalid_timestamp}},
        {"garbage", "CAN capture unavailable", {Issue::invalid_timestamp}},
        {"console dump", "can0  123   [1]  AB", {Issue::invalid_timestamp}},
        {"missing parenthesis", "(12.345678 can0 123#", {Issue::invalid_timestamp}},
        {"short fraction", "(12.34567) can0 123#", {Issue::invalid_timestamp}},
        {"seven-digit fraction", "(0.1234567) can0 123#", {Issue::invalid_timestamp}},
        {"ten-digit fraction", "(0.1234567890) can0 123#", {Issue::invalid_timestamp}},
        {"non-digit fraction", "(0.12x456) can0 123#", {Issue::invalid_timestamp}},
        {"negative", "(-1.123456) can0 123#", {Issue::invalid_timestamp}},
        {"explicit plus", "(+1.123456) can0 123#", {Issue::invalid_timestamp}},
        {"empty seconds", "(.123456) can0 123#", {Issue::invalid_timestamp}},
        {"scientific notation", "(1e1.123456) can0 123#", {Issue::invalid_timestamp}},
        {"first microsecond overflow", "(9223372036.854776) can0 123#", {Issue::timestamp_out_of_range}},
        {"one ns overflow", "(9223372036.854775808) can0 123#", {Issue::timestamp_out_of_range}},
        {"multiplication overflow", "(9223372037.000000) can0 123#", {Issue::timestamp_out_of_range}},
        {"seconds overflow", "(18446744073709551616.000000) can0 123#", {Issue::timestamp_out_of_range}},
        {"missing interface", "(0.000000)", {Issue::invalid_interface}},
        {"long interface", "(0.000000) abcdefghijklmnop 123#", {Issue::invalid_interface}},
        {"interface colon", "(0.000000) can:0 123#", {Issue::invalid_interface}},
        {"interface slash", "(0.000000) bus/can0 123#", {Issue::invalid_interface}},
        {"reserved interface .", "(0.000000) . 123#", {Issue::invalid_interface}},
        {"reserved interface ..", "(0.000000) .. 123#", {Issue::invalid_interface}},
        {"non-ASCII interface", "(0.000000) can\xC3\xA9 123#", {Issue::invalid_interface}},
        {"missing frame", "(0.000000) can0", {Issue::invalid_frame}},
        {"missing delimiter", "(0.000000) can0 123", {Issue::invalid_frame}},
        {"short ID", "(0.000000) can0 12#", {Issue::invalid_identifier}},
        {"four-digit ID", "(0.000000) can0 0123#", {Issue::invalid_identifier}},
        {"non-hex ID", "(0.000000) can0 G23#", {Issue::invalid_identifier}},
        {"standard overflow", "(0.000000) can0 800#", {Issue::invalid_identifier}},
        {"SocketCAN RTR bit", "(0.000000) can0 40000000#", {Issue::invalid_identifier}},
        {"SocketCAN EFF bit", "(0.000000) can0 80000123#", {Issue::invalid_identifier}},
        {"odd payload", "(0.000000) can0 123#ABC", {Issue::odd_payload_digits}},
        {"non-hex payload", "(0.000000) can0 123#0G", {Issue::invalid_payload_hex}},
        {"dotted payload", "(0.000000) can0 123#01.02.", {Issue::invalid_payload_hex}},
        {"nine bytes", "(0.000000) can0 123#001122334455667788", {Issue::payload_too_long}},
        {"unknown suffix", "(0.000000) can0 123#00 TX", {Issue::unexpected_fields}},
        {"extra suffix", "(0.000000) can0 123#00 R extra", {Issue::unexpected_fields}},
        {"direction suffix", "(0.000000) can0 123#00 T", {Issue::direction_suffix, Kind::unsupported}},
        {"FD", "(0.000000) can0 123##40102", {Issue::can_fd, Kind::unsupported}},
        {"extended FD without data", "(0.000000) can0 00000123##F", {Issue::can_fd, Kind::unsupported}},
        {"FD without flags", "(0.000000) can0 123##", {Issue::invalid_frame}},
        {"FD bad flags", "(0.000000) can0 123##Z01", {Issue::invalid_frame}},
        {"FD odd payload", "(0.000000) can0 123##41", {Issue::odd_payload_digits}},
        {"invalid ID with FD", "(0.000000) can0 800##4", {Issue::invalid_identifier}},
        {"RTR without DLC", "(0.000000) can0 123#R", {Issue::remote_frame, Kind::unsupported}},
        {"extended RTR", "(0.000000) can0 00000123#r8_F", {Issue::remote_frame, Kind::unsupported}},
        {"bad RTR DLC", "(0.000000) can0 123#R9", {Issue::invalid_frame}},
        {"extra RTR byte", "(0.000000) can0 123#R801", {Issue::invalid_frame}},
        {"error frame min flag value", "(0.000000) can0 20000000#0000000000000000", {Issue::error_frame, Kind::unsupported}},
        {"error frame max flag value", "(0.000000) can0 3FFFFFFF#0000000000000000", {Issue::error_frame, Kind::unsupported}},
        {"malformed error frame", "(0.000000) can0 20000004#ZZ", {Issue::invalid_payload_hex}},
        {"XL", "(0.000000) can0 FF7FF#80:22:12345678#CAFE", {Issue::can_xl, Kind::unsupported}},
        {"XL missing XLF bit", "(0.000000) can0 FF7FF#00:22:12345678#CAFE", {Issue::invalid_frame}},
        {"XL priority overflow", "(0.000000) can0 00800#80:22:12345678#CAFE", {Issue::invalid_identifier}},
        {"truncated XL", "(0.000000) can0 00123#80:22:12345678#", {Issue::invalid_frame}},
        {"raw DLC", "(0.000000) can0 123#0011223344556677_9", {Issue::raw_dlc, Kind::unsupported}},
        {"short DLC extension", "(0.000000) can0 123#00_9", {Issue::invalid_frame}},
        {"malformed before suffix", "(0.000000) can0 123#GG R", {Issue::invalid_payload_hex}},
        {"FD with direction", "(0.000000) can0 123##40102 R", {Issue::can_fd, Kind::unsupported}},
    };
    for (const auto& item : issues) {
        checks.issue(parse_candump_line(item.text, 42), item.expected, 42, item.label);
    }

    std::string input = "(0.000000) can0 123#";
    const auto owned = parse_candump_line(input, 3);
    input.assign(adw::io::candump_max_line_bytes, ' ');
    checks.frame(owned, {0, "can0", 0x123, Format::standard, 0}, 3, "result owns its interface");
    input.replace(0, 20, "(0.000000) can0 123#");
    checks.frame(parse_candump_line(input, 42), {0, "can0", 0x123, Format::standard, 0}, 42, "line at limit");
    input.push_back(' ');
    checks.issue(parse_candump_line(input, 42), {Issue::line_too_long}, 42, "overlong line");

    input = "(0.000000) can0 123##4" + std::string(128, 'A');
    checks.issue(parse_candump_line(input, 42), {Issue::can_fd, Kind::unsupported}, 42, "64-byte FD");
    input += "AA";
    checks.issue(parse_candump_line(input, 42), {Issue::payload_too_long}, 42, "65-byte FD");

    input = "(0.000000) can0 00123#80:22:12345678#" + std::string(4096, 'B');
    checks.issue(parse_candump_line(input, 42), {Issue::can_xl, Kind::unsupported}, 42, "2048-byte XL");
    input += "BB";
    checks.issue(parse_candump_line(input, 42), {Issue::payload_too_long}, 42, "2049-byte XL");

    input = "(0.000000) can0 123#A";
    input.push_back('\0');
    checks.issue(parse_candump_line(input, 42), {Issue::invalid_payload_hex}, 42, "embedded NUL");
}

void check_classical_payload_lengths(Checks& checks)
{
    constexpr std::string_view hex_data = "a5000123456789ff";
    constexpr std::array<std::uint8_t, 8> bytes{0xA5, 0x00, 0x01, 0x23, 0x45, 0x67, 0x89, 0xFF};
    for (std::size_t size = 0; size <= bytes.size(); ++size) {
        const auto input = "(0.000000) can0 123#" + std::string{hex_data.substr(0, size * 2)};
        ExpectedFrame expected{0, "can0", 0x123, Format::standard, size};
        std::copy_n(bytes.begin(), size, expected.data.begin());
        checks.frame(parse_candump_line(input, 42), expected, 42, input);
    }
}

void check_drop_counts(Checks& checks)
{
    using adw::io::CandumpDropCount;
    struct Valid {
        std::string_view text, socket;
        std::int64_t printed_increment, printed_total;
        std::uint32_t increment, total;
    };
    const Valid valid[]{
        {"DROPCOUNT: dropped 1740 CAN frames on 'can0' socket (total drops 251533)", "can0", 1740, 251533, 1740, 251533},
        {"\xEF\xBB\xBF\tDROPCOUNT: dropped 1 CAN frame on '%3&x'y' socket (total drops 0) \t\r\n", "%3&x'y", 1, 0, 1, 0},
        {"DROPCOUNT: dropped 4294967295 CAN frames on 'can-1' socket (total drops 4294967295)", "can-1",
         4294967295, 4294967295, UINT32_MAX, UINT32_MAX},
        {"DROPCOUNT: dropped -2147483648 CAN frames on 'can1' socket (total drops -1)", "can1",
         INT32_MIN, -1, 2147483648U, UINT32_MAX},
    };
    for (const auto& item : valid) {
        std::string input{item.text};
        const auto result = parse_candump_line(input, 1);
        input.assign(input.size(), 'x');
        const auto* notice = std::get_if<CandumpDropCount>(&result);
        if (!notice || notice->line_number != 1 || notice->socket_name != item.socket ||
            notice->printed_increment != item.printed_increment || notice->printed_total != item.printed_total ||
            notice->increment() != item.increment || notice->total() != item.total) {
            checks.fail(item.text, "Incorrect typed socket evidence");
        }
    }
    const std::string_view malformed[]{
        "dropped 0 CAN frame on 'can0' socket (total drops 5)",
        "dropped 1 CAN frames on 'can0' socket (total drops 5)",
        "dropped 2 CAN frame on 'can0' socket (total drops 5)",
        "dropped -1 CAN frame on 'can0' socket (total drops 5)",
        "dropped +1 CAN frame on 'can0' socket (total drops 5)",
        "dropped 01 CAN frame on 'can0' socket (total drops 5)",
        "dropped 4294967296 CAN frames on 'can0' socket (total drops 5)",
        "dropped 1 CAN frame on 'can0' socket (total drops -2147483649)",
        "dropped 1 CAN frame on 'can0' socket (total drops 4294967296)",
        "dropped 1 CAN frame on 'can0' socket (total drops -0)",
        "dropped 1 CAN frame on 'can0' socket (total drops 5) suffix",
        "dropped 1 CAN frame on 'can0' socket (total drops 5",
        "dropped 1 CAN frame on can0 socket (total drops 5)",
        "dropped 1 CAN frame on '..' socket (total drops 5)",
        "dropped 1 CAN frame on 'can/0' socket (total drops 5)",
        "dropped 1 CAN frame on 'can:0' socket (total drops 5)",
        "dropped 1 CAN frame on 'two names' socket (total drops 5)",
        "dropped 1 CAN frame on '1234567890123456' socket (total drops 5)",
        "dropped  1 CAN frame on 'can0' socket (total drops 5)",
    };
    for (const auto suffix : malformed) {
        const auto text = std::string{"DROPCOUNT: "} + std::string{suffix};
        checks.issue(parse_candump_line(text, 19), {Issue::invalid_drop_count}, 19, text);
    }
}

void check_remote_dlc(Checks& checks)
{
    for (std::string_view prefix : {"(0.000000) can0 123#R", "(0.000000) can0 00000123#R"}) {
        for (char dlc : std::string_view{"012345678"}) {
            auto input = std::string{prefix};
            input += dlc;
            checks.issue(parse_candump_line(input, 42), {Issue::remote_frame, Kind::unsupported}, 42, input);
        }
    }
}

using FixtureResult = std::variant<ExpectedFrame, ExpectedIssue>;

template <std::size_t N>
void check_fixture(Checks& checks, const char* path, const FixtureResult (&expected)[N])
{
    std::ifstream input{path, std::ios::binary};
    if (!input) {
        checks.fail(path, "Cannot open fixture");
        return;
    }
    std::string line;
    for (std::size_t index = 0; index < N; ++index) {
        if (!std::getline(input, line)) {
            checks.fail(path, "Missing fixture line or read failed");
            return;
        }
        const auto number = index + 1;
        const auto label = std::string{path} + ':' + std::to_string(number);
        const auto result = parse_candump_line(line, number);
        if (const auto* frame = std::get_if<ExpectedFrame>(&expected[index])) {
            checks.frame(result, *frame, number, label);
        } else {
            checks.issue(result, std::get<ExpectedIssue>(expected[index]), number, label);
        }
    }
    if (std::getline(input, line) || input.bad() || !input.eof()) {
        checks.fail(path, "Unexpected fixture lines or read failed");
    }
}

void check_fixtures(Checks& checks)
{
    const FixtureResult frames[] = {
        ExpectedFrame{1'700'000'000'123'456'000, "can0", 0x123, Format::standard, 4, {1, 2, 3, 4}},
        ExpectedFrame{1'700'000'000'123'456'789, "can1", 0x123, Format::extended, 0},
        ExpectedFrame{1'700'000'000'123'457'000, "can0", 0x7FF, Format::standard, 8, {0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}},
        ExpectedFrame{1'700'000'000'123'458'001, "can1", 0x1FFFFFFF, Format::extended, 1, {0xFF}},
    };
    const FixtureResult rejected[] = {
        ExpectedIssue{Issue::can_fd, Kind::unsupported},
        ExpectedIssue{Issue::remote_frame, Kind::unsupported},
        ExpectedIssue{Issue::error_frame, Kind::unsupported},
        ExpectedIssue{Issue::invalid_identifier},
        ExpectedIssue{Issue::odd_payload_digits},
        ExpectedIssue{Issue::empty_line},
        ExpectedIssue{Issue::invalid_timestamp},
        ExpectedFrame{1'700'000'000'123'462'000, "can0", 0x124, Format::standard, 1, {0xFF}},
    };
    check_fixture(checks, "classical-synthetic.candump", frames);
    check_fixture(checks, "rejected-synthetic.candump", rejected);
}

} // namespace

int main(int argc, char* argv[])
{
    Checks checks;
    if (argc == 1) {
        check_lines(checks);
        check_drop_counts(checks);
        check_classical_payload_lengths(checks);
        check_remote_dlc(checks);
    } else if (argc == 2 && std::string_view{argv[1]} == "--fixtures") {
        check_fixtures(checks);
    } else {
        checks.fail("arguments", "Expected no arguments or --fixtures");
    }
    return checks.exit_code();
}
