#include "desktop_language.hpp"
#include "signal_plot_view.hpp"
#include "frame_display.hpp"

#include <QApplication>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QToolTip>
#include <QWheelEvent>

#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <ranges>
#include <span>

namespace adw::desktop {
namespace {

constexpr int plotTop = 9;
constexpr int tickPadding = 2;
constexpr int captionPadding = 1;
constexpr int bottomPadding = 2;

constexpr std::uint64_t sign_bit = std::uint64_t{1} << 63;

std::uint64_t time_key(std::int64_t timestamp)
{
    return static_cast<std::uint64_t>(timestamp) ^ sign_bit;
}

std::int64_t timestamp(std::uint64_t key)
{
    return std::bit_cast<std::int64_t>(key ^ sign_bit);
}

std::uint64_t part(std::uint64_t span, double fraction)
{
    const auto offset = span * static_cast<long double>(std::clamp(fraction, 0., 1.));
    return offset >= span ? span : static_cast<std::uint64_t>(offset);
}

auto source_key(const auto& item)
{
    return std::pair{item.timestamp_ns, item.frame_index};
}

auto at_time(const auto& items, std::uint64_t time)
{
    return std::ranges::lower_bound(items, timestamp(time), {}, &std::ranges::range_value_t<decltype(items)>::timestamp_ns);
}

auto after_time(const auto& items, std::uint64_t time)
{
    return std::ranges::upper_bound(items, timestamp(time), {}, &std::ranges::range_value_t<decltype(items)>::timestamp_ns);
}

double portion(std::uint64_t offset, std::uint64_t span)
{
    return static_cast<double>(offset) / static_cast<double>(span);
}

double axis_fraction(double value, double low, double high)
{
    // Halving avoids overflow for axes spanning large values of opposite sign.
    const auto span = high - low;
    return std::isfinite(span) ? (value - low) / span : (value / 2 - low / 2) / (high / 2 - low / 2);
}

} // namespace

QString gapDescription(const core::TimeSeriesGap& gap)
{
    if (const auto* frame = std::get_if<core::DbcFrameStatus>(&gap.reason)) {
        using enum core::DbcFrameStatus;
        switch (*frame) {
        case short_payload: return SignalPlotView::tr("Short payload");
        case length_mismatch: return SignalPlotView::tr("Payload length mismatch");
        case unsupported_message: return SignalPlotView::tr("Unsupported message");
        case unknown_id: return SignalPlotView::tr("Unknown CAN ID");
        case resource_error: return SignalPlotView::tr("Insufficient memory");
        case decoded:
        case invalid_frame: return SignalPlotView::tr("Invalid CAN frame");
        }
    } else {
        using enum core::DbcSignalStatus;
        switch (std::get<core::DbcSignalStatus>(gap.reason)) {
        case value_label: return SignalPlotView::tr("DBC value label");
        case unsupported: return SignalPlotView::tr("Unsupported signal");
        case physical_overflow: return SignalPlotView::tr("Physical value overflow");
        case decoded: break;
        }
    }
    return SignalPlotView::tr("Unavailable numeric value");
}

SignalPlotView::SignalPlotView(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("signalPlotView"));
    setAccessibleName(tr("Signal plot"));
    bindLanguage(this, [this] {
        setAccessibleDescription(tr("Left and right select points. Shift and arrows pan. Use the wheel to zoom."));
        updateAxisMetrics();
    });
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
}

void SignalPlotView::setSeries(const application::TimeSeriesSnapshot* snapshot, QString unit)
{
    scalePeers_.clear();
    snapshot_ = snapshot;
    unit_ = std::move(unit);
    selection_.reset();
    pressing_ = dragging_ = false;
    extent_ = {0, 1};
    if (snapshot_) {
        const auto& [samples, gaps] = snapshot_->series;
        if (!samples.empty() || !gaps.empty()) {
            const auto first = samples.empty() ? gaps.front().timestamp_ns : samples.front().timestamp_ns;
            const auto last = samples.empty() ? gaps.back().timestamp_ns : samples.back().timestamp_ns;
            extent_ = {time_key(gaps.empty() ? first : std::min(first, gaps.front().timestamp_ns)),
                       time_key(gaps.empty() ? last : std::max(last, gaps.back().timestamp_ns))};
            if (extent_.first == extent_.last) {
                if (extent_.first > 0) {
                    --extent_.first;
                }
                if (extent_.last < std::numeric_limits<std::uint64_t>::max()) {
                    ++extent_.last;
                }
            }
        }
    }
    data_extent_ = extent_;
    view_ = extent_;
    invalidate();
}

