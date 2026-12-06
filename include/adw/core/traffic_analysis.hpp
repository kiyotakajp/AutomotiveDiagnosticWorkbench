#pragma once

#include <adw/core/can_frame.hpp>

#include <functional>
#include <optional>
#include <stop_token>
#include <string_view>
#include <variant>
#include <vector>

namespace adw::core {

using FrameIndex = std::uint32_t;

// Supplies valid Classical CAN frames. The caller keeps them alive and immutable during the call.
struct FrameSequence {
    std::size_t size{};
    std::function<const CanFrame&(FrameIndex)> at;
};

struct TrafficFilter {
    std::string interface_name;
    std::optional<std::uint32_t> id;
    std::optional<CanIdFormat> format;
    std::optional<CanTimestamp> from;
    std::optional<CanTimestamp> through;
    std::vector<std::uint8_t> payload;
};

struct FilterText {
    std::string_view interface_name;
    std::string_view id;
    std::optional<CanIdFormat> format;
    std::string_view from;
    std::string_view through;
    std::string_view payload;
};

enum class FilterError { identifier, start_time, end_time, time_order, payload };
[[nodiscard]] std::variant<TrafficFilter, FilterError> parse_filter(const FilterText& text);

struct ScanControl {
    std::stop_token stop;
    std::function<void(std::size_t)> progress;
};

// A cancelled scan returns nullopt, including when cancellation occurs during finalization.
[[nodiscard]] std::optional<std::vector<FrameIndex>> find_frames(
    const FrameSequence& frames, const TrafficFilter& filter, const ScanControl& control = {});

struct TimeMetrics {
    std::uint64_t min_interval_ns{};
    std::uint64_t max_interval_ns{};
    long double mean_interval_ns{};
    std::optional<long double> frequency_hz;
};

struct TrafficGroup {
    std::uint32_t interface_index{};
    std::uint32_t id{};
    CanIdFormat format{};
    std::uint32_t count{};
    std::uint64_t payload_bytes{};
    std::uint8_t min_payload{};
    std::uint8_t max_payload{};
    CanTimestamp first{};
    CanTimestamp last{};
    std::uint32_t duplicate_timestamps{};
    std::uint32_t backwards_steps{};
    std::uint64_t min_interval_ns{};
    std::uint64_t max_interval_ns{};

    [[nodiscard]] std::optional<TimeMetrics> timing() const noexcept;
};

struct TrafficStatistics {
    std::size_t frame_count{};
    std::vector<std::string> interfaces;
    std::vector<TrafficGroup> groups; // First appearance order.
    std::vector<std::uint32_t> by_count; // Descending count, ties in first appearance order.

    [[nodiscard]] long double share(const TrafficGroup& group) const noexcept;
};

[[nodiscard]] std::optional<TrafficStatistics> summarize_traffic(
    const FrameSequence& frames, const ScanControl& control = {});

struct TrafficObservation {
    std::uint32_t count{};
    std::optional<FrameIndex> first_frame; // Zero-based in this observation's own log.
    bool operator==(const TrafficObservation&) const = default;
};

struct TrafficComparisonGroup {
    std::size_t interface_index{}; // Index in the comparison's shared interface list.
    std::uint32_t id{};
    CanIdFormat format{};
    TrafficObservation a, b;

    [[nodiscard]] std::int64_t count_delta() const noexcept
    {
        return static_cast<std::int64_t>(b.count) - a.count;
    }
};

struct TrafficComparison {
    std::vector<std::string> interfaces;
    std::vector<TrafficComparisonGroup> groups; // First appearance across A, then B.
};

// Progress counts accepted frames across both inputs. Cancellation returns nullopt.
[[nodiscard]] std::optional<TrafficComparison> compare_traffic(
    const FrameSequence& a, const FrameSequence& b, const ScanControl& control = {});

struct ObservedInterval {
    std::uint64_t duration_ns{};
    std::size_t interior_count{};
};

enum class IntervalError { invalid_index, same_frame, different_interface, cancelled, failed };
using IntervalResult = std::variant<ObservedInterval, IntervalError>;

// Both indices address the same full snapshot. File order does not constrain the scan.
[[nodiscard]] IntervalResult measure_interval(const FrameSequence& frames, FrameIndex start, FrameIndex end,
                                              std::stop_token stop = {});

} // namespace adw::core
