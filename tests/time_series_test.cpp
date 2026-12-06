#include <adw/core/threshold_events.hpp>
#include "bolt_fixture.hpp"

#include <adw/application/time_series.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <ios>
#include <limits>
#include <new>
#include <source_location>
#include <span>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

using namespace adw;
using namespace std::chrono_literals;
using core::CanIdFormat;
using core::TimeSeriesError;

const core::TimeSeriesSelection angle{"can0", {CanIdFormat::standard, 0x123}, "Angle"};
const core::TimeSeriesSelection bolt_angle{"can0", {CanIdFormat::standard, 0x1E5}, "SteeringWheelAngle"};
constexpr std::string_view gm_sha256 = "7087641652d31d98c5b97a34fb0910fe23bb9294353a42be069daf8d61d62c30";

void check(bool condition, std::string_view message,
           std::source_location location = std::source_location::current())
{
    if (!condition) {
        throw std::runtime_error(std::to_string(location.line()) + ": " + std::string(message));
    }
}

core::DbcProfile fixture_profile()
{
    core::DbcSignalDefinition signal{.name = "Angle", .unit = "deg", .bit_length = 8,
        .is_signed = true, .factor = 0.5, .offset = 1.25, .minimum = -64, .maximum = 65,
        .labels = {{std::int64_t{127}, "Unavailable", 0}}};
    auto overflow = signal;
    overflow.factor = std::numeric_limits<double>::max();
    auto unsupported = signal;
    unsupported.unsupported_value_type = true;
    auto zero_offset = signal;
    zero_offset.offset = 0;
    auto second = signal;
    second.name = "SecondAngle";
    second.start_bit = 8;
    second.factor = 2;
    second.offset = 3;
    auto compiled = core::compile_profile({
        {angle.message, "Standard", 1, {signal}},
        {{CanIdFormat::extended, 0x123}, "Extended", 1, {signal}},
        {{CanIdFormat::standard, 0x124}, "Other", 1, {signal}},
        {{CanIdFormat::standard, 0x125}, "UnsupportedSignal", 1, {unsupported}},
        {{CanIdFormat::standard, 0x126}, "UnsupportedMessage", 1, {signal}, 0, true},
        {{CanIdFormat::standard, 0x127}, "Overflow", 1, {overflow}},
        {{CanIdFormat::standard, 0x128}, "Zero", 1, {zero_offset}},
        {{CanIdFormat::standard, 0x129}, "TwoSignals", 2, {signal, second}},
    });
    check(std::holds_alternative<core::DbcProfile>(compiled), "Synthetic profile did not compile");
    return std::get<core::DbcProfile>(std::move(compiled));
}

core::CanFrame frame(std::int64_t timestamp, std::uint8_t byte, core::DbcFrameKey key = angle.message,
                     std::string_view interface_name = "can0", std::size_t size = 1)
{
    return {core::CanTimestamp{timestamp}, std::string(interface_name), key.id, key.format, {byte}, size};
}

core::FrameSequence sequence(std::span<const core::CanFrame> input)
{
    return {input.size(), [input](core::FrameIndex index) -> const core::CanFrame& { return input[index]; }};
}

