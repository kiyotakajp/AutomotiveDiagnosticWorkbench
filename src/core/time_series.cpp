#include <adw/core/time_series.hpp>

#include <algorithm>
#include <ios>
#include <limits>
#include <new>
#include <stdexcept>

namespace adw::core {
namespace {

void order_points(auto& points)
{
    const auto key = [](const auto& point) { return std::pair{point.timestamp_ns, point.frame_index}; };
    if (!std::ranges::is_sorted(points, {}, key)) {
        std::ranges::sort(points, {}, key);
    }
}

} // namespace

TimeSeriesResult build_time_series(const FrameSequence& frames, const DbcProfile& profile,
                                   const TimeSeriesSelection& selection, std::stop_token stop)
{
    using enum TimeSeriesError;
    if (frames.size != 0 && !frames.at) {
        return invalid_source;
    }
    if (frames.size > std::numeric_limits<FrameIndex>::max()) {
        return frame_index_limit;
    }
    if (selection.interface_name.empty() || selection.signal_name.empty()) {
        return invalid_selection;
    }
    const auto* message = profile.definition(selection.message);
    if (!message) {
        return unknown_message;
    }
    const auto definition = std::ranges::find(message->signals, selection.signal_name, &DbcSignalDefinition::name);
    if (definition == message->signals.end()) {
        return unknown_signal;
    }
    const auto signal_index = static_cast<std::size_t>(definition - message->signals.begin());

    try {
        TimeSeries series;
        for (std::size_t row = 0; row < frames.size; ++row) {
            if (stop.stop_requested()) {
                return cancelled;
            }
            const auto index = static_cast<FrameIndex>(row);
            const CanFrame* source;
            try {
                source = &frames.at(index);
            } catch (const std::out_of_range&) {
                return invalid_source;
            } catch (const std::ios_base::failure&) {
                return invalid_source;
            }
            const auto& frame = *source;
            if (frame.interface_name != selection.interface_name
                || DbcFrameKey{frame.id_format, frame.id} != selection.message) {
                continue;
            }
            const auto decoded = decode_frame(profile, frame);
            const auto timestamp = frame.timestamp.count();
            if (decoded.status == DbcFrameStatus::resource_error) {
                return resource_error;
            }
            if (decoded.status != DbcFrameStatus::decoded) {
                series.gaps.push_back({timestamp, index, decoded.status});
                continue;
            }
            if (signal_index >= decoded.signals.size() || decoded.signals[signal_index].definition_index != signal_index) {
                return decoder_inconsistent;
            }
            const auto& signal = decoded.signals[signal_index];
            if (signal.status != DbcSignalStatus::decoded) {
                series.gaps.push_back({timestamp, index, signal.status});
                continue;
            }
            if (!signal.physical) {
                return decoder_inconsistent;
            }
            series.samples.push_back({timestamp, *signal.physical, index});
        }

        if (stop.stop_requested()) {
            return cancelled;
        }
        order_points(series.samples);
        if (stop.stop_requested()) {
            return cancelled;
        }
        order_points(series.gaps);
        if (stop.stop_requested()) {
            return cancelled;
        }
        return series;
    } catch (const std::bad_alloc&) {
        return resource_error;
    } catch (const std::length_error&) {
        return resource_error;
    }
}

} // namespace adw::core