void SignalPlotView::updateAxisMetrics()
{
    const auto metrics = fontMetrics();
    tickHeight_ = metrics.height();
    captionHeight_ = metrics.size(Qt::TextSingleLine, tr("Relative time (s)")).height();
    // Even a compact lane needs room for its data and the two full text rows.
    setMinimumHeight(std::max(95, plotTop + tickHeight_ + axisFooterHeight()));
    invalidate();
}

int SignalPlotView::axisFooterHeight() const
{
    return tickPadding + tickHeight_ + captionPadding + captionHeight_ + bottomPadding;
}

QRectF SignalPlotView::plotRect() const
{
    return QRectF(rect()).adjusted(77, plotTop, -15, -axisFooterHeight());
}

SignalPlotView::Key SignalPlotView::key(Selection item) const
{
    return item.gap ? source_key(snapshot_->series.gaps[item.row]) : source_key(snapshot_->series.samples[item.row]);
}

core::FrameIndex SignalPlotView::sourceIndex(Selection item) const
{
    return key(item).second;
}

void SignalPlotView::selectFrame(core::FrameIndex index)
{
    clearSelection();
    if (!snapshot_ || index >= snapshot_->log->size()) {
        return;
    }
    const auto when = snapshot_->log->at(index).frame.timestamp.count();
    const auto find = [&](const auto& list, bool gap) {
        const auto found = std::ranges::lower_bound(list, Key{when, index}, {}, [](const auto& item) {
            return source_key(item);
        });
        if (found != list.end() && source_key(*found) == Key{when, index}) {
            selection_ = Selection{gap, static_cast<std::size_t>(found - list.begin())};
        }
    };
    find(snapshot_->series.samples, false);
    if (!selection_) {
        find(snapshot_->series.gaps, true);
    }
    if (selection_) {
        const auto position = time_key(when);
        if (position < view_.first || position > view_.last) {
            const auto span = view_.last - view_.first;
            place(position - std::min(position, span / 2), span);
        }
        update();
    }
}

void SignalPlotView::clearSelection()
{
    selection_.reset();
    update();
}

void SignalPlotView::place(std::uint64_t first, std::uint64_t span)
{
    first = std::clamp(first, extent_.first, extent_.last - span);
    if (view_.first != first || view_.last != first + span) {
        view_ = {first, first + span};
        invalidate();
        Q_EMIT viewportChanged();
    }
}

void SignalPlotView::setScalePeers(std::vector<const application::TimeSeriesSnapshot*> peers)
{
    scalePeers_ = std::move(peers);
    invalidate();
}

void SignalPlotView::setTimeline(Interval extent, Interval window)
{
    extent_ = extent;
    if (view_ != window) {
        view_ = window;
        invalidate();
    }
}

void SignalPlotView::fit()
{
    view_ = extent_;
    invalidate();
    Q_EMIT viewportChanged();
}

void SignalPlotView::zoom(bool in)
{
    zoomAt(in, .5);
}

void SignalPlotView::zoomAt(bool in, double fraction)
{
    if (!snapshot_) {
        return;
    }
    const auto full = extent_.last - extent_.first;
    const auto old = view_.last - view_.first;
    const auto span = in ? std::max(std::uint64_t{1}, part(old, .75)) : old + std::min(std::max(old / 3, std::uint64_t{1}), full - old);
    const auto anchor = view_.first + part(old, fraction);
    place(anchor - std::min(anchor, part(span, fraction)), span);
}

void SignalPlotView::pan(Interval initial, double fraction)
{
    const auto span = initial.last - initial.first;
    const auto distance = part(span, std::abs(fraction));
    const auto first = fraction < 0 ? initial.first - std::min(initial.first, distance)
        : initial.first + std::min(extent_.last - initial.first, distance);
    place(first, span);
}

