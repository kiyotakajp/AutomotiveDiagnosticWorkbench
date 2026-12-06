#include <adw/application/time_series_session.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <stdexcept>
#include <thread>

namespace adw::application {

namespace {

// Include both block boundaries: joining a neighbour would make an endpoint a line vertex.
std::optional<core::FrameIndex> gap_after_singletons(const core::TimeSeries& series,
                                                     std::size_t first, std::size_t end)
{
    if (series.gaps.empty()) {
        return {};
    }
    const auto key = [](const auto& point) { return std::pair{point.timestamp_ns, point.frame_index}; };
    auto gap = std::ranges::lower_bound(series.gaps, key(series.samples[first]), {}, key);
    if (first && (gap == series.gaps.begin() || key(*(gap - 1)) < key(series.samples[first - 1]))) {
        return {};
    }
    for (auto row = first; row < end; ++row) {
        while (gap != series.gaps.end() && key(*gap) < key(series.samples[row])) {
            ++gap;
        }
        if (row + 1 < series.samples.size()
            && (gap == series.gaps.end() || key(series.samples[row + 1]) < key(*gap))) {
            return {};
        }
    }
    return static_cast<core::FrameIndex>(gap - series.gaps.begin());
}

using FragmentBatch = TimeSeriesSnapshot::FragmentBatch;
using FragmentShape = TimeSeriesSnapshot::FragmentShape;

// Reproduce the single-column bucket: first/first-min/first-max/last, in
// source order. Distinct samples with equal values still supply distinct vertices.
FragmentShape segment_shape(const std::vector<core::TimeSeriesSample>& samples,
                            core::FrameIndex first, core::FrameIndex end)
{
    auto low = first, high = first;
    for (auto i = first + 1; i < end; ++i) {
        if (samples[i].physical < samples[low].physical) {
            low = i;
        }
        if (samples[i].physical > samples[high].physical) {
            high = i;
        }
    }
    std::array indices{first, low, high, end - 1};
    std::ranges::sort(indices);
    FragmentShape shape;
    const auto uniqueEnd = std::ranges::unique(indices).begin();
    for (const auto i : std::ranges::subrange(indices.begin(), uniqueEnd)) {
        shape.vertices[shape.size++] = static_cast<std::uint8_t>(i - first);
    }
    return shape;
}

void add_segment(FragmentBatch& batch, const std::vector<core::TimeSeriesSample>& samples,
                 core::FrameIndex first, core::FrameIndex end)
{
    if (batch.count == 0) {
        batch.first = first;
    }
    auto shape = segment_shape(samples, first, end);
    const auto same = [&](const FragmentShape& other) {
        if (other.size != shape.size) {
            return false;
        }
        const auto otherFirst = batch.segmentStart(std::countr_zero(other.occurrences));
        for (unsigned j = 0; j < shape.size; ++j) {
            if (samples[otherFirst + other.vertices[j]].physical != samples[first + shape.vertices[j]].physical) {
                return false;
            }
        }
        return true;
    };
    auto existing = std::ranges::find_if(batch.shapes, same);
    if (existing == batch.shapes.end()) {
        batch.shapes.push_back(shape);
        existing = batch.shapes.end() - 1;
    }
    existing->occurrences |= std::uint32_t{1} << batch.count;
    batch.ends[batch.count++] = static_cast<std::uint16_t>(end - batch.first);
}

// Partition on actual diagnostic gaps in (timestamp, FrameIndex) order.
// Independent of view size and DPI. Long lines retain their extrema blocks.
void index_fragments(TimeSeriesSnapshot& snapshot, std::stop_token stop)
{
    const auto& [samples, gaps] = snapshot.series;
    if (gaps.size() < FragmentBatch::capacity || std::ranges::all_of(snapshot.extrema, [](const auto& block) {
            return block.gap_after_isolated_block.has_value();
        })) {
        return;
    }
    const auto key = [](const auto& item) { return std::pair{item.timestamp_ns, item.frame_index}; };
    FragmentBatch batch;
    const auto finish = [&] {
        // All-singleton batches already have their own renderer.
        if (batch.count > 1 && batch.ends[batch.count - 1] > batch.count) {
            snapshot.fragments.push_back(std::move(batch));
        }
        batch = {};
    };
    auto gap = gaps.begin();
    for (core::FrameIndex first = 0; first < samples.size();) {
        if (stop.stop_requested()) {
            return;
        }
        if (gap != gaps.end() && key(*gap) < key(samples[first])) {
            ++gap;
            if (gap != gaps.end() && key(*gap) < key(samples[first])) {
                gap = std::ranges::lower_bound(gap, gaps.end(), key(samples[first]), {}, key);
            }
        }
        auto end = first + 1;
        const auto limit = std::min<std::size_t>(samples.size(), first + TimeSeriesSnapshot::block_size);
        while (end < limit && (gap == gaps.end() || key(samples[end]) < key(*gap))) {
            ++end;
        }
        if (end - first == TimeSeriesSnapshot::block_size) {
            finish();
            const auto next = gap == gaps.end() ? samples.end() :
                std::ranges::lower_bound(samples.begin() + end, samples.end(), key(*gap), {}, key);
            end = static_cast<core::FrameIndex>(next - samples.begin());
        } else {
            add_segment(batch, samples, first, end);
            batch.gap_after = static_cast<core::FrameIndex>(gap - gaps.begin());
            if (batch.count == FragmentBatch::capacity) {
                finish();
            }
        }
        first = end;
    }
    finish();
}

} // namespace

struct TimeSeriesSession::Job {
    explicit Job(Pending request) : input(std::move(request)) {}

