#include "bolt_fixture.hpp"

#include <adw/io/candump_importer.hpp>
#include <adw/io/dbc_parser.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
using namespace adw::core;
using namespace adw::io;
using namespace std::literals;
namespace fs = std::filesystem;

#define CHECK(...) do { if (!(__VA_ARGS__)) { throw std::runtime_error( \
    std::to_string(__LINE__) + ": " + #__VA_ARGS__); } } while (false)

struct Workspace {
    Workspace() : dir(fs::temp_directory_path() / ("adw-dbc-" + std::to_string(std::random_device{}())))
    {
        CHECK(fs::create_directory(dir));
    }
    ~Workspace()
    {
        std::error_code error;
        fs::remove_all(dir, error);
    }
    DbcLoadResult load(std::string_view text) const
    {
        const auto path = dir / "profile.dbc";
        std::ofstream output(path, std::ios::binary);
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.close();
        CHECK(output.good());
        return load_dbc(path);
    }
    fs::path dir;
};

LoadedDbc loaded_from(DbcLoadResult attempt)
{
    if (const auto* issue = std::get_if<DbcLoadIssue>(&attempt)) {
        throw std::runtime_error("DBC load error " + std::to_string(static_cast<int>(issue->code))
            + " at line " + std::to_string(issue->line)
            + (issue->definition_error ? " definition " + std::to_string(static_cast<int>(*issue->definition_error)) : ""));
    }
    return std::get<LoadedDbc>(std::move(attempt));
}

DbcProfile profile_from(DbcLoadResult attempt)
{
    return loaded_from(std::move(attempt)).profile;
}

void error(DbcLoadResult attempt, DbcLoadError status, std::size_t line,
    std::optional<DbcDefinitionError> detail = {})
{
    const auto* issue = std::get_if<DbcLoadIssue>(&attempt);
    CHECK(issue && issue->code == status && issue->line == line && issue->definition_error == detail);
}

CanFrame frame(std::uint32_t id, std::initializer_list<std::uint8_t> bytes,
    CanIdFormat format = CanIdFormat::standard)
{
    CanFrame result{.timestamp = 987654321ns, .interface_name = "can0", .id = id,
                    .id_format = format, .payload_size = bytes.size()};
    CHECK(bytes.size() <= result.payload.size());
    std::copy(bytes.begin(), bytes.end(), result.payload.begin());
    return result;
}

void value(const DecodedDbcFrame& decoded, std::size_t index, DbcRaw raw, double physical)
{
    CHECK(decoded.status == DbcFrameStatus::decoded && index < decoded.signals.size());
    const auto& signal = decoded.signals[index];
    CHECK(signal.definition_index == index && signal.status == DbcSignalStatus::decoded);
    CHECK(signal.raw == raw && signal.physical && !signal.label_index);
    CHECK(std::abs(*signal.physical - physical) <= 1e-10);
}

