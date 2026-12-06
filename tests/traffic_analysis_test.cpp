#include <adw/core/traffic_analysis.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
using namespace adw::core;
using namespace std::chrono_literals;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::cerr << __LINE__ << ": " << #__VA_ARGS__ << '\n'; std::exit(1); } } while (false)

FrameSequence sequence(std::span<const CanFrame> frames)
{
    return {frames.size(), [frames](FrameIndex index) -> const CanFrame& { return frames[index]; }};
}

CanFrame frame(CanTimestamp time, std::uint32_t id = 0x123, std::initializer_list<std::uint8_t> payload = {},
               CanIdFormat format = CanIdFormat::standard, std::string interface_name = "can0")
{
    CanFrame result{time, std::move(interface_name), id, format};
    std::copy(payload.begin(), payload.end(), result.payload.begin());
    result.payload_size = payload.size();
    return result;
}

void sample()
{
    const CanFrame frames[] = {
        frame(10s, 0x123, {0xAA, 0xBB}),
        frame(10100ms, 0x123, {}, CanIdFormat::extended),
        frame(10250ms, 0x123, {0xFF, 0xAA}),
        frame(10750ms, 0x123, {0xAA, 0xBB, 0xCC}),
        frame(10800ms, 0x123, {0xBB}, CanIdFormat::standard, "can1"),
    };
    const auto input = sequence(frames);
    CHECK(find_frames(input, {}) == std::vector<FrameIndex>{0, 1, 2, 3, 4});
    CHECK(find_frames(input, {.id = 0x123, .format = CanIdFormat::extended}) == std::vector<FrameIndex>{1});
    CHECK(find_frames(input, {.interface_name = "can1", .id = 0x123}) == std::vector<FrameIndex>{4});
    CHECK(find_frames(input, {.payload = {0xAA, 0xBB}}) == std::vector<FrameIndex>{0, 3});
    CHECK(find_frames(input, {.payload = {0x00}}) == std::vector<FrameIndex>{});
    const auto query = parse_filter({"can0", "0x123", CanIdFormat::standard, "10.250", "10.750000000", "aa bb"});
    CHECK(std::holds_alternative<TrafficFilter>(query));
    CHECK(find_frames(input, std::get<TrafficFilter>(query)) == std::vector<FrameIndex>{3});
    CHECK(find_frames(sequence({}), {}) == std::vector<FrameIndex>{});
    CHECK(summarize_traffic(sequence({}))->groups.empty());

    const auto stats = summarize_traffic(input);
    CHECK(stats && stats->frame_count == 5 && stats->groups.size() == 3);
    CHECK(stats->interfaces == std::vector<std::string>{"can0", "can1"});
    CHECK(stats->by_count == std::vector<std::uint32_t>{0, 1, 2});
    const auto& standard = stats->groups.at(0);
    CHECK(standard.interface_index == 0 && standard.format == CanIdFormat::standard && standard.id == 0x123);
    CHECK(standard.count == 3 && standard.payload_bytes == 7);
    CHECK(std::abs(stats->share(standard) - 0.6L) < 1e-15L);
    CHECK(standard.min_payload == 2 && standard.max_payload == 3);
    CHECK(standard.first == 10s && standard.last == 10750ms);
    CHECK(standard.duplicate_timestamps == 0 && standard.backwards_steps == 0);
    const auto timing = standard.timing();
    CHECK(timing && timing->min_interval_ns == 250'000'000 && timing->max_interval_ns == 500'000'000);
    CHECK(timing->mean_interval_ns == 375'000'000);
    CHECK(timing->frequency_hz && std::abs(*timing->frequency_hz - 2.6666666666666667L) < 1e-15L);
    const auto& extended = stats->groups.at(1);
    CHECK(extended.format == CanIdFormat::extended && extended.id == 0x123);
    CHECK(extended.count == 1 && extended.min_payload == 0 && extended.max_payload == 0 && !extended.timing());
    CHECK(stats->groups.at(2).interface_index == 1 && stats->groups.at(2).count == 1);
}

void validation()
{
    CHECK(std::get<FilterError>(parse_filter({.id = "800", .format = CanIdFormat::standard})) == FilterError::identifier);
    CHECK(std::holds_alternative<TrafficFilter>(parse_filter({.id = "7FF", .format = CanIdFormat::standard})));
    CHECK(std::holds_alternative<TrafficFilter>(parse_filter({.id = "1FFFFFFF"})));
    CHECK(std::get<FilterError>(parse_filter({.id = "20000000"})) == FilterError::identifier);
    CHECK(std::get<FilterError>(parse_filter({.id = "0x"})) == FilterError::identifier);
    for (const auto value : {"GG", "A", "A A", "000000000000000000", "AA:BB"}) {
        CHECK(std::get<FilterError>(parse_filter({.payload = value})) == FilterError::payload);
    }
    const auto limit = parse_filter({.from = "-9223372036.854775808", .through = "9223372036.854775807"});
    CHECK(std::get<TrafficFilter>(limit).from == CanTimestamp::min());
    CHECK(std::get<TrafficFilter>(limit).through == CanTimestamp::max());
    CHECK(std::get<FilterError>(parse_filter({.from = "-9223372036.854775809"})) == FilterError::start_time);
    CHECK(std::get<FilterError>(parse_filter({.through = "9223372036.854775808"})) == FilterError::end_time);
    CHECK(std::get<FilterError>(parse_filter({.through = "1.0000000000"})) == FilterError::end_time);
    CHECK(std::get<FilterError>(parse_filter({.through = "1."})) == FilterError::end_time);
    CHECK(std::get<FilterError>(parse_filter({.from = "2", .through = "1.999999999"})) == FilterError::time_order);
}

