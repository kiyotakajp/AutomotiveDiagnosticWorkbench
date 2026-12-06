#include <adw/application/time_series.hpp>

#include <utility>

namespace adw::application {

TimeSeriesSnapshotResult build_time_series(std::shared_ptr<const CanLog> log, DbcProfilePtr profile,
                                           std::string_view bound_interface,
                                           core::TimeSeriesSelection selection, std::stop_token stop)
{
    using enum TimeSeriesInputError;
    if (!log) {
        return missing_log;
    }
    if (!profile) {
        return missing_profile;
    }
    if (bound_interface.empty()) {
        return unbound_profile;
    }
    if (bound_interface != selection.interface_name) {
        return interface_mismatch;
    }
    const core::FrameSequence frames{log->size(),
        [source = log.get()](core::FrameIndex index) -> const core::CanFrame& { return source->at(index).frame; }};
    auto result = core::build_time_series(frames, profile->data.loaded.profile, selection, stop);
    if (const auto* error = std::get_if<core::TimeSeriesError>(&result)) {
        return *error;
    }
    return TimeSeriesSnapshot{std::move(log), std::move(profile), std::move(selection),
                              std::get<core::TimeSeries>(std::move(result))};
}

} // namespace adw::application
