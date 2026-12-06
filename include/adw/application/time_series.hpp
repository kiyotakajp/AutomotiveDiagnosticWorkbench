#pragma once

#include <adw/application/dbc_profile_session.hpp>
#include <adw/application/import_session.hpp>
#include <adw/core/time_series.hpp>

#include <array>

namespace adw::application {

struct TimeSeriesSnapshot {
    std::shared_ptr<const CanLog> log;
    DbcProfilePtr profile;
    core::TimeSeriesSelection selection;
    core::TimeSeries series;
    // Offsets into the original sorted samples. Partial blocks use the original data.
    struct Extrema {
        core::FrameIndex minimum, maximum;
        // Present only when every sample in this block is a complete one-point segment.
        std::optional<core::FrameIndex> gap_after_isolated_block;
    };
    static constexpr std::size_t block_size = 128;
    std::vector<Extrema> extrema{};

    // Complete, gap-separated segments. A shape lists exactly the vertices that
    // the one-column renderer would emit. Bit i denotes occurrence in segment i.
    struct FragmentShape {
        std::array<std::uint8_t, 4> vertices{}; // offsets from the representative segment start
        std::uint8_t size{};
        std::uint32_t occurrences{};
    };
    struct FragmentBatch {
        static constexpr unsigned capacity = 32;
        core::FrameIndex first{}, gap_after{};
        std::array<std::uint16_t, capacity> ends{}; // exclusive offsets from first
        unsigned count{};
        std::vector<FragmentShape> shapes;
        [[nodiscard]] core::FrameIndex segmentStart(unsigned segment) const noexcept
        {
            return first + (segment ? ends[segment - 1] : 0);
        }
    };
    std::vector<FragmentBatch> fragments{};

};

enum class TimeSeriesInputError { missing_log, missing_profile, unbound_profile, interface_mismatch };

using TimeSeriesSnapshotResult = std::variant<TimeSeriesSnapshot, TimeSeriesInputError, core::TimeSeriesError>;

// Supply the interface to which the profile was bound in the caller's snapshot.
[[nodiscard]] TimeSeriesSnapshotResult build_time_series(
    std::shared_ptr<const CanLog> log, DbcProfilePtr profile, std::string_view bound_interface,
    core::TimeSeriesSelection selection, std::stop_token stop = {});

} // namespace adw::application
