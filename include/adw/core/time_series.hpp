#pragma once

#include <adw/core/dbc_decoder.hpp>
#include <adw/core/traffic_analysis.hpp>

namespace adw::core {

struct TimeSeriesSelection {
    std::string interface_name;
    DbcFrameKey message;
    std::string signal_name;
    bool operator==(const TimeSeriesSelection&) const = default;
};

struct TimeSeriesSample {
    std::int64_t timestamp_ns{};
    double physical{};
    FrameIndex frame_index{};
    bool operator==(const TimeSeriesSample&) const = default;
};

struct TimeSeriesGap {
    std::int64_t timestamp_ns{};
    FrameIndex frame_index{};
    std::variant<DbcFrameStatus, DbcSignalStatus> reason;
    bool operator==(const TimeSeriesGap&) const = default;
};

struct TimeSeries {
    std::vector<TimeSeriesSample> samples;
    std::vector<TimeSeriesGap> gaps;
};

enum class TimeSeriesError {
    invalid_source, frame_index_limit, invalid_selection, unknown_message, unknown_signal,
    cancelled, resource_error, decoder_inconsistent
};

using TimeSeriesResult = std::variant<TimeSeries, TimeSeriesError>;

// The sequence must expose the complete source log using its zero-based FrameIndex.
// An accessor's std::out_of_range or std::ios_base::failure maps to invalid_source.
// std::bad_alloc and std::length_error map to resource_error; other exceptions propagate.
// Both lists are ordered by (timestamp_ns, frame_index).
[[nodiscard]] TimeSeriesResult build_time_series(
    const FrameSequence& frames, const DbcProfile& profile, const TimeSeriesSelection& selection,
    std::stop_token stop = {});

} // namespace adw::core
