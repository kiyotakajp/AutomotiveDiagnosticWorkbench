#include <adw/core/traffic_analysis.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace adw::core {
namespace {

constexpr std::string_view whitespace = " \t\r\n";
constexpr std::uint64_t nanos_per_second = 1'000'000'000;
constexpr std::size_t progress_batch = 4096;
constexpr std::uint32_t standard_max = 0x7FF;
constexpr std::uint32_t extended_max = 0x1FFFFFFF;

std::string_view trim(std::string_view input)
{
    const auto first = input.find_first_not_of(whitespace);
    return first == input.npos ? std::string_view{} : input.substr(first, input.find_last_not_of(whitespace) - first + 1);
}

template<typename UInt>
bool read_unsigned(std::string_view text, UInt& value, int base)
{
    if (text.empty()) {
        return false;
    }
    const auto end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value, base);
    return error == std::errc{} && next == end;
}

std::optional<CanTimestamp> read_time(std::string_view text)
{
    const bool negative = text.starts_with('-');
    if (negative) {
        text.remove_prefix(1);
    }
    const auto dot = text.find('.');
    const auto fractional = dot == text.npos ? std::string_view{} : text.substr(dot + 1);
    std::uint64_t seconds{}, nanos{};
    if (!read_unsigned(text.substr(0, dot), seconds, 10)
        || (dot != text.npos && (fractional.size() > 9 || !read_unsigned(fractional, nanos, 10)))) {
        return std::nullopt;
    }
    for (auto digits = fractional.size(); digits < 9; ++digits) {
        nanos *= 10;
    }
    constexpr auto max = static_cast<std::uint64_t>(CanTimestamp::max().count());
    const auto limit = max + static_cast<std::uint64_t>(negative);
    if (seconds > (limit - nanos) / nanos_per_second) {
        return std::nullopt;
    }
    const auto magnitude = seconds * nanos_per_second + nanos;
    if (magnitude > max) {
        return CanTimestamp::min();
    }
    const auto signed_magnitude = static_cast<std::int64_t>(magnitude);
    return CanTimestamp(negative ? -signed_magnitude : signed_magnitude);
}

bool read_payload(std::string_view text, std::vector<std::uint8_t>& payload)
{
    while (!text.empty()) {
        const auto token = text.substr(0, text.find_first_of(whitespace));
        if (token.size() % 2 != 0 || token.size() / 2 > classical_can_max_payload - payload.size()) {
            return false;
        }
        for (std::size_t offset = 0; offset < token.size(); offset += 2) {
            unsigned byte{};
            if (!read_unsigned(token.substr(offset, 2), byte, 16)) {
                return false;
            }
            payload.push_back(static_cast<std::uint8_t>(byte));
        }
        text = trim(text.substr(token.size()));
    }
    return true;
}

bool matches(const CanFrame& frame, const TrafficFilter& filter)
{
    if ((!filter.interface_name.empty() && frame.interface_name != filter.interface_name)
        || (filter.id && frame.id != *filter.id)
        || (filter.format && frame.id_format != *filter.format)
        || (filter.from && frame.timestamp < *filter.from)
        || (filter.through && frame.timestamp > *filter.through)) {
        return false;
    }
    if (filter.payload.empty()) {
        return true;
    }
    const auto payload = std::span(frame.payload).first(std::min(frame.payload_size, frame.payload.size()));
    return std::search(payload.begin(), payload.end(), filter.payload.begin(), filter.payload.end()) != payload.end();
}

bool checkpoint(std::size_t scanned, const ScanControl& control)
{
    if (scanned % progress_batch == 0 && control.progress) {
        control.progress(scanned);
    }
    return control.stop.stop_requested();
}

void check_size(std::size_t size)
{
    if (size > std::numeric_limits<FrameIndex>::max()) {
        throw std::length_error("CAN log exceeds the analysis index range");
    }
}

std::uint64_t distance(CanTimestamp from, CanTimestamp through)
{
    // For through >= from, unsigned subtraction also covers the full signed time range.
    return static_cast<std::uint64_t>(through.count()) - static_cast<std::uint64_t>(from.count());
}

std::uint64_t key(std::uint64_t interface_index, const CanFrame& frame)
{
    return (interface_index << 30)
        | (static_cast<std::uint64_t>(frame.id_format == CanIdFormat::extended) << 29) | frame.id;
}