void check_order_and_selection(const core::DbcProfile& profile)
{
    const auto empty = std::get<core::TimeSeries>(core::build_time_series({}, profile, angle));
    check(empty.samples.empty() && empty.gaps.empty(), "Empty source should produce an empty series");
    const std::array one{frame(42, 0xFC)};
    const auto single = std::get<core::TimeSeries>(core::build_time_series(sequence(one), profile, angle));
    check(single.samples == std::vector<core::TimeSeriesSample>{{42, -0.75, 0}} && single.gaps.empty(),
          "Signed raw -4 with factor 0.5 and offset 1.25 should be -0.75");

    constexpr auto first = std::numeric_limits<std::int64_t>::min();
    constexpr auto last = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t t = (std::int64_t{1} << 53) + 4;
    const std::array input{frame(last, 2), frame(10, 3, angle.message, "can1"), frame(first, 0xFC),
        frame(t + 1, 4), frame(t, 5, {CanIdFormat::extended, 0x123}), frame(t, 0),
        frame(t, 0xFE), frame(10, 23, {CanIdFormat::standard, 0x124}), frame(11, 6, {CanIdFormat::standard, 0x444})};
    // At t, frame 5 has the higher physical value but must still precede frame 6.
    const std::vector<core::TimeSeriesSample> expected{
        {first, -0.75, 2}, {t, 1.25, 5}, {t, 0.25, 6}, {t + 1, 3.25, 3}, {last, 2.25, 0}};
    for (int run = 0; run != 2; ++run) {
        const auto actual = std::get<core::TimeSeries>(core::build_time_series(sequence(input), profile, angle));
        check(actual.samples == expected && actual.gaps.empty(),
              "Expected exact nanosecond order with original indices (including equal timestamps)");
        for (const auto& sample : actual.samples) {
            const auto& source = input.at(sample.frame_index);
            check(source.timestamp.count() == sample.timestamp_ns && source.id == 0x123
                  && source.id_format == CanIdFormat::standard && source.interface_name == "can0",
                  "Sample does not address its original frame");
        }
    }
    auto requested = angle;
    requested.message.format = CanIdFormat::extended;
    const auto extended = std::get<core::TimeSeries>(core::build_time_series(sequence(input), profile, requested));
    check(extended.samples == std::vector<core::TimeSeriesSample>{{t, 3.75, 4}},
          "Extended ID must be distinct from the same numeric Standard ID");
    constexpr core::DbcFrameKey two_signals{CanIdFormat::standard, 0x129};
    auto paired = frame(12, 2, two_signals, "can0", 2);
    paired.payload[1] = 5;
    const std::array pair{paired};
    const auto selected = std::get<core::TimeSeries>(core::build_time_series(sequence(pair), profile,
        {"can0", two_signals, "SecondAngle"}));
    check(selected.samples == std::vector<core::TimeSeriesSample>{{12, 13.0, 0}} && selected.gaps.empty(),
          "Selecting the second definition must use its own bits and scale");
}

