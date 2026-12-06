#include <adw/core/threshold_events.hpp>

#include <cmath>
#include <stdexcept>

namespace adw::core {
namespace {

// Compare the exact distance to h even when a rounded difference equals h.
bool arms(double high, double low, double h)
{
    if (high <= low) {
        return false;
    }
    const double distance = high - low;
    if (distance != h) {
        return distance > h;
    }
    // FastTwoSum residual, with the larger magnitude operand first.
    return std::abs(high) >= std::abs(low) ? -low >= distance - high : high >= distance + low;
}

} // namespace

bool valid_threshold_rule(const ThresholdRule& rule) noexcept
{
    return (rule.direction == ThresholdDirection::rising || rule.direction == ThresholdDirection::falling)
        && std::isfinite(rule.threshold) && std::isfinite(rule.hysteresis) && rule.hysteresis >= 0;
}

ThresholdResult detect_threshold_events(const TimeSeries& series, const ThresholdRule& rule, std::stop_token stop)
{
    if (!valid_threshold_rule(rule)) {
        return ThresholdError::invalid_rule;
    }
    const auto key = [](const auto& item) { return std::pair{item.timestamp_ns, item.frame_index}; };
    const bool rising = rule.direction == ThresholdDirection::rising;
    bool armed = false;
    const TimeSeriesSample* crossing = nullptr;
    auto sample = series.samples.begin();
    auto gap = series.gaps.begin();
    std::optional<std::pair<std::int64_t, FrameIndex>> previous;
    std::vector<ThresholdEvent> events;
    try {
        while (sample != series.samples.end() || gap != series.gaps.end()) {
            if (stop.stop_requested()) {
                return ThresholdError::cancelled;
            }
            const bool isGap = sample == series.samples.end() || (gap != series.gaps.end() && key(*gap) < key(*sample));
            const auto current = isGap ? key(*gap) : key(*sample);
            if (previous && current <= *previous) {
                return ThresholdError::invalid_series;
            }
            previous = current;
            if (isGap) {
                ++gap;
                armed = false;
                crossing = nullptr;
                continue;
            }
            const auto& point = *sample++;
            const auto value = point.physical;
            if (!std::isfinite(value)) {
                return ThresholdError::invalid_series;
            }
            if (rising ? value < rule.threshold : value > rule.threshold) {
                crossing = nullptr;
                armed |= rising ? arms(rule.threshold, value, rule.hysteresis) : arms(value, rule.threshold, rule.hysteresis);
            } else {
                if (armed) {
                    crossing = &point;
                    armed = false;
                }
                // In chronological order unsigned subtraction is the exact elapsed
                // duration, including INT64_MIN to INT64_MAX.
                if (crossing && std::uint64_t(point.timestamp_ns) - std::uint64_t(crossing->timestamp_ns) >= rule.dwell_ns) {
                    events.push_back({*crossing, point});
                    crossing = nullptr;
                }
            }
        }
    } catch (const std::bad_alloc&) {
        return ThresholdError::resource_error;
    } catch (const std::length_error&) {
        return ThresholdError::resource_error;
    }
    if (stop.stop_requested()) {
        return ThresholdError::cancelled;
    }
    return events;
}

} // namespace adw::core