void SignalPlotView::invalidate()
{
    cache_ = {};
    update();
}

QPointF SignalPlotView::position(Selection item) const
{
    const auto plot = plotRect();
    const auto time = time_key(key(item).first);
    const auto x = plot.left() + portion(time - view_.first, view_.last - view_.first) * plot.width();
    if (item.gap) {
        return {x, plot.bottom() - 5};
    }
    const auto y = axis_fraction(snapshot_->series.samples[item.row].physical, low_, high_);
    return {x, plot.bottom() - y * plot.height()};
}

void SignalPlotView::rebuild(QRectF plot)
{
    const auto dpr = devicePixelRatioF();
    const QSize pixels = (QSizeF(size()) * dpr).toSize();
    // At most one 32 MiB ARGB-sized raster per visible lane, including high DPI.
    constexpr qint64 maxPixels = 8 * 1024 * 1024;
    if (qint64(pixels.width()) * pixels.height() > maxPixels) {
        cache_ = {};
        return;
    }
    cache_ = QImage(pixels, QImage::Format_RGB32);
    if (cache_.isNull()) {
        return;
    }
    cache_.setDevicePixelRatio(dpr);
    cache_.fill(palette().color(QPalette::Base));
    QPainter painter(&cache_);
    painter.setFont(font());
    painter.setPen(palette().color(QPalette::Text));
    painter.drawRect(plot);
    if (!snapshot_ || (snapshot_->series.samples.empty() && snapshot_->series.gaps.empty())) {
        return;
    }
    const auto& [samples, gaps] = snapshot_->series;
    auto begin = at_time(samples, view_.first);
    auto end = after_time(samples, view_.last);
    if (begin != samples.begin()) {
        --begin;
    }
    if (end != samples.end()) {
        ++end;
    }
    // All lanes with the same physical unit use the same bounds in this time window.
    low_ = std::numeric_limits<double>::infinity();
    high_ = -low_;
    const auto include = [&](const application::TimeSeriesSnapshot& series, auto it, auto last) {
        constexpr auto stride = application::TimeSeriesSnapshot::block_size;
        while (it != last) {
            const auto index = static_cast<std::size_t>(it - series.series.samples.begin());
            if (index % stride == 0 && index / stride < series.extrema.size() && last - it >= int(stride)) {
                const auto block = series.extrema[index / stride];
                low_ = std::min(low_, series.series.samples[block.minimum].physical);
                high_ = std::max(high_, series.series.samples[block.maximum].physical);
                it += stride;
            } else {
                low_ = std::min(low_, it->physical);
                high_ = std::max(high_, it->physical);
                ++it;
            }
        }
    };
    include(*snapshot_, begin, end);
    for (auto* peer : scalePeers_) {
        const auto& values = peer->series.samples;
        auto left = at_time(values, view_.first);
        auto right = after_time(values, view_.last);
        include(*peer, left == values.begin() ? left : left - 1, right == values.end() ? right : right + 1);
    }
    if (low_ > high_) {
        low_ = 0;
        high_ = 1;
    } else if (low_ == high_) {
        const auto margin = std::max(std::abs(low_) * .03, .1);
        low_ = std::max(-std::numeric_limits<double>::max(), low_ - margin);
        high_ = std::min(std::numeric_limits<double>::max(), high_ + margin);
    }

    const auto level = [&](double value) { return plot.bottom() - axis_fraction(value, low_, high_) * plot.height(); };
    const auto x = [&](std::uint64_t when) {
        return plot.left() + portion(when - view_.first, view_.last - view_.first) * plot.width();
    };
    const auto origin = snapshot_->log->at(0).frame.timestamp;
    for (int i = 0; i <= 2; ++i) {
        const double fraction = i / 2.;
        const auto time = core::CanTimestamp(timestamp(view_.first + part(view_.last - view_.first, fraction)));
        const auto label = display_relative_timestamp(time, origin);
        const auto alignment = i == 0 ? Qt::AlignLeft : i == 2 ? Qt::AlignRight : Qt::AlignHCenter;
        const auto width = plot.width() / 3;
        if (i != 1 || plot.width() > 420) {
            painter.drawText(QRectF(plot.left() + i * width, plot.bottom() + tickPadding, width, tickHeight_),
                             alignment, label);
        }
        // On a short lane keep only the vertical labels that can occupy separate rows.
        if ((i == 1 && plot.height() < 3 * tickHeight_) || (i == 2 && plot.height() < 2 * tickHeight_)) {
            continue;
        }
        auto physical = QString::number(std::lerp(high_, low_, fraction), 'g', 6);
        if (i == 0 && !unit_.isEmpty()) {
            physical += QStringLiteral(" ") + unit_;
        }
        painter.drawText(QRectF(2, plot.top() + fraction * (plot.height() - tickHeight_),
                                plot.left() - 6, tickHeight_), Qt::AlignRight,
                         fontMetrics().elidedText(physical, Qt::ElideRight, static_cast<int>(plot.left() - 6)));
    }
    painter.drawText(QRectF(plot.left(), plot.bottom() + tickPadding + tickHeight_ + captionPadding,
                            plot.width(), captionHeight_), Qt::AlignHCenter, tr("Relative time (s)"));

    painter.setClipRect(plot.adjusted(-1, -1, 1, 1));
    // A one-device-pixel trace takes the cosmetic raster path even at fractional DPI.
    // Width in DIPs would stroke every segment into a polygon on high-DPI screens.
    painter.setPen(QPen(palette().color(QPalette::Accent), 0));
    // Accumulate one segment at a time. Clip crossing edges in time before mapping pixels.
    // Times are ordered. For each rasterised Y, remember the last integral painter X.
    // Use the very same QPoint and DPR transform as drawEllipse, including fractional DPI.
    const bool opaque = painter.pen().color().alpha() == 255;
    std::vector<int> lastMarkerX(height() + 1, -1);
    const auto marker = [&](QPoint center) {
        if (opaque && center.y() >= 0 && center.y() <= height()
            && std::exchange(lastMarkerX[center.y()], center.x()) == center.x()) {
            return;
        }
        painter.drawEllipse(center, 2, 2);
    };
    QPolygon points;
    const auto flush = [&] {
        if (points.size() == 1) {
            marker(points.front());
        } else if (points.size() > 1) {
            painter.drawPolyline(points);
        }
        points.clear();
    };
    const auto* previous = static_cast<const core::TimeSeriesSample*>(nullptr);
    auto gap = begin == end ? gaps.end() : std::ranges::lower_bound(gaps, source_key(*begin), {},
                                                                    [](const auto& item) { return source_key(item); });
    // One bucket per physical screen column and contiguous numeric segment.
    // Keep temporal order even when the maximum precedes the minimum.
    using Sample = core::TimeSeriesSample;
    const Sample *first{}, *minimum{}, *maximum{}, *last{};
    int column{};
    const auto emitBucket = [&] {
        if (!first) {
            return;
        }
        if (first == last) {
            points.append(QPointF(x(time_key(first->timestamp_ns)), level(first->physical)).toPoint());
            first = nullptr;
            return;
        }
        std::array<const Sample*, 4> ordered{first, minimum, maximum, last};
        std::ranges::sort(ordered);
        const Sample* emitted = nullptr;
        for (auto* sample : ordered) {
            if (sample != emitted) {
                points.append(QPointF(x(time_key(sample->timestamp_ns)), level(sample->physical)).toPoint());
                emitted = sample;
            }
        }
        first = nullptr;
    };
    // A whole segment inside one logical X and one device bucket uses exactly
    // its original one-column polyline (or its singleton ellipse).
    const auto paintFragments = [&](const application::TimeSeriesSnapshot::FragmentBatch& batch,
                                    std::size_t index) -> std::size_t {
        const auto time = time_key(samples[index].timestamp_ns);
        if (time < view_.first || time > view_.last) {
            return index;
        }
        const auto ends = std::span(batch.ends).first(batch.count);
        const auto offset = index - batch.first;
        const auto segment = std::ranges::upper_bound(ends, offset);
        if (index != batch.segmentStart(static_cast<unsigned>(segment - ends.begin()))) {
            return index; // clipped or partly drawn by the ordinary renderer
        }
        const double startX = x(time);
        const int px = qRound(startX), bucket = qRound(dpr * startX);
        const auto inside = [&](auto endOffset) {
            const auto endTime = time_key(samples[batch.first + endOffset - 1].timestamp_ns);
            if (endTime > view_.last) {
                return false;
            }
            const double projected = x(endTime);
            return qRound(projected) == px && qRound(dpr * projected) == bucket;
        };
        const auto past = inside(ends.back()) ? ends.end() : std::partition_point(segment, ends.end(), inside);
        if (past == segment) {
            return index; // crosses a column boundary: keep all ordinary buckets
        }
        emitBucket();
        flush();
        const auto all = std::numeric_limits<std::uint32_t>::max();
        const auto mask = (all << (segment - ends.begin())) & (all >> (batch.capacity - (past - ends.begin())));
        for (const auto& shape : batch.shapes) {
            if (!(shape.occurrences & mask)) {
                continue;
            }
            const auto originIndex = batch.segmentStart(std::countr_zero(shape.occurrences));
            std::array<QPoint, 4> path;
            for (unsigned j = 0; j < shape.size; ++j) {
                path[j] = {px, qRound(level(samples[originIndex + shape.vertices[j]].physical))};
            }
            if (shape.size == 1) {
                marker(path[0]);
            } else {
                painter.drawPolyline(path.data(), shape.size);
            }
        }
        if (past == ends.end()) {
            gap = gaps.begin() + batch.gap_after;
        }
        return batch.first + past[-1];
    };
    const auto& batches = snapshot_->fragments;
    const auto firstIndex = static_cast<std::size_t>(begin - samples.begin());
    auto batch = std::partition_point(batches.begin(), batches.end(), [&](const auto& item) {
        return item.first + item.ends[item.count - 1] <= firstIndex;
    });
    for (auto sample = begin; sample != end; ++sample) {
        constexpr auto stride = application::TimeSeriesSnapshot::block_size;
        const auto index = static_cast<std::size_t>(sample - samples.begin());
        while (batch != batches.end() && batch->first + batch->ends[batch->count - 1] <= index) {
            ++batch;
        }
        if (opaque && batch != batches.end() && index >= batch->first) {
            const auto after = paintFragments(*batch, index);
            if (after > index) {
                sample = samples.begin() + after - 1;
                previous = nullptr;
                continue;
            }
        }
        const auto* block = index % stride == 0 && index / stride < snapshot_->extrema.size()
            && end - sample >= int(stride) ? &snapshot_->extrema[index / stride] : nullptr;
        if (block && block->gap_after_isolated_block && time_key(sample->timestamp_ns) >= view_.first
            && time_key((sample + stride - 1)->timestamp_ns) <= view_.last) {
            emitBucket();
            flush();
            const auto tail = sample + stride - 1;
            const int left = qRound(x(time_key(sample->timestamp_ns)));
            const int right = qRound(x(time_key(tail->timestamp_ns)));
            const int y = qRound(level(samples[block->minimum].physical));
            if (opaque && right - left <= 1 && y == qRound(level(samples[block->maximum].physical))) {
                // The two endpoints account for every possible integral marker centre.
                marker({left, y});
                marker({right, y});
            } else {
                for (auto it = sample; it <= tail; ++it) {
                    marker(QPointF(x(time_key(it->timestamp_ns)), level(it->physical)).toPoint());
                }
            }
            previous = nullptr;
            gap = gaps.begin() + *block->gap_after_isolated_block;
            sample = tail;
            continue;
        }
        if (gap != gaps.end() && source_key(*gap) < source_key(*sample)) {
            emitBucket();
            flush();
            previous = nullptr;
            while (gap != gaps.end() && source_key(*gap) < source_key(*sample)) {
                ++gap;
            }
        }
        const auto time = time_key(sample->timestamp_ns);
        const auto edge = [&](std::uint64_t boundary) {
            const auto left = time_key(previous->timestamp_ns);
            const auto weight = portion(boundary - left, time - left);
            points.append(QPointF(x(boundary), std::lerp(level(previous->physical), level(sample->physical), weight)).toPoint());
        };
        if (previous && time >= view_.first && time_key(previous->timestamp_ns) < view_.first) {
            edge(view_.first);
        }
        if (time >= view_.first && time <= view_.last) {
            const int nextColumn = qRound(x(time) * dpr);
            if (first && nextColumn != column) {
                emitBucket();
            }
            if (!first) {
                column = nextColumn;
                first = minimum = maximum = &*sample;
            }
            const Sample *lo = &*sample, *hi = lo;
            if (block) {
                const auto tail = sample + stride - 1;
                const auto tailTime = time_key(tail->timestamp_ns);
                if (tailTime <= view_.last && qRound(x(tailTime) * dpr) == column
                    && (gap == gaps.end() || source_key(*tail) < source_key(*gap))) {
                    lo = &samples[block->minimum];
                    hi = &samples[block->maximum];
                    sample = tail;
                }
            }
            if (lo->physical < minimum->physical) {
                minimum = lo;
            }
            if (hi->physical > maximum->physical) {
                maximum = hi;
            }
            last = &*sample;
        } else if (previous && time > view_.last && time_key(previous->timestamp_ns) < view_.last) {
            emitBucket();
            edge(view_.last);
        }
        previous = &*sample;
    }
    emitBucket();
    flush();
    painter.setPen(QPen(palette().color(QPalette::Text), 0));
    std::optional<int> previousColumn;
    for (auto item = at_time(gaps, view_.first), last = after_time(gaps, view_.last); item != last; ++item) {
        // All gap crosses share one height. Quantize the center at device
        // resolution and paint each occupied column once in time order.
        const int column = qRound(dpr * x(time_key(item->timestamp_ns)));
        constexpr auto stride = application::TimeSeriesSnapshot::block_size;
        if (last - item >= int(stride) && qRound(dpr * x(time_key((item + stride - 1)->timestamp_ns))) == column) {
            item += stride - 1;
        }
        if (previousColumn == column) {
            continue;
        }
        previousColumn = column;
        const auto center = QPointF(column / dpr, plot.bottom() - 5);
        painter.drawLine(center + QPointF(-3, -3), center + QPointF(3, 3));
        painter.drawLine(center + QPointF(-3, 3), center + QPointF(3, -3));
    }
}