void check_failures_and_gaps(const core::DbcProfile& profile)
{
    const std::array input{frame(2, 0x7F), frame(1, 0, angle.message, "can0", 0),
        frame(4, 0, angle.message, "can0", 2), frame(0, 0, angle.message, "can0", 9),
        frame(0, 0xFD), frame(0, 0, {CanIdFormat::standard, 0x444})};
    const auto actual = std::get<core::TimeSeries>(core::build_time_series(sequence(input), profile, angle));
    check(actual.samples == std::vector<core::TimeSeriesSample>{{0, -0.25, 4}},
          "Only the available numeric value must produce a sample");
    using enum core::DbcFrameStatus;
    check(actual.gaps == std::vector<core::TimeSeriesGap>{{0, 3, invalid_frame}, {1, 1, short_payload},
                {2, 0, core::DbcSignalStatus::value_label}, {4, 2, length_mismatch}},
          "Gaps must retain precise reasons, timestamps and original indices");
    const std::array zero{frame(10, 0, {CanIdFormat::standard, 0x128})};
    const auto zero_value = std::get<core::TimeSeries>(core::build_time_series(sequence(zero), profile,
        {"can0", {CanIdFormat::standard, 0x128}, "Angle"}));
    check(zero_value.samples == std::vector<core::TimeSeriesSample>{{10, 0.0, 0}} && zero_value.gaps.empty(),
          "A true zero must be present as a sample");

    const std::array special{frame(0, 2, {CanIdFormat::standard, 0x125}), frame(1, 2, {CanIdFormat::standard, 0x126}),
                             frame(2, 2, {CanIdFormat::standard, 0x127})};
    const std::array<core::TimeSeriesGap, 3> expected{{{0, 0, core::DbcSignalStatus::unsupported},
        {1, 1, unsupported_message}, {2, 2, core::DbcSignalStatus::physical_overflow}}};
    for (std::size_t i = 0; i < special.size(); ++i) {
        const core::TimeSeriesSelection selection{"can0", {CanIdFormat::standard, special[i].id}, "Angle"};
        const auto unavailable = std::get<core::TimeSeries>(core::build_time_series(sequence(special), profile, selection));
        check(unavailable.samples.empty() && unavailable.gaps == std::vector<core::TimeSeriesGap>{expected[i]},
              "Unavailable selected values must produce only a diagnostic gap");
    }

    const auto unmatched = std::get<core::TimeSeries>(core::build_time_series(sequence(special), profile, angle));
    check(unmatched.samples.empty() && unmatched.gaps.empty(), "Other CAN IDs should be ignored");
    check(std::get<TimeSeriesError>(core::build_time_series(sequence(input), profile,
                {"can0", {CanIdFormat::standard, 0x444}, "Angle"})) == TimeSeriesError::unknown_message,
          "Unknown ID selection must be explicit");
    check(std::get<TimeSeriesError>(core::build_time_series(sequence(input), profile,
                {"can0", angle.message, "Missing"})) == TimeSeriesError::unknown_signal, "Unknown signal name accepted");
    check(std::get<TimeSeriesError>(core::build_time_series({1, {}}, profile, angle)) == TimeSeriesError::invalid_source,
          "Missing sequence accessor accepted");
    check(std::get<TimeSeriesError>(core::build_time_series({}, profile, {"", angle.message, "Angle"}))
          == TimeSeriesError::invalid_selection, "Empty selection interface accepted");
    const core::FrameSequence inaccessible{1, [](core::FrameIndex) -> const core::CanFrame& {
        throw std::out_of_range("Broken source");
    }};
    check(std::get<TimeSeriesError>(core::build_time_series(inaccessible, profile, angle))
          == TimeSeriesError::invalid_source, "An inaccessible frame must fail the build");
    const core::FrameSequence unreadable{2, [&](core::FrameIndex index) -> const core::CanFrame& {
        if (index == 1) {
            throw std::ios_base::failure("read error");
        }
        return zero.front();
    }};
    check(std::get<TimeSeriesError>(core::build_time_series(unreadable, profile,
              {"can0", {CanIdFormat::standard, 0x128}, "Angle"})) == TimeSeriesError::invalid_source,
          "An accessor read error must return invalid_source instead of a partial series");
    const core::FrameSequence exhausted{1, [](core::FrameIndex) -> const core::CanFrame& {
        throw std::bad_alloc{};
    }};
    check(std::get<TimeSeriesError>(core::build_time_series(exhausted, profile, angle))
          == TimeSeriesError::resource_error, "Resource failure must be separate from a decoding gap");
    const core::FrameSequence oversized_allocation{1, [](core::FrameIndex) -> const core::CanFrame& {
        throw std::length_error("resource limit");
    }};
    check(std::get<TimeSeriesError>(core::build_time_series(oversized_allocation, profile, angle))
          == TimeSeriesError::resource_error, "Resource limit must remain separate from invalid_source");
    const core::FrameSequence broken_contract{1, [](core::FrameIndex) -> const core::CanFrame& {
        throw std::domain_error("unexpected accessor error");
    }};
    bool propagated = false;
    try {
        (void)core::build_time_series(broken_contract, profile, angle);
    } catch (const std::domain_error&) {
        propagated = true;
    }
    check(propagated, "An unrelated accessor error must propagate");
    if constexpr (std::numeric_limits<std::size_t>::max() > std::numeric_limits<core::FrameIndex>::max()) {
        auto oversized = sequence(input);
        oversized.size = static_cast<std::size_t>(std::numeric_limits<core::FrameIndex>::max()) + 1;
        check(std::get<TimeSeriesError>(core::build_time_series(oversized, profile, angle)) == TimeSeriesError::frame_index_limit,
              "Source outside FrameIndex range accepted");
    }
}

void check_cancellation(const core::DbcProfile& profile)
{
    constexpr core::FrameIndex stop_at = 12;
    std::vector<core::CanFrame> input;
    std::vector<core::TimeSeriesSample> expected;
    for (core::FrameIndex index = 0; index < 64; ++index) {
        const auto timestamp = std::int64_t{index} * 10;
        input.push_back(frame(timestamp, static_cast<std::uint8_t>(index)));
        expected.push_back({timestamp, 0.5 * index + 1.25, index});
    }
    std::stop_source stop;
    std::size_t visited{};
    const core::FrameSequence cancellable{input.size(), [&](core::FrameIndex index) -> const core::CanFrame& {
        check(index == visited, "Unexpected source order during cancellation test");
        ++visited;
        if (index == stop_at) {
            stop.request_stop(); // Twelve earlier matching frames have already been decoded and added.
        }
        return input[index];
    }};
    const auto result = core::build_time_series(cancellable, profile, angle, stop.get_token());
    const auto* error = std::get_if<TimeSeriesError>(&result);
    check(error && *error == TimeSeriesError::cancelled && visited == stop_at + 1,
          "Cancellation after matching samples must discard partial output");
    check(std::get<TimeSeriesError>(core::build_time_series({}, profile, angle, stop.get_token()))
                == TimeSeriesError::cancelled, "An already cancelled request must return cancellation");

    const auto retried = std::get<core::TimeSeries>(core::build_time_series(sequence(input), profile, angle));
    check(retried.samples == expected && retried.gaps.empty(), "Retry must produce the complete original series");
    const std::array replacement{frame(5, 2)};
    const auto fresh = std::get<core::TimeSeries>(core::build_time_series(sequence(replacement), profile, angle));
    check(fresh.samples == std::vector<core::TimeSeriesSample>{{5, 2.25, 0}} && fresh.gaps.empty(),
          "A new request must not contain stale samples");
}

