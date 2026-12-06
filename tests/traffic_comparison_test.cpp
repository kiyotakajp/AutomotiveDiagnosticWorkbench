#include <adw/core/traffic_analysis.hpp>
#include <adw/io/candump_importer.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
using namespace adw;
using namespace adw::core;
using enum CanIdFormat;
#define CHECK(...) do { if (!(__VA_ARGS__)) { std::cerr << __LINE__ << ": " << #__VA_ARGS__ << '\n'; std::exit(1); } } while (false)

FrameSequence sequence(const io::FrameBatch& rows)
{
    return {rows.size(), [&rows](FrameIndex i) -> const CanFrame& { return rows.at(i).frame; }};
}

io::FrameBatch load(const char* path)
{
    io::FrameBatch rows;
    const auto report = io::import_candump(std::filesystem::path(path), {[&](io::FrameBatch batch) {
        for (auto& row : batch) rows.push_back(std::move(row));
        return true;
    }, {}});
    CHECK(report.status == io::ImportStatus::completed);
    return rows;
}

struct ExpectedGroup {
    std::string_view interface_name;
    CanIdFormat format;
    std::uint32_t id;
    TrafficObservation a, b;
};

void check_group(const TrafficComparison& comparison, std::size_t i, const ExpectedGroup& expected,
                 const io::FrameBatch& a, const io::FrameBatch& b)
{
    const auto& g = comparison.groups.at(i);
    CHECK(comparison.interfaces.at(g.interface_index) == expected.interface_name);
    CHECK(g.format == expected.format && g.id == expected.id);
    CHECK(g.a == expected.a && g.b == expected.b);
    CHECK(g.count_delta() == static_cast<std::int64_t>(expected.b.count) - expected.a.count);
    const auto check_source = [&](TrafficObservation observation, const io::FrameBatch& frames) {
        if (observation.first_frame) {
            const auto& frame = frames.at(*observation.first_frame).frame;
            CHECK(frame.interface_name == expected.interface_name && frame.id_format == g.format && frame.id == g.id);
        }
    };
    check_source(g.a, a);
    check_source(g.b, b);
}

void fixture_cases()
{
    const auto a = load("traffic-analysis.candump");
    const auto b = load("classical-synthetic.candump");
    CHECK(a.size() == 5 && b.size() == 4);
    const ExpectedGroup rows[] = {
        {"can0", standard, 0x123, {3, 0}, {1, 0}},
        {"can0", extended, 0x123, {1, 1}, {}},
        {"can1", standard, 0x123, {1, 4}, {}},
        {"can1", extended, 0x123, {}, {1, 1}},
        {"can0", standard, 0x7FF, {}, {1, 2}},
        {"can1", extended, 0x1FFFFFFF, {}, {1, 3}},
    };
    const auto result = compare_traffic(sequence(a), sequence(b)).value();
    CHECK(result.groups.size() == std::size(rows));
    for (std::size_t i = 0; i < result.groups.size(); ++i) check_group(result, i, rows[i], a, b);

    const auto swapped = compare_traffic(sequence(b), sequence(a)).value();
    constexpr std::size_t swapped_order[] = {0, 3, 4, 5, 1, 2};
    CHECK(swapped.groups.size() == std::size(swapped_order));
    for (std::size_t i = 0; i < swapped.groups.size(); ++i) {
        auto expected = rows[swapped_order[i]];
        std::swap(expected.a, expected.b);
        check_group(swapped, i, expected, b, a);
    }

    const auto same = sequence(a);
    const auto identity = compare_traffic(same, same).value();
    CHECK(identity.groups.size() == 3);
    for (std::size_t i = 0; i < identity.groups.size(); ++i) {
        auto expected = rows[i];
        expected.b = expected.a;
        check_group(identity, i, expected, a, a);
    }

    const auto rejected = load("rejected-synthetic.candump");
    CHECK(rejected.size() == 1);
    const auto one = compare_traffic({}, sequence(rejected)).value();
    CHECK(one.groups.size() == 1);
    check_group(one, 0, {"can0", standard, 0x124, {}, {1, 0}}, {}, rejected);
    CHECK(rejected.at(*one.groups.front().b.first_frame).line_number == 8);
    const auto other = compare_traffic(sequence(rejected), {}).value();
    CHECK(other.groups.size() == 1);
    check_group(other, 0, {"can0", standard, 0x124, {1, 0}, {}}, rejected, {});
    CHECK(compare_traffic({}, {})->groups.empty());
}