    void run(const Builder& builder)
    {
        using enum core::TimeSeriesError;
        try {
            result = builder(input.request, stop.get_token());
            if (auto* snapshot = std::get_if<TimeSeriesSnapshot>(&result);
                snapshot && (snapshot->log != input.request.log || snapshot->profile != input.request.profile
                             || snapshot->selection != input.request.selection)) {
                result = decoder_inconsistent;
            } else if (snapshot) {
                const auto& samples = snapshot->series.samples;
                constexpr auto stride = TimeSeriesSnapshot::block_size;
                snapshot->extrema.reserve(samples.size() / stride);
                for (std::size_t first = 0; first + stride <= samples.size(); first += stride) {
                    if (stop.stop_requested()) {
                        break;
                    }
                    const auto begin = samples.begin() + first;
                    const auto [low, high] = std::ranges::minmax_element(begin, begin + stride, {},
                                                                         &core::TimeSeriesSample::physical);
                    snapshot->extrema.push_back({static_cast<core::FrameIndex>(low - samples.begin()),
                                                 static_cast<core::FrameIndex>(high - samples.begin()),
                                                 gap_after_singletons(snapshot->series, first, first + stride)});
                }
                if (!stop.stop_requested()) {
                    index_fragments(*snapshot, stop.get_token());
                }
                if (stop.stop_requested()) {
                    result = cancelled;
                }
            }
        } catch (const std::bad_alloc&) {
            result = resource_error;
        } catch (const std::length_error&) {
            result = resource_error;
        } catch (...) {
            result = invalid_source;
        }
        done.store(true, std::memory_order_release);
    }

    Pending input;
    std::stop_source stop;
    TimeSeriesSnapshotResult result{core::TimeSeriesError::cancelled};
    std::atomic<bool> done{};
};

TimeSeriesSession::TimeSeriesSession(Builder builder)
    : builder_(builder ? std::move(builder) : Builder{[](const auto& input, std::stop_token stop) {
        return build_time_series(input.log, input.profile, input.bound_interface, input.selection, stop);
    }})
{
}

TimeSeriesSession::~TimeSeriesSession()
{
    invalidate();
}

TimeSeriesId TimeSeriesSession::submit(TimeSeriesRequest request)
{
    ready_.reset();
    cancelling_ = false;
    Pending input{++current_, std::move(request)};
    if (worker_) {
        worker_->stop.request_stop();
        pending_ = std::move(input);
    } else {
        launch(std::move(input));
    }
    return current_;
}

void TimeSeriesSession::cancel()
{
    constexpr auto cancelled = core::TimeSeriesError::cancelled;
    if (pending_ || ready_) {
        pending_.reset();
        ready_ = TimeSeriesOutcome{current_, cancelled};
    } else if (worker_ && worker_->input.id == current_) {
        cancelling_ = true;
        worker_->stop.request_stop();
    }
}

void TimeSeriesSession::invalidate()
{
    ++current_;
    pending_.reset();
    ready_.reset();
    cancelling_ = false;
    if (worker_) {
        worker_->stop.request_stop();
    }
}

void TimeSeriesSession::launch(Pending pending)
{
    const auto id = pending.id;
    try {
        auto job = std::make_shared<Job>(std::move(pending));
        // The worker owns only its request, result and builder. No owner
        // thread needs to join while decoding or sorting is still in progress.
        std::thread([job, builder = builder_] { job->run(builder); }).detach();
        worker_ = std::move(job);
    } catch (...) {
        ready_ = TimeSeriesOutcome{id, core::TimeSeriesError::resource_error};
    }
}

std::optional<TimeSeriesOutcome> TimeSeriesSession::poll()
{
    if (worker_ && worker_->done.load(std::memory_order_acquire)) {
        auto job = std::exchange(worker_, {});
        if (job->input.id == current_) {
            ready_ = TimeSeriesOutcome{current_, cancelling_ ? TimeSeriesSnapshotResult{core::TimeSeriesError::cancelled}
                                                              : std::move(job->result)};
        }
        if (auto pending = std::exchange(pending_, {})) {
            launch(std::move(*pending));
        }
    }
    return std::exchange(ready_, {});
}

} // namespace adw::application
