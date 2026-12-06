#pragma once

#include <adw/core/time_series.hpp>

namespace adw::core {

enum class ThresholdDirection { rising, falling };

struct ThresholdRule {
    ThresholdDirection direction{};
    double threshold{};
    double hysteresis{};
    std::uint64_t dwell_ns{};
    bool operator==(const ThresholdRule&) const = default;
};

struct ThresholdEvent {
    TimeSeriesSample crossing, confirmation;
    bool operator==(const ThresholdEvent&) const = default;
};

enum class ThresholdError { invalid_rule, invalid_series, cancelled, resource_error };
using ThresholdResult = std::variant<std::vector<ThresholdEvent>, ThresholdError>;

[[nodiscard]] bool valid_threshold_rule(const ThresholdRule& rule) noexcept;
// The two M7a lists are individually ordered by (timestamp_ns, frame_index).
[[nodiscard]] ThresholdResult detect_threshold_events(const TimeSeries& series, const ThresholdRule& rule,
                                                     std::stop_token stop = {});

} // namespace adw::core