void SignalPlotView::paintEvent(QPaintEvent*)
{
    const auto plot = plotRect();
    if (plot.isEmpty()) {
        return;
    }
    if (cache_.isNull() || cache_.devicePixelRatio() != devicePixelRatioF()
        || cache_.size() != (QSizeF(size()) * devicePixelRatioF()).toSize()) {
        rebuild(plot);
    }
    QPainter painter(this);
    if (cache_.isNull()) {
        painter.drawText(rect(), Qt::AlignCenter, tr("Not enough memory to draw the signal plot"));
        return;
    }
    painter.drawImage(0, 0, cache_);
    if (selection_ && snapshot_) {
        const auto time = time_key(key(*selection_).first);
        if (time >= view_.first && time <= view_.last) {
            const auto center = position(*selection_);
            const auto color = palette().color(QPalette::Text);
            painter.setPen(QPen(color, 1, Qt::DashLine));
            painter.drawLine(QPointF(center.x(), plot.top()), QPointF(center.x(), plot.bottom()));
            painter.setPen(QPen(color, 2));
            painter.drawEllipse(center, 5, 5);
        }
    }
    if (hasFocus()) {
        painter.setPen(QPen(palette().color(QPalette::Accent), 2));
        painter.drawRect(rect().adjusted(1, 1, -2, -2));
    }
}