void bit_vectors(const Workspace& work)
{
    const auto profile = profile_from(work.load(R"DBC(BO_ 256 IntelSmall: 4 Node
 SG_ Enabled : 0|1@1+ (1,0) [0|1] "" Node
 SG_ SignedByte : 8|8@1- (1,0) [-128|127] "" Node
 SG_ CrossByte : 20|12@1+ (0.5,-2) [0|4095] "kPa" Node
BO_ 257 MotorolaSmall: 2 Node
 SG_ SignedBit : 7|1@0- (1,0) [-1|0] "" Node
 SG_ CrossByte : 3|12@0+ (-1,4095) [0|4095] "" Node
BO_ 258 MotorSigned16: 3 Node
 SG_ Angle : 15|16@0- (0.0625,0) [-2048|2048] "deg" Node
BO_ 259 IntelU64: 8 Node
 SG_ Raw : 0|64@1+ (1,0) [0|0] "" Node
BO_ 260 IntelI64: 8 Node
 SG_ Raw : 0|64@1- (1,0) [0|0] "" Node
BO_ 261 MotorU64: 8 Node
 SG_ Raw : 7|64@0+ (1,0) [0|0] "" Node
BO_ 262 MotorI64: 8 Node
 SG_ Raw : 7|64@0- (1,0) [0|0] "" Node
BO_ 263 PhysicalOverflow: 1 Node
 SG_ Raw : 0|8@1+ (1e308,0) [0|0] "" Node
BO_ 291 Standard: 1 Node
 SG_ A : 0|8@1+ (+1,+0) [0|255] "" Node
BO_ 2147483939 Extended: 1 Node
 SG_ A : 0|8@1+ (2,0) [0|255] "" Node
)DBC"));
    const auto first = frame(256, {1, 0x80, 0xc0, 0xab});
    const auto intel = decode_frame(profile, first);
    value(intel, 0, std::uint64_t{1}, 1);
    value(intel, 1, std::int64_t{-128}, -128);
    value(intel, 2, std::uint64_t{0xabc}, 1372);
    CHECK(intel.timestamp == first.timestamp && intel.key.id == first.id);
    const auto* definition = profile.definition(intel.key);
    CHECK(definition && definition->name == "IntelSmall" && definition->line == 1);
    CHECK(definition->signals[2].unit == "kPa" && definition->signals[2].line == 4);
    CHECK(first.payload[2] == 0xc0 && first.payload[3] == 0xab);

    const auto motor = decode_frame(profile, frame(257, {0xfd, 0x23}));
    value(motor, 0, std::int64_t{-1}, -1);
    value(motor, 1, std::uint64_t{0xd23}, 732);
    value(decode_frame(profile, frame(258, {0, 0xff, 0xf9})), 0, std::int64_t{-7}, -0.4375);
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
    value(decode_frame(profile, frame(259, {255, 255, 255, 255, 255, 255, 255, 255})), 0, maximum, 0x1p64);
    value(decode_frame(profile, frame(260, {0, 0, 0, 0, 0, 0, 0, 128})), 0, minimum, -0x1p63);
    value(decode_frame(profile, frame(261, {0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10})),
        0, std::uint64_t{0xfedcba9876543210ULL}, static_cast<double>(0xfedcba9876543210ULL));
    value(decode_frame(profile, frame(262, {128, 0, 0, 0, 0, 0, 0, 0})), 0, minimum, -0x1p63);
    value(decode_frame(profile, frame(262, {255, 255, 255, 255, 255, 255, 255, 255})), 0, std::int64_t{-1}, -1);
    value(decode_frame(profile, frame(291, {8})), 0, std::uint64_t{8}, 8);
    value(decode_frame(profile, frame(291, {8}, CanIdFormat::extended)), 0, std::uint64_t{8}, 16);
    const auto overflow = decode_frame(profile, frame(263, {3})).signals.at(0);
    CHECK(overflow.status == DbcSignalStatus::physical_overflow && overflow.raw == DbcRaw{std::uint64_t{3}}
        && !overflow.physical);

    using enum DbcFrameStatus;
    CHECK(decode_frame(profile, frame(256, {1, 2, 3})).status == short_payload);
    CHECK(decode_frame(profile, frame(256, {1, 2, 3, 4, 5})).status == length_mismatch);
    CHECK(decode_frame(profile, frame(256, {0, 0, 0, 0}, CanIdFormat::extended)).status == unknown_id);
    auto invalid = first;
    invalid.payload_size = 9;
    CHECK(decode_frame(profile, invalid).status == invalid_frame);
    CHECK(decode_frame(profile, frame(0x800, {0})).status == invalid_frame);
}

void metadata_and_unsupported(const Workspace& work)
{
    const auto profile = profile_from(work.load(R"DBC(VERSION ""
NS_ :
 CM_
 SG_MUL_VAL_
 SIG_VALTYPE_

BS_:
BU_: Node Other
VAL_TABLE_ General 0 "Zero" 1 "Truthy";
BO_ 10 Mux: 2 Node
 SG_ Selector M : 0|8@1+ (1,0) [0|255] "" Node
 SG_ BranchA m0 : 8|8@1+ (1,0) [0|255] "" Node
 SG_ BranchB m1 : 8|8@1+ (1,0) [0|255] "" Node
BO_ 11 Floating: 8 Node
 SG_ FloatSignal : 0|32@1+ (1,0) [0|10] "" Node
 SG_ Safe : 32|8@1+ (1,0) [0|255] "" Node
BO_ 12 FD: 12 Node
 SG_ LastByte : 88|8@1+ (1,0) [0|255] "" Node
BO_ 13 Labels: 2 Node
 SG_ Status : 0|8@1- (1,0) [-128|127] "" Node
 SG_ Value : 8|8@1+ (1,0) [0|255] "kPa" Node,Other
BO_ 14 ExtendedMux: 2 Node
 SG_ Sel : 0|8@1+ (1,0) [0|255] "" Node
 SG_ Data : 8|8@1+ (1,0) [0|255] "" Node
BO_TX_BU_ 13 : Node,Other;
CM_ SG_ 13 Value "Descriptive metadata, punctuation ; and escaped \"text\".";
BA_DEF_ "UseGMParameterIDs" INT 0 0;
BA_DEF_DEF_ "UseGMParameterIDs" 1;
BA_ "UseGMParameterIDs" 0;
BA_DEF_ "ProtocolType" STRING;
BA_ "ProtocolType" "GMLAN";
VAL_ 13 Status 0 "Not available" -1 "Error with \"detail\"";
SIG_VALTYPE_ 11 FloatSignal : 1;
SG_MUL_VAL_ 14 Data Sel 0-0,2-3;
)DBC"));
    for (const auto id : {10u, 12u, 14u}) {
        const auto result = decode_frame(profile, frame(id, {0, 255}));
        CHECK(result.status == DbcFrameStatus::unsupported_message && result.signals.empty());
    }
    const auto floats = decode_frame(profile, frame(11, {0, 0, 0, 0, 42, 0, 0, 0}));
    CHECK(floats.signals.at(0).status == DbcSignalStatus::unsupported);
    CHECK(!floats.signals[0].raw && !floats.signals[0].physical);
    value(floats, 1, std::uint64_t{42}, 42);
    const auto labels = decode_frame(profile, frame(13, {255, 77}));
    const auto& label = labels.signals.at(0);
    CHECK(label.status == DbcSignalStatus::value_label && label.raw == DbcRaw{std::int64_t{-1}} && !label.physical);
    CHECK(label.label_index);
    CHECK(profile.definition(labels.key)->signals[0].labels[*label.label_index].label == "Error with \"detail\"");
    value(labels, 1, std::uint64_t{77}, 77);
}

void value_table_boundaries(const Workspace& work)
{
    const std::string prefix = "BO_ 1 Good: 1 N\n SG_ A : 0|8@1+ (1,0) [0|255] \"\" N\n";
    const auto rejects = [&](std::string_view record, std::size_t line = 3) {
        const auto result = work.load(prefix + std::string(record));
        const auto* issue = std::get_if<DbcLoadIssue>(&result);
        if (!issue || issue->code != DbcLoadError::syntax_error || issue->line != line || issue->definition_error) {
            throw std::runtime_error("Expected only a syntax_error at line " + std::to_string(line)
                + " for: " + std::string(record));
        }
    };

    for (const auto directive : {"VAL_ 1 A "sv, "VAL_TABLE_ Values "sv}) {
        for (const auto tail : {
                 "1 \"One\"; 2 \"Two\";\n"sv,
                 "1 \"One\"; 2 \"Two\""sv,
                 "; 1 \"One\";\n"sv,
                 "; 1 \"One\""sv,
                 ";\n"sv,
                 "1 \"One\"; 2 \"Unterminated\n"sv,
                 "1 \"One\";;\n"sv}) {
            rejects(std::string(directive) + std::string(tail));
        }
    }
    rejects("VAL_ 1 A 1 \"One\";\nVAL_ 1 A 2 \"Two\"; 3 \"Three\"\n", 4);
    // The entire record must contain at least one complete pair before the EOF exception applies.
    for (const auto record : {"VAL_ 1 A"sv, "VAL_ 1 A \t "sv, "VAL_ 1 A\n"sv, "VAL_ 1 A \t\r\n"sv,
                              "VAL_ 1 A 1\n"sv, "VAL_ 1 A 1 \"Open\n"sv,
                              "VAL_ 1 A 1 \"One\" 2\n"sv, "VAL_TABLE_ Values 1 \"One\"\n"sv}) {
        rejects(record);
    }

    const auto check_labels = [](const LoadedDbc& loaded) {
        const auto decoded = decode_frame(loaded.profile, frame(1, {1}));
        CHECK(decoded.status == DbcFrameStatus::decoded);
        const auto* message = loaded.profile.definition(decoded.key);
        CHECK(message && message->signals.size() == 1);
        const auto& labels = message->signals.front().labels;
        CHECK(labels.size() == 2);
        CHECK(labels[0].raw == DbcRaw{std::uint64_t{1}} && labels[0].label == "One; first");
        CHECK(labels[1].raw == DbcRaw{std::uint64_t{2}} && labels[1].label == "Two");
        const auto& signal = decoded.signals.at(0);
        CHECK(signal.status == DbcSignalStatus::value_label && signal.label_index == 0 && !signal.physical);
        value(decode_frame(loaded.profile, frame(1, {3})), 0, std::uint64_t{3}, 3);
    };
    const auto terminated = loaded_from(work.load(prefix + "VAL_TABLE_ Values 3 \"Separate\"; \t\n"
        "VAL_ 1 A 1 \"One; first\" 2 \"Two\"; \t\r\n"));
    CHECK(terminated.notices.empty());
    check_labels(terminated);

    for (const auto ending : {""sv, "\r\n"sv}) {
        const auto at_eof = loaded_from(work.load(prefix + "VAL_ 1 A 1 \"One; first\" 2 \"Two\""
            + std::string(ending)));
        CHECK(at_eof.notices.size() == 1);
        CHECK(at_eof.notices[0].code == DbcNoticeCode::value_labels_terminated_by_eof
            && at_eof.notices[0].line == 3);
        check_labels(at_eof);
    }
}

void rejections(const Workspace& work)
{
    using Definition = DbcDefinitionError;
    using enum DbcLoadError;
    const std::string valid = "BO_ 1 Good: 1 Node\n SG_ A : 0|8@1+ (1,0) [0|255] \"\" Node\n";
    const auto bad_signal = [&](std::string_view descriptor) {
        return work.load("BO_ 1 Bad: 1 Node\n SG_ A : " + std::string(descriptor) + " \"\" Node\n");
    };
    error(load_dbc(work.dir / "absent.dbc"), open_error, 0);
    error(work.load(""), invalid_profile, 0, Definition::empty_profile);
    error(work.load("BO_ 1 Bad: 999 Node\n"), invalid_profile, 1, Definition::invalid_payload_size);
    error(work.load("BO_ 1 Bad: 9 Node\n"), invalid_profile, 1, Definition::invalid_payload_size);
    error(work.load("BO_ 2048 Bad: 1 Node\n"), invalid_profile, 1, Definition::invalid_identifier);
    error(work.load("BO_ 2684354560 Bad: 1 Node\n"), invalid_profile, 1, Definition::invalid_identifier);
    error(work.load("BO_ 4294967296 Bad: 1 Node\n"), syntax_error, 1);
    error(work.load(valid + "BO_ 1 Again: 1 Node\n"), invalid_profile, 3, Definition::duplicate_message);
    error(work.load(valid + "BO_ 2 Good: 1 Node\n"), invalid_profile, 3, Definition::duplicate_message);
    error(work.load(valid + " SG_ A : 0|1@1+ (1,0) [0|1] \"\" Node\n"), invalid_profile, 3, Definition::duplicate_signal);
    error(work.load(valid + " SG_ B : 7|1@0+ (1,0) [0|1] \"\" Node\n"), invalid_profile, 3, Definition::overlapping_signals);
    error(bad_signal("0|2@0+ (1,0) [0|3]"), invalid_profile, 2, Definition::out_of_bounds);
    error(bad_signal("0|65@1+ (1,0) [0|3]"), invalid_profile, 2, Definition::invalid_signal);
    error(bad_signal("0|8@1+ (nan,0) [0|3]"), invalid_profile, 2, Definition::invalid_scale);
    error(bad_signal("0|8@1+ (1,inf) [0|3]"), invalid_profile, 2, Definition::invalid_scale);
    error(bad_signal("0|8@1+ (1e999,0) [0|3]"), syntax_error, 2);
    error(bad_signal("0|8@1+ (1,0) [4|3]"), invalid_profile, 2, Definition::invalid_scale);
    error(bad_signal("0|8@3+ (1,0) [0|3]"), syntax_error, 2);
    error(work.load("BO_ 1 Bad: 1 Node\n SG_ A : 0|8@1+ (1,0) [0|3] \"unterminated"), syntax_error, 2);
    error(work.load(valid + "VAL_ 2 Missing 0 \"Zero\";\n"), syntax_error, 3);
    error(work.load(valid + "VAL_ 1 A 0 \"Zero\"\nCM_ \"Next record\";\n"), syntax_error, 3);
    error(work.load(valid + "VAL_ 1 A 0"), syntax_error, 3);
    error(work.load(valid + "VAL_ 1 A 256 \"Outside\";\n"), invalid_profile, 3, Definition::invalid_value_label);
    error(work.load(valid + "VAL_ 1 A 1 \"One\" 1 \"Duplicate\";\n"), invalid_profile, 3, Definition::invalid_value_label);
    error(work.load(valid + "VAL_ 1 A 18446744073709551616 \"Too big\";\n"), syntax_error, 3);
    error(work.load(valid + "BA_DEF_ BO_ \"VFrameFormat\" ENUM \"CAN\";\n"), unsupported_attribute, 3);
    error(work.load(valid + "BA_DEF_ \"UseGMParameterIDs\" INT 0 1;\n"
        "BA_DEF_DEF_ \"UseGMParameterIDs\" 1;\n"), unsupported_attribute, 4);
    error(work.load(valid + "SIG_TYPE_REF_ 1 A : Substitution;\n"), unsupported_directive, 3);
    error(work.load(valid + "CM_ \"\xf4\x90\x80\x80\";\n"), invalid_encoding, 3);
    error(work.load(valid + '\0'), invalid_encoding, 3);

    const auto crlf = profile_from(work.load("\xef\xbb\xbf" "BO_ 2 Encoding: 1 Node\r\n"
        " SG_ A : 0|8@1+ (1,0) [0|255] \"\xc2\xb0" "C\" Node"));
    CHECK(crlf.definition({CanIdFormat::standard, 2})->signals.at(0).unit == "\xc2\xb0" "C");

    const auto dialect = loaded_from(work.load(valid + "BO_ 2 Other: 1 Node\n"
        " SG_ B : 0|8@1+ (1,0) [0|255] \"\" Node\n"
        "VAL_ 1 Missing 0 \"Unused\";\nVAL_ 2 B 0 \"Zero\"\n"));
    CHECK(dialect.notices.size() == 2);
    CHECK(dialect.notices[0].code == DbcNoticeCode::unresolved_value_labels && dialect.notices[0].line == 5);
    CHECK(dialect.notices[1].code == DbcNoticeCode::value_labels_terminated_by_eof && dialect.notices[1].line == 6);
    CHECK(decode_frame(dialect.profile, frame(1, {0})).status == DbcFrameStatus::unsupported_message);
    CHECK(decode_frame(dialect.profile, frame(2, {0})).signals.at(0).status == DbcSignalStatus::value_label);

    const auto wide_label = profile_from(work.load("BO_ 1 Wide: 8 Node\n"
        " SG_ A : 0|64@1+ (1,0) [0|0] \"\" Node\nVAL_ 1 A 18446744073709551615 \"Unavailable\";\n"));
    const auto result = decode_frame(wide_label, frame(1, {255, 255, 255, 255, 255, 255, 255, 255}));
    CHECK(result.signals.at(0).status == DbcSignalStatus::value_label && !result.signals.at(0).physical);
}

std::size_t peak_working_set()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{sizeof(memory)};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)));
    return memory.PeakWorkingSetSize;