std::shared_ptr<const application::CanLog> load_log(const std::filesystem::path& path, bool require_every_line = false)
{
    application::ImportSession importer;
    check(importer.start(path), "Could not start candump import");
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto outcome = importer.poll().outcome) {
            check(outcome->report.status != io::ImportStatus::not_found, "CAN log file not found");
            check(outcome->report.status == io::ImportStatus::completed && outcome->log, "Candump import failed");
            const auto& progress = outcome->report.progress;
            check(!require_every_line || (progress.malformed == 0 && progress.unsupported == 0),
                  "Invalid Bolt fixture: candump contains rejected lines");
            return std::make_shared<const application::CanLog>(std::move(*outcome->log));
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Candump import timed out");
}

void check_application(core::DbcProfile profile)
{
    auto log = load_log("rejected-synthetic.candump");
    auto snapshot = std::make_shared<const application::DbcProfileSnapshot>(
        application::DbcProfileSnapshot{"synthetic.dbc", {{std::move(profile), {}}, ""}});
    core::TimeSeriesSelection selection{"can0", {CanIdFormat::standard, 0x124}, "Angle"};
    using enum application::TimeSeriesInputError;
    using application::TimeSeriesInputError;
    check(std::get<TimeSeriesInputError>(application::build_time_series({}, snapshot, "can0", selection))
          == missing_log, "Missing log accepted");
    check(std::get<TimeSeriesInputError>(application::build_time_series(log, {}, "can0", selection))
          == missing_profile, "Missing profile accepted");
    check(std::get<TimeSeriesInputError>(application::build_time_series(log, snapshot, "", selection))
          == unbound_profile, "Unbound profile accepted");
    check(std::get<TimeSeriesInputError>(application::build_time_series(log, snapshot, "can1", selection))
          == interface_mismatch, "Profile for another interface accepted");
    const auto result = std::get<application::TimeSeriesSnapshot>(
        application::build_time_series(log, snapshot, "can0", selection));
    check(result.log == log && result.profile == snapshot, "Result must retain the source snapshots");
    log.reset();
    snapshot.reset();
    check(result.series.samples == std::vector<core::TimeSeriesSample>{{1'700'000'000'123'462'000, 0.75, 0}}
          && result.series.gaps.empty(), "Wrong imported series");
    const auto& source = result.log->at(result.series.samples.front().frame_index);
    check(source.line_number == 8 && source.frame.id == 0x124,
          "Physical source line must resolve separately from the zero-based FrameIndex");
}

struct MemoryUse {
    std::size_t working_set{};
    std::size_t peak_working_set{};
    std::size_t private_bytes{};
};

std::optional<MemoryUse> memory_use()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        return MemoryUse{counters.WorkingSetSize, counters.PeakWorkingSetSize, counters.PrivateUsage};
    }
#endif
    return std::nullopt;
}

int bolt_raw(const core::CanFrame& can)
{
    const int word = can.payload[1] * 256 + can.payload[2];
    return word >= 0x8000 ? word - 0x10000 : word;
}