void independent_interfaces()
{
    const std::string upper = "Long_Interface_Name";
    const std::string lower = "long_interface_name";
    TrafficComparison result;
    {
        const io::FrameBatch a{{1, {CanTimestamp{9}, upper, 1}}, {2, {CanTimestamp{1}, lower, 1}},
                               {3, {CanTimestamp{1}, upper, 1}}};
        const io::FrameBatch b{a[1], a[0]};
        result = compare_traffic(sequence(a), sequence(b)).value();
        CHECK(result.groups.size() == 2);
        check_group(result, 0, {upper, standard, 1, {2, 0}, {1, 1}}, a, b);
        check_group(result, 1, {lower, standard, 1, {1, 1}, {1, 0}}, a, b);
    }
    CHECK(result.interfaces == std::vector<std::string>{upper, lower});
}

void cancellation_and_bounds()
{
    CanFrame frame;
    std::size_t reads{};
    const auto at = [&](FrameIndex) -> const CanFrame& { ++reads; return frame; };
    const FrameSequence a{3, at}, b{8192, at};
    for (const auto stop_at : {std::size_t{0}, std::size_t{4096}, a.size + b.size}) {
        std::stop_source source;
        reads = 0;
        CHECK(!compare_traffic(a, b, {source.get_token(), [&](std::size_t done) {
            if (done == stop_at) source.request_stop();
        }}));
        CHECK(reads == stop_at);
    }
    std::stop_source stopped;
    stopped.request_stop();
    CHECK(!compare_traffic({}, {}, {stopped.get_token(), {}}));
    CHECK(compare_traffic(a, b)->groups.at(0).count_delta() == 8189);
    constexpr auto largest = std::numeric_limits<FrameIndex>::max();
    TrafficComparisonGroup limit{};
    limit.a.count = largest;
    CHECK(limit.count_delta() == -static_cast<std::int64_t>(largest));
    if constexpr (sizeof(std::size_t) > sizeof(FrameIndex)) {
        const FrameSequence oversized{static_cast<std::size_t>(largest) + 1, {}};
        for (bool large_a : {true, false}) {
            bool rejected = false;
            try {
                (void)compare_traffic(large_a ? oversized : a, large_a ? b : oversized);
            } catch (const std::length_error&) { rejected = true; }
            CHECK(rejected);
        }
    }
}

#ifdef _WIN32
std::size_t peak_working_set()
{
    PROCESS_MEMORY_COUNTERS counters{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)));
    return counters.PeakWorkingSetSize;
}
#endif

void load_case(bool unique)
{
    constexpr std::size_t count = 1'000'000;
    std::vector<CanFrame> frames(count);
    for (std::size_t i = 0; i < count; ++i) {
        frames[i].timestamp = CanTimestamp{static_cast<std::int64_t>(count - i)};
        frames[i].interface_name = "can0";
        frames[i].id_format = extended;
        frames[i].id = unique ? static_cast<std::uint32_t>(i) : 0x123;
    }
    std::size_t reads_a{}, reads_b{};
    const FrameSequence a{count, [&](FrameIndex i) -> const CanFrame& { ++reads_a; return frames.at(i); }};
    const FrameSequence b{count, [&](FrameIndex i) -> const CanFrame& {
        ++reads_b;
        return frames.at(unique ? count - i - 1 : i);
    }};
#ifdef _WIN32
    const auto peak_before = peak_working_set();
#endif
    const auto start = std::chrono::steady_clock::now();
    const auto result = compare_traffic(a, b).value();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(reads_a == count && reads_b == count);
    CHECK(result.groups.size() == (unique ? count : 1));
    CHECK(result.interfaces == std::vector<std::string>{"can0"});
    for (std::size_t i = 0; i < result.groups.size(); ++i) {
        const auto& group = result.groups[i];
        CHECK(group.interface_index == 0 && group.format == extended && group.id == (unique ? i : 0x123));
        CHECK(group.a.count == (unique ? 1 : count) && group.b.count == group.a.count);
        CHECK(group.a.first_frame == i && group.b.first_frame == (unique ? count - i - 1 : 0));
        CHECK(group.count_delta() == 0);
    }
    std::cout << "reads=" << reads_a << "+" << reads_b << " groups=" << result.groups.size()
              << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
#ifdef _WIN32
    std::cout << " peak_working_set_growth_bytes=" << peak_working_set() - peak_before;
#endif
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--load") {
        load_case(false);
        load_case(true);
    } else {
        fixture_cases();
        independent_interfaces();
        cancellation_and_bounds();
    }
}