void inclusive_time_bounds()
{
    constexpr auto t = 1'700'000'000'123'456'789ns;
    const CanFrame frames[] = {frame(t + 1ns), frame(t - 1ns), frame(t)};
    const auto input = sequence(frames);

    CHECK(find_frames(input, {.from = t}) == std::vector<FrameIndex>{0, 2});
    CHECK(find_frames(input, {.through = t}) == std::vector<FrameIndex>{1, 2});
    CHECK(find_frames(input, {.from = t, .through = t}) == std::vector<FrameIndex>{2});
    CHECK(find_frames(input, {.from = t - 1ns, .through = t + 1ns}) == std::vector<FrameIndex>{0, 1, 2});
}

void order_and_time()
{
    std::vector<CanFrame> frames(513, frame(1s, 0x999, {}, CanIdFormat::extended));
    frames.emplace_back(frame(2s, 0x321, {0x10, 0xAA, 0xBB, 0x20}));
    frames.emplace_back(frame(1s, 0x321, {0xAA, 0xBB}));
    frames.emplace_back(frame(2s, 0x321, {0xBB, 0xAA}));
    frames.emplace_back(frame(2s, 0x321, {0xAA, 0xCC, 0xBB}));
    const auto input = sequence(frames);
    CHECK(find_frames(input, {.id = 0x321, .payload = {0xAA, 0xBB}}) == std::vector<FrameIndex>{513, 514});
    const auto stats = summarize_traffic(input);
    CHECK(stats && stats->groups.size() == 2);
    const auto& equal = stats->groups.at(0);
    CHECK(equal.duplicate_timestamps == 512 && equal.backwards_steps == 0);
    CHECK(equal.timing()->min_interval_ns == 0 && equal.timing()->max_interval_ns == 0);
    CHECK(equal.timing()->mean_interval_ns == 0 && !equal.timing()->frequency_hz);
    const auto& reversed = stats->groups.at(1);
    CHECK(reversed.first == 2s && reversed.last == 2s && reversed.count == 4);
    CHECK(reversed.backwards_steps == 1 && reversed.duplicate_timestamps == 2 && !reversed.timing());

    const CanFrame wide[] = {frame(CanTimestamp::min()), frame(CanTimestamp::min()), frame(CanTimestamp::max())};
    const auto wide_stats = summarize_traffic(sequence(wide));
    const auto wide_time = wide_stats->groups.front().timing();
    CHECK(wide_time && wide_time->min_interval_ns == 0
        && wide_time->max_interval_ns == std::numeric_limits<std::uint64_t>::max());
    CHECK(wide_time->frequency_hz && *wide_time->frequency_hz > 0);
}

void load()
{
    const auto start = std::chrono::steady_clock::now();
    constexpr std::size_t count = 1'000'000;
    std::vector<CanFrame> frames(count, frame(0ns, 0x123, {0xAA}));
    for (std::size_t row = 0; row < frames.size(); ++row) {
        frames[row].timestamp = CanTimestamp(row * 1000);
    }
    const auto single = summarize_traffic(sequence(std::span(frames).first(100'000)));
    CHECK(single && single->groups.size() == 1 && single->groups[0].count == 100'000);
    const auto single_million = summarize_traffic(sequence(frames));
    CHECK(single_million && single_million->groups.size() == 1 && single_million->groups[0].count == count);
    for (std::size_t row = 0; row < frames.size(); ++row) {
        frames[row].id = static_cast<std::uint32_t>(row);
        frames[row].id_format = CanIdFormat::extended;
    }
    const auto input = sequence(frames);
    {
        const auto all = find_frames(input, {.payload = {0xAA}});
        CHECK(all && all->size() == count);
        for (std::size_t row = 0; row < count; ++row) {
            CHECK((*all)[row] == row);
        }
    }
    CHECK(find_frames(input, {.payload = {0xA0}}) == std::vector<FrameIndex>{});
    CHECK(find_frames(input, {.id = 999'999}) == std::vector<FrameIndex>{999'999});
    const auto unique_start = std::chrono::steady_clock::now();
    const auto unique = summarize_traffic(input);
    CHECK(unique && unique->groups.size() == count && unique->by_count.size() == count);
    for (std::size_t row = 0; row < count; ++row) {
        CHECK(unique->groups[row].id == row && unique->groups[row].count == 1 && unique->by_count[row] == row);
    }
    const auto unique_time = std::chrono::steady_clock::now() - unique_start;
    std::stop_source cancel;
    const auto request_stop = [&cancel](std::size_t scanned) { if (scanned == 4096) { cancel.request_stop(); } };
    CHECK(!find_frames(input, {}, {cancel.get_token(), request_stop}));
    std::stop_source cancel_stats;
    CHECK(!summarize_traffic(input, {cancel_stats.get_token(),
        [&cancel_stats](std::size_t scanned) { if (scanned == 4096) { cancel_stats.request_stop(); } }}));
    std::cout << "1M unique groups: " << std::chrono::duration_cast<std::chrono::milliseconds>(unique_time).count()
              << " ms; all load scenarios: "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()
              << " ms\n";
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)));
    std::cout << "Peak working set: " << memory.PeakWorkingSetSize << " bytes\n";
    CHECK(memory.PeakWorkingSetSize <= 512ULL * 1024 * 1024);
#endif
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--load") {
        load();
    } else {
        inclusive_time_bounds();
        sample();
        validation();
        order_and_time();
    }
}