void accumulate(TrafficGroup& group, const CanFrame& frame)
{
    const auto bytes = static_cast<std::uint8_t>(std::min(frame.payload_size, frame.payload.size()));
    if (group.count == 0) {
        group.first = frame.timestamp;
        group.min_payload = bytes;
        group.min_interval_ns = std::numeric_limits<std::uint64_t>::max();
    } else if (frame.timestamp < group.last) {
        ++group.backwards_steps;
    } else {
        const auto interval = distance(group.last, frame.timestamp);
        group.min_interval_ns = std::min(group.min_interval_ns, interval);
        group.max_interval_ns = std::max(group.max_interval_ns, interval);
        group.duplicate_timestamps += interval == 0;
    }
    ++group.count;
    group.last = frame.timestamp;
    group.payload_bytes += bytes;
    group.min_payload = std::min(group.min_payload, bytes);
    group.max_payload = std::max(group.max_payload, bytes);
}

struct Cancelled {};

template<typename Range, typename Compare>
void sort_with_stop(Range& values, Compare compare, const ScanControl& control)
{
    std::size_t comparisons{};
    std::sort(values.begin(), values.end(), [&](const auto& lhs, const auto& rhs) {
        if (++comparisons % progress_batch == 0 && control.stop.stop_requested()) {
            throw Cancelled{};
        }
        return compare(lhs, rhs);
    });
}

} // namespace

std::variant<TrafficFilter, FilterError> parse_filter(const FilterText& text)
{
    TrafficFilter filter;
    filter.interface_name = trim(text.interface_name);
    filter.format = text.format;
    if (auto id = trim(text.id); !id.empty()) {
        if (id.starts_with("0x") || id.starts_with("0X")) {
            id.remove_prefix(2);
        }
        std::uint32_t value{};
        const auto limit = text.format == CanIdFormat::standard ? standard_max : extended_max;
        if (!read_unsigned(id, value, 16) || value > limit) {
            return FilterError::identifier;
        }
        filter.id = value;
    }
    if (const auto from = trim(text.from); !from.empty()) {
        filter.from = read_time(from);
        if (!filter.from) {
            return FilterError::start_time;
        }
    }
    if (const auto through = trim(text.through); !through.empty()) {
        filter.through = read_time(through);
        if (!filter.through) {
            return FilterError::end_time;
        }
    }
    if (filter.from && filter.through && *filter.from > *filter.through) {
        return FilterError::time_order;
    }
    if (!read_payload(trim(text.payload), filter.payload)) {
        return FilterError::payload;
    }
    return filter;
}

std::optional<std::vector<FrameIndex>> find_frames(
    const FrameSequence& frames, const TrafficFilter& filter, const ScanControl& control)
{
    check_size(frames.size);
    std::vector<FrameIndex> result;
    for (std::size_t row = 0; row < frames.size; ++row) {
        if (checkpoint(row, control)) {
            return std::nullopt;
        }
        const auto index = static_cast<FrameIndex>(row);
        if (matches(frames.at(index), filter)) {
            result.push_back(index);
        }
    }
    if (control.progress) {
        control.progress(frames.size);
    }
    if (control.stop.stop_requested()) {
        return std::nullopt;
    }
    return result;
}

std::optional<TimeMetrics> TrafficGroup::timing() const noexcept
{
    if (count < 2 || backwards_steps != 0) {
        return std::nullopt;
    }
    const auto elapsed = distance(first, last);
    TimeMetrics result{min_interval_ns, max_interval_ns, static_cast<long double>(elapsed) / (count - 1), {}};
    if (elapsed > 0) {
        result.frequency_hz = static_cast<long double>(count - 1) * nanos_per_second / elapsed;
    }
    return result;
}

long double TrafficStatistics::share(const TrafficGroup& group) const noexcept
{
    return frame_count == 0 ? 0 : static_cast<long double>(group.count) / frame_count;
}