std::optional<SignalPlotView::Selection> SignalPlotView::nearest(QPointF cursor) const
{
    const auto plot = plotRect();
    if (!snapshot_ || !plot.contains(cursor)) {
        return {};
    }
    const auto time = view_.first + part(view_.last - view_.first, (cursor.x() - plot.left()) / plot.width());
    std::optional<Selection> nearestItem;
    double best = std::numeric_limits<double>::infinity();
    const auto search = [&](const auto& list, bool is_gap) {
        const auto first = at_time(list, view_.first);
        const auto last = after_time(list, view_.last);
        auto middle = at_time(list, time);
        const auto inspect = [&](auto item) {
            const Selection candidate{is_gap, static_cast<std::size_t>(item - list.begin())};
            const auto offset = position(candidate) - cursor;
            const auto dx = offset.x() * offset.x();
            if (dx > best) {
                return false;
            }
            const auto distance = dx + offset.y() * offset.y();
            if (!nearestItem || distance < best || (distance == best && key(candidate) < key(*nearestItem))) {
                nearestItem = candidate;
                best = distance;
            }
            return true;
        };
        for (auto pos = middle; pos != last && inspect(pos); ++pos) {}
        while (middle != first && inspect(--middle)) {}
    };
    search(snapshot_->series.samples, false);
    search(snapshot_->series.gaps, true);
    return nearestItem;
}