void check_bolt(const std::filesystem::path& dbc, const std::filesystem::path& capture, bool dump,
                std::ostream& transcript)
{
    adw::test::require_bolt_fixture(dbc, capture);
    auto loaded = io::load_dbc(dbc);
    if (const auto* issue = std::get_if<io::DbcLoadIssue>(&loaded)) {
        check(issue->code != io::DbcLoadError::open_error, "GM profile could not be opened");
    }
    check(std::holds_alternative<io::LoadedDbc>(loaded), "GM profile did not load");
    auto profile = std::make_shared<const application::DbcProfileSnapshot>(
        application::DbcProfileSnapshot{dbc, {std::get<io::LoadedDbc>(std::move(loaded)), std::string(gm_sha256)}});
    auto log = load_log(capture, true);
    check(log->size() == 8'399, "Unexpected Bolt frame count");
    const auto before = memory_use();
    const auto start = std::chrono::steady_clock::now();
    const auto result = std::get<application::TimeSeriesSnapshot>(
        application::build_time_series(log, profile, "can0", bolt_angle));
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    const auto after = memory_use();
    check(result.series.gaps.empty() && result.series.samples.size() == 5'999, "Unexpected Bolt series size or gaps");
    // Independent integer decoder + maximal-run oracle, pinned GM/Bolt pair.
    const core::ThresholdRule rule{core::ThresholdDirection::rising, 1.0, 0.5, 100'000'000};
    const std::vector<core::ThresholdEvent> expectedEvents{
        {{11'670'394'682, 1.0, 1635}, {11'780'261'609, 1.5625, 1650}},
        {{50'029'672'269, 1.0, 7005}, {50'130'472'165, 1.875, 7019}}
    };
    check(std::get<std::vector<core::ThresholdEvent>>(core::detect_threshold_events(result.series, rule)) == expectedEvents,
          "Bolt threshold crossings or confirmations differ");
    const auto& definition = profile->data.loaded.profile;
    const auto& signals = definition.definition(bolt_angle.message)->signals;
    const auto index = static_cast<std::size_t>(std::ranges::find(signals, bolt_angle.signal_name,
        &core::DbcSignalDefinition::name) - signals.begin());
    std::vector<core::TimeSeriesSample> expected;
    for (std::size_t row = 0; row < log->size(); ++row) {
        const auto& can = log->at(row).frame;
        if (can.id == 0x1E5) {
            check(can.interface_name == "can0" && can.id_format == CanIdFormat::standard && can.payload_size == 8,
                  "Unexpected Bolt source");
            expected.push_back({can.timestamp.count(), bolt_raw(can) * 0.0625, static_cast<core::FrameIndex>(row)});
        }
    }
    std::ranges::sort(expected, [](const auto& a, const auto& b) {
        return std::pair{a.timestamp_ns, a.frame_index} < std::pair{b.timestamp_ns, b.frame_index};
    });
    check(result.series.samples == expected, "Bolt timestamp, original FrameIndex or physical value differs");
    check(expected.front() == core::TimeSeriesSample{0, -0.4375, 2}, "Bolt control point differs");

    transcript << std::setprecision(std::numeric_limits<double>::max_digits10);
    for (const auto& sample : result.series.samples) {
        const auto& source = result.log->at(sample.frame_index);
        const auto decoded = core::decode_frame(definition, source.frame);
        const auto& raw = decoded.signals.at(index).raw;
        check(raw && std::get<std::int64_t>(*raw) == bolt_raw(source.frame), "Bolt raw value differs");
        check(source.line_number == sample.frame_index + 1, "Unexpected Bolt physical line");
        transcript << sample.frame_index << '\t' << source.line_number << '\t' << sample.timestamp_ns << '\t'
                   << source.frame.interface_name << '\t' << std::hex << source.frame.id << std::dec << '\t'
                   << (source.frame.id_format == CanIdFormat::extended) << '\t' << std::get<std::int64_t>(*raw) << '\t'
                   << sample.physical << '\n';
    }
    if (!dump) {
        std::cerr << "Bolt: " << result.series.samples.size() << " samples, " << elapsed.count()
                  << " ms; sample storage " << result.series.samples.capacity() * sizeof(core::TimeSeriesSample)
                  << " bytes allocated\n";
        if (before && after) {
            std::cerr << "Process working/peak/private bytes before: " << before->working_set << '/'
                      << before->peak_working_set << '/' << before->private_bytes << "; after: " << after->working_set
                      << '/' << after->peak_working_set << '/' << after->private_bytes << '\n';
        }
    }
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    constexpr std::wstring_view bolt_option = L"--bolt";
    constexpr std::wstring_view dump_option = L"--dump-bolt";
#else
int main(int argc, char** argv)
{
    constexpr std::string_view bolt_option = "--bolt";
    constexpr std::string_view dump_option = "--dump-bolt";
#endif
    try {
        if (argc == 4 && (bolt_option == argv[1] || dump_option == argv[1])) {
            std::ostringstream transcript;
            check_bolt(std::filesystem::path{argv[2]}, std::filesystem::path{argv[3]}, dump_option == argv[1], transcript);
            check(std::ranges::count(transcript.view(), '\n') == 5'999, "Incomplete Bolt numerical transcript");
            std::cout << transcript.view() << std::flush;
            check(static_cast<bool>(std::cout), "Could not write the Bolt numerical transcript");
        } else {
            check(argc == 1, "Expected no arguments or --bolt/--dump-bolt PROFILE CAPTURE");
            auto profile = fixture_profile();
            check_order_and_selection(profile);
            check_failures_and_gaps(profile);
            check_cancellation(profile);
            check_application(std::move(profile));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