#else
    return 0;
#endif
}

void limits(const Workspace& work)
{
    const auto path = work.dir / "limits.dbc";
    {
        std::ofstream output(path, std::ios::binary);
        const std::string unit(150, 'u');
        for (std::size_t m = 0; m < dbc_max_messages; ++m) {
            output << "BO_ " << (std::uint64_t{0x80000000} + m) << " Msg_" << m << ": 8 Node\n";
            for (unsigned s = 0; s < 8; ++s) {
                output << " SG_ Signal_" << s << " : " << s * 8 << "|8@1+ (1,0) [0|255] \"" << unit << "\" Node\n";
            }
        }
        CHECK(dbc_max_signals == dbc_max_messages * 8);
        const auto used = static_cast<std::streamoff>(output.tellp());
        CHECK(used > 0 && static_cast<std::size_t>(used) < dbc_max_file_bytes);
        auto remaining = dbc_max_file_bytes - static_cast<std::size_t>(used);
        while (remaining != 0) {
            const auto chunk = std::min(remaining, dbc_max_line_bytes + 1);
            output << std::string(chunk - 1, ' ') << '\n';
            remaining -= chunk;
        }
        output.close();
        CHECK(output.good() && fs::file_size(path) == dbc_max_file_bytes);
    }
    const auto baseline = peak_working_set();
    const auto profile = profile_from(load_dbc(path));
    CHECK(profile.message_count() == dbc_max_messages);
    CHECK(profile.definition({CanIdFormat::extended, 4095})->signals.size() == 8);
    const auto peak = peak_working_set();
    const auto growth = peak - baseline;
    std::cout << "DBC input " << dbc_max_file_bytes << " bytes, " << dbc_max_messages << " messages, "
              << dbc_max_signals << " signals. Peak working set " << peak << ", growth " << growth << " bytes.\n";
#ifdef _WIN32
    CHECK(peak != 0 && growth <= 64ull * 1024 * 1024);
#endif
    {
        std::ofstream output(path, std::ios::binary | std::ios::app);
        output.put('\n');
        output.close();
        CHECK(output.good());
    }
    error(load_dbc(path), DbcLoadError::file_too_large, 0);
    const auto line = std::string(dbc_max_line_bytes, ' ');
    profile_from(work.load(line + "\nBO_ 1 Exact: 0 Node\n"));
    error(work.load(line + " \n"), DbcLoadError::line_too_long, 1);
    std::string too_many;
    for (std::size_t n = 0; n <= dbc_max_messages; ++n) {
        too_many += "BO_ " + std::to_string(0x80000000ULL + n) + " M_" + std::to_string(n) + ": 0 Node\n";
    }
    error(work.load(too_many), DbcLoadError::definition_limit, dbc_max_messages + 1);
    too_many = "BO_ 1 Big: 8 Node\n";
    for (std::size_t n = 0; n <= dbc_max_signals_per_message; ++n) {
        too_many += " SG_ S_" + std::to_string(n) + " m0 : 0|1@1+ (1,0) [0|1] \"\" Node\n";
    }
    error(work.load(too_many), DbcLoadError::definition_limit, dbc_max_signals_per_message + 2);

    // A single multiplexed definition consumes each quota slot without requiring a large payload.
    too_many.clear();
    for (std::size_t n = 0; n <= dbc_max_signals; ++n) {
        if (n % dbc_max_signals_per_message == 0) {
            too_many += "BO_ " + std::to_string(n / dbc_max_signals_per_message) + " Msg_" + std::to_string(n) + ": 1 Node\n";
        }
        too_many += " SG_ S_" + std::to_string(n) + " m0 : 0|1@1+ (1,0) [0|1] \"\" Node\n";
    }
    error(work.load(too_many), DbcLoadError::definition_limit,
        dbc_max_signals + dbc_max_signals / dbc_max_signals_per_message + 2);

    too_many = "BO_ 1 Msg: 1 Node\n";
    for (std::size_t n = 0; n <= dbc_max_notices; ++n) {
        too_many += "VAL_ 1 Missing 0 \"Zero\";\n";
    }
    error(work.load(too_many), DbcLoadError::definition_limit, dbc_max_notices + 2);

    constexpr std::size_t labels_per_row = 1024;
    CHECK(dbc_max_value_labels % labels_per_row == 0);
    std::string labels;
    for (std::size_t n = 0; n < labels_per_row; ++n) {
        labels += ' ' + std::to_string(n) + " \"Choice\"";
    }
    too_many.clear();
    for (std::size_t row = 0; row <= dbc_max_value_labels / labels_per_row; ++row) {
        too_many += "VAL_TABLE_ Table_" + std::to_string(row) + labels + ";\n";
    }
    error(work.load(too_many), DbcLoadError::definition_limit, dbc_max_value_labels / labels_per_row + 1);
}