void SignalPlotView::choose(Selection item)
{
    selectFrame(sourceIndex(item));
    Q_EMIT pointChosen();
}

void SignalPlotView::step(int direction)
{
    if (!snapshot_) {
        return;
    }
    std::optional<Selection> next;
    const auto step_in = [&](const auto& values, bool is_gap) {
        const auto key_of = [](const auto& item) { return source_key(item); };
        if (direction > 0) {
            const auto found = selection_ ? std::ranges::upper_bound(values, key(*selection_), {}, key_of) : values.begin();
            if (found != values.end() && (!next || key_of(*found) < key(*next))) {
                next = Selection{is_gap, static_cast<std::size_t>(found - values.begin())};
            }
        } else {
            const auto bound = selection_ ? std::ranges::lower_bound(values, key(*selection_), {}, key_of) : values.end();
            if (bound != values.begin() && (!next || key_of(*(bound - 1)) > key(*next))) {
                next = Selection{is_gap, static_cast<std::size_t>(bound - 1 - values.begin())};
            }
        }
    };
    step_in(snapshot_->series.samples, false);
    step_in(snapshot_->series.gaps, true);
    if (next) {
        choose(*next);
    }
}

void SignalPlotView::wheelEvent(QWheelEvent* event)
{
    const auto plot = plotRect();
    if (plot.contains(event->position()) && event->angleDelta().y() != 0 && snapshot_) {
        zoomAt(event->angleDelta().y() > 0, (event->position().x() - plot.left()) / plot.width());
        event->accept();
    } else {
        event->ignore();
    }
}