std::optional<TrafficStatistics> summarize_traffic(const FrameSequence& frames, const ScanControl& control)
{
    check_size(frames.size);
    TrafficStatistics result;
    result.frame_count = frames.size;
    std::unordered_map<std::string_view, std::uint32_t> interfaces;
    std::unordered_map<std::uint64_t, std::uint32_t> groups;
    bool backwards{};
    for (std::size_t row = 0; row < frames.size; ++row) {
        if (checkpoint(row, control)) {
            return std::nullopt;
        }
        const auto& frame = frames.at(static_cast<FrameIndex>(row));
        const auto [iface, new_interface] = interfaces.try_emplace(frame.interface_name,
            static_cast<std::uint32_t>(result.interfaces.size()));
        if (new_interface) {
            result.interfaces.push_back(frame.interface_name);
        }
        const auto [group, new_group] = groups.try_emplace(key(iface->second, frame),
            static_cast<std::uint32_t>(result.groups.size()));
        if (new_group) {
            result.groups.push_back({iface->second, frame.id, frame.id_format});
        }
        auto& stats = result.groups[group->second];
        accumulate(stats, frame);
        backwards |= stats.backwards_steps != 0;
    }
    if (control.progress) {
        control.progress(frames.size);
    }
    try {
        if (backwards) {
            // Equal adjacent times suffice for monotonic groups. Count all recurrences in the others.
            std::vector<std::pair<std::uint32_t, CanTimestamp>> times;
            for (auto& group : result.groups) {
                if (group.backwards_steps != 0) {
                    group.duplicate_timestamps = 0;
                }
            }
            for (std::size_t row = 0; row < frames.size; ++row) {
                if (control.stop.stop_requested()) {
                    return std::nullopt;
                }
                const auto& frame = frames.at(static_cast<FrameIndex>(row));
                const auto group = groups.at(key(interfaces.at(frame.interface_name), frame));
                if (result.groups[group].backwards_steps != 0) {
                    times.emplace_back(group, frame.timestamp);
                }
            }
            sort_with_stop(times, std::less<>{}, control);
            for (std::size_t i = 1; i < times.size(); ++i) {
                if (times[i] == times[i - 1]) {
                    ++result.groups[times[i].first].duplicate_timestamps;
                }
            }
        }
        result.by_count.resize(result.groups.size());
        std::iota(result.by_count.begin(), result.by_count.end(), std::uint32_t{});
        if (control.stop.stop_requested()) {
            return std::nullopt;
        }
        sort_with_stop(result.by_count, [&result](std::uint32_t lhs, std::uint32_t rhs) {
            const auto a = result.groups[lhs].count;
            const auto b = result.groups[rhs].count;
            return a == b ? lhs < rhs : a > b;
        }, control);
    } catch (const Cancelled&) {
        return std::nullopt;
    }
    if (control.stop.stop_requested()) {
        return std::nullopt;
    }
    return result;
}

std::optional<TrafficComparison> compare_traffic(
    const FrameSequence& a, const FrameSequence& b, const ScanControl& control)
{
    check_size(a.size);
    check_size(b.size);
    if (a.size > std::numeric_limits<std::size_t>::max() - b.size) {
        throw std::length_error("Combined CAN logs exceed the progress counter range");
    }

    TrafficComparison result;
    std::size_t scanned{};
    {
        // These views refer to immutable input frames. Only owned names leave this scope.
        std::unordered_map<std::string_view, std::size_t> interfaces;
        std::unordered_map<std::uint64_t, std::size_t> groups;
        const auto scan = [&](const FrameSequence& frames, bool side_a) {
            for (std::size_t row = 0; row < frames.size; ++row, ++scanned) {
                if (checkpoint(scanned, control)) return false;
                const auto index = static_cast<FrameIndex>(row);
                const auto& frame = frames.at(index);
                const auto [iface, new_interface] = interfaces.try_emplace(frame.interface_name, result.interfaces.size());
                if (new_interface) result.interfaces.push_back(frame.interface_name);

                const auto [it, new_group] = groups.try_emplace(key(iface->second, frame), result.groups.size());
                if (new_group) result.groups.push_back({iface->second, frame.id, frame.id_format, {}, {}});
                auto& group = result.groups[it->second];
                auto& observation = side_a ? group.a : group.b;
                if (observation.count == 0) observation.first_frame = index;
                ++observation.count;
            }
            return true;
        };
        if (!scan(a, true) || !scan(b, false)) return std::nullopt;
    }
    if (control.progress) control.progress(scanned);
    if (control.stop.stop_requested()) return std::nullopt;
    return result;
}

IntervalResult measure_interval(const FrameSequence& frames, FrameIndex start, FrameIndex end, std::stop_token stop)
{
    check_size(frames.size);
    if (stop.stop_requested()) return IntervalError::cancelled;
    if (start >= frames.size || end >= frames.size) return IntervalError::invalid_index;
    if (start == end) return IntervalError::same_frame;
    const auto& a = frames.at(start);
    const auto& b = frames.at(end);
    if (a.interface_name != b.interface_name) return IntervalError::different_interface;

    const auto [early, late] = std::minmax(a.timestamp, b.timestamp);
    ObservedInterval result{distance(early, late), 0};
    if (early != late) {
        for (FrameIndex index = 0; index < frames.size; ++index) {
            if (stop.stop_requested()) return IntervalError::cancelled;
            const auto& frame = frames.at(index);
            if (early < frame.timestamp && frame.timestamp < late && frame.interface_name == a.interface_name)
                ++result.interior_count;
        }
    }
    if (stop.stop_requested()) return IntervalError::cancelled;
    return result;
}

} // namespace adw::core