void bolt(const fs::path& dbc, const fs::path& capture, std::ostream& transcript)
{
    adw::test::require_bolt_fixture(dbc, capture);
    const auto loaded = loaded_from(load_dbc(dbc));
    const auto& profile = loaded.profile;
    CHECK(profile.message_count() == 49);
    CHECK(loaded.notices.size() == 2);
    CHECK(loaded.notices[0].code == DbcNoticeCode::unresolved_value_labels && loaded.notices[0].line == 345);
    CHECK(loaded.notices[1].code == DbcNoticeCode::value_labels_terminated_by_eof && loaded.notices[1].line == 352);
    CHECK(decode_frame(profile, frame(715, {0, 0, 0, 0, 0, 0, 0, 0})).status == DbcFrameStatus::unsupported_message);
    struct Signal {
        std::uint32_t id;
        std::string_view name;
        std::string_view unit;
        unsigned byte;
        bool is_signed;
        double factor;
        DbcRaw first_raw;
        double first_value;
        std::size_t total;
        std::size_t seen{};
    };
    std::array targets{
        Signal{0x1e5, "SteeringWheelAngle", "deg", 1, true, 0.0625, std::int64_t{-7}, -0.4375, 5999},
        Signal{0x348, "FLWheelSpd", "km/h", 0, false, 0.0311, std::uint64_t{525}, 16.3275, 1200},
        Signal{0x34a, "RLWheelSpd", "km/h", 0, false, 0.0311, std::uint64_t{522}, 16.2342, 1200},
    };
    std::size_t seen{};
    const auto report = import_candump(capture, {.on_frames = [&](const FrameBatch& batch) {
        for (const auto& parsed : batch) {
            const auto& frame = parsed.frame;
            CHECK(frame.interface_name == "can0" && frame.id_format == CanIdFormat::standard);
            CHECK(parsed.line_number == ++seen);
            auto target = std::ranges::find(targets, frame.id, &Signal::id);
            CHECK(target != targets.end());
            CHECK(frame.payload_size == (target->is_signed ? 8 : 5));
            const auto result = decode_frame(profile, frame);
            CHECK(result.status == DbcFrameStatus::decoded && result.timestamp == frame.timestamp);
            const auto* definition = profile.definition(result.key);
            CHECK(definition);
            const auto sig = std::ranges::find(definition->signals, target->name, &DbcSignalDefinition::name);
            CHECK(sig != definition->signals.end() && sig->unit == target->unit);
            const auto index = static_cast<std::size_t>(sig - definition->signals.begin());
            // Independent byte-aligned oracle with fixed offsets and factors.
            const unsigned wire = frame.payload[target->byte] * 256u + frame.payload[target->byte + 1];
            const auto signed_value = static_cast<std::int64_t>(wire) - (wire >= 32768 ? 65536 : 0);
            const DbcRaw raw = target->is_signed ? DbcRaw{signed_value} : DbcRaw{std::uint64_t{wire}};
            const auto number = target->is_signed ? static_cast<double>(signed_value) : static_cast<double>(wire);
            value(result, index, raw, number * target->factor);
            if (target->seen++ == 0) {
                value(result, index, target->first_raw, target->first_value);
            }
        }
        return true;
    }});
    CHECK(report.status == ImportStatus::completed && report.progress.malformed == 0
        && report.progress.unsupported == 0 && report.progress.accepted == 8399);
    for (const auto& target : targets) {
        CHECK(target.seen == target.total);
    }
    transcript << "dbc.bolt.v1\t" << seen;
    for (const auto& target : targets) {
        transcript << '\t' << target.seen;
    }
    transcript << '\n';
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    constexpr auto bolt_option = L"--bolt"sv;
    constexpr auto limits_option = L"--limits"sv;
#else
int main(int argc, char** argv)
{
    constexpr auto bolt_option = "--bolt"sv;
    constexpr auto limits_option = "--limits"sv;
#endif
    try {
        if (argc == 4 && bolt_option == argv[1]) {
            std::ostringstream transcript;
            bolt(fs::path(argv[2]), fs::path(argv[3]), transcript);
            CHECK(!transcript.view().empty());
            std::cout << transcript.view() << std::flush;
            CHECK(std::cout);
            return 0;
        }
        const Workspace work;
        if (argc == 2 && limits_option == argv[1]) {
            limits(work);
        } else {
            CHECK(argc == 1);
            bit_vectors(work);
            metadata_and_unsupported(work);
            value_table_boundaries(work);
            rejections(work);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