void SignalPlotView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && plotRect().contains(event->position()) && snapshot_) {
        pressing_ = true;
        dragging_ = false;
        drag_view_ = view_;
        pressed_ = event->position();
        setFocus(Qt::MouseFocusReason);
    }
}

void SignalPlotView::mouseMoveEvent(QMouseEvent* event)
{
    if (pressing_ && !plotRect().isEmpty()) {
        const auto delta = event->position() - pressed_;
        dragging_ = dragging_ || delta.manhattanLength() >= QApplication::startDragDistance();
        if (dragging_) {
            pan(drag_view_, -delta.x() / plotRect().width());
        }
    }
}

void SignalPlotView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && std::exchange(pressing_, false) && !dragging_) {
        if (const auto item = nearest(event->position())) {
            choose(*item);
        }
    }
}

void SignalPlotView::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
        const auto direction = event->key() == Qt::Key_Left ? -1 : 1;
        if (event->modifiers() == Qt::ShiftModifier) {
            pan(view_, .2 * direction);
        } else if (event->modifiers() == Qt::NoModifier) {
            step(direction);
        }
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void SignalPlotView::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::DevicePixelRatioChange) {
        updateAxisMetrics();
    } else if (event->type() == QEvent::PaletteChange) {
        invalidate();
    }
}

bool SignalPlotView::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        if (const auto item = nearest(help->pos()); item && (position(*item) - help->pos()).manhattanLength() < 14) {
            const auto [time, frame] = key(*item);
            const auto value = item->gap ? gapDescription(snapshot_->series.gaps[item->row])
                : QString::number(snapshot_->series.samples[item->row].physical, 'g', 15);
            QToolTip::showText(help->globalPos(), tr("Frame %1 · %2 s · %3")
                .arg(static_cast<qulonglong>(frame) + 1).arg(display_timestamp(core::CanTimestamp(time)), value), this);
        } else {
            QToolTip::hideText();
        }
        return true;
    }
    return QWidget::event(event);
}

} // namespace adw::desktop
