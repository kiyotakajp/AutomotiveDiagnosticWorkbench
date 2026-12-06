#include <adw/application/threshold_session.hpp>

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace adw;
using namespace std::chrono_literals;
namespace {

void require(bool ok, const char* name)
{
    if (!ok) throw std::runtime_error(name);
}

using Events = std::vector<core::ThresholdEvent>;
const core::ThresholdRule rising{core::ThresholdDirection::rising, 10, 1, 5};

void expect(const char* name, const core::TimeSeries& series, core::ThresholdRule rule, const Events& expected)
{
    const auto result = core::detect_threshold_events(series, rule);
    require(std::holds_alternative<Events>(result) && std::get<Events>(result) == expected, name);
}

void boundaries()
{
    const core::TimeSeries sample{{{0,8,0},{2,10,1},{7,11,2}},{}};
    expect("section 20", sample, rising, {{{2,10,1},{7,11,2}}});
    auto interrupted = sample;
    interrupted.gaps.push_back({5,3,core::DbcFrameStatus::short_payload});
    expect("gap during dwell", interrupted, rising, {});
    interrupted.gaps[0].timestamp_ns = 1;
    expect("gap after arming", interrupted, rising, {});

    const core::ThresholdRule falling{core::ThresholdDirection::falling,10,1,5};
    expect("falling, inclusive arm and confirmation", {{{0,11,8},{2,10,4},{7,10,1}},{}}, falling,
           {{{2,10,4},{7,10,1}}});
    expect("begins above", {{{0,11,0},{10,12,1}},{}}, rising, {});
    expect("begins below falling", {{{0,8,0},{10,7,1}},{}}, falling, {});
    expect("non-rearming jitter interrupts dwell", {{{0,9,0},{1,10,1},{3,9.5,2},{4,11,3},{15,12,4}},{}}, rising, {});
    expect("abort, rearm, two real confirmations", {{{0,9,0},{1,10,1},{3,9,2},{4,11,3},{15,12,4},
            {16,13,5},{17,8,6},{18,10,7},{24,10,8}},{}}, rising,
           {{{4,11,3},{15,12,4}},{{18,10,7},{24,10,8}}});
    expect("falling zero band needs strictly above", {{{0,10,0},{1,9,1},{2,11,2},{3,10,3}},{}},
           {core::ThresholdDirection::falling,10,0,0}, {{{3,10,3},{3,10,3}}});
    const core::ThresholdRule immediate{core::ThresholdDirection::rising,10,0,0};
    expect("ordered equal times and gap", {{{0,10,0},{0,9,1},{0,10,3},{0,8,4},{0,10,5},{0,10,6}},
           {{0,2,core::DbcFrameStatus::short_payload}}}, immediate, {{{0,10,5},{0,10,5}}});
    expect("empty", {}, rising, {});

    constexpr auto lo = std::numeric_limits<std::int64_t>::min(), hi = std::numeric_limits<std::int64_t>::max();
    expect("unsigned full-span dwell", {{{lo,9,0},{lo,10,1},{hi-1,11,2},{hi,12,3}},{}},
           {core::ThresholdDirection::rising,10,1,UINT64_MAX}, {{{lo,10,1},{hi,12,3}}});
    expect("one ns above double precision", {{{hi-3,9,3},{hi-2,10,1},{hi-1,10,5},{hi,12,2}},{}},
           {core::ThresholdDirection::rising,10,1,2}, {{{hi-2,10,1},{hi,12,2}}});
    const auto inf = std::numeric_limits<double>::infinity();
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    for (const auto& rule : {core::ThresholdRule{core::ThresholdDirection::rising,nan,0,0},
                             core::ThresholdRule{core::ThresholdDirection::falling,inf,0,0},
                             core::ThresholdRule{core::ThresholdDirection::rising,0,-1,0},
                             core::ThresholdRule{core::ThresholdDirection::rising,0,inf,0},
                             core::ThresholdRule{static_cast<core::ThresholdDirection>(77),0,0,0}}) {
        require(std::get<core::ThresholdError>(core::detect_threshold_events(sample,rule)) ==
                core::ThresholdError::invalid_rule,"invalid rule");
    }
    for (const auto& bad : {core::TimeSeries{{{0,9,1},{-1,10,2}},{}},
                            core::TimeSeries{{{0,nan,1}},{}},
                            core::TimeSeries{{{0,8,1}},{{0,1,core::DbcFrameStatus::short_payload}}}}) {
        require(std::get<core::ThresholdError>(core::detect_threshold_events(bad,rising)) ==
                core::ThresholdError::invalid_series,"invalid series");
    }
    expect("rounded distance below required hysteresis", {{{0,1,0},{1,1e100,1}},{}},
           {core::ThresholdDirection::rising,1e100,1e100,0}, {});
    std::stop_source stop;
    stop.request_stop();
    require(std::get<core::ThresholdError>(core::detect_threshold_events(sample,rising,stop.get_token())) ==
            core::ThresholdError::cancelled,"stop requested");
}

void late(bool replace, core::ThresholdResult stale)
{
    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered{}, release{}, stopped{};
    };
    auto gate = std::make_shared<Gate>();
    auto old = std::make_shared<application::TimeSeriesSnapshot>();
    auto next = std::make_shared<application::TimeSeriesSnapshot>();
    next->series.samples = {{0,8,0},{2,10,1},{7,11,2}};
    const auto* oldSeries = &old->series;
    application::ThresholdSession session([gate,oldSeries,stale](const auto& series, const auto& rule, auto stop) {
        if (&series != oldSeries) return core::detect_threshold_events(series,rule,stop);
        std::unique_lock lock(gate->mutex);
        gate->entered = true;
        gate->cv.notify_all();
        gate->cv.wait_for(lock,5s,[&] { return gate->release; });
        gate->stopped = stop.stop_requested();
        return stale;
    });
    session.submit({old,rising});
    {
        std::unique_lock lock(gate->mutex);
        require(gate->cv.wait_for(lock,5s,[&] { return gate->entered; }),"worker start");
    }
    std::weak_ptr<const application::TimeSeriesSnapshot> prior = old;
    old.reset();
    session.invalidate();
    auto changed = rising;
    changed.dwell_ns = 0;
    if (replace) {
        session.submit({next,rising});
        session.submit({next,changed});
    }
    require(!session.poll() && !prior.expired(),"old in flight");
    {
        std::lock_guard lock(gate->mutex);
        gate->release = true;
    }
    gate->cv.notify_all();
    std::optional<application::ThresholdOutcome> outcome;
    const auto deadline = std::chrono::steady_clock::now()+5s;
    while (session.active() && std::chrono::steady_clock::now() < deadline) {
        if (auto published = session.poll()) {
            require(!outcome,"duplicate outcome");
            outcome = std::move(published);
        }
        std::this_thread::yield();
    }
    require(!session.active() && prior.expired(),"retained worker");
    std::lock_guard lock(gate->mutex);
    require(gate->stopped && bool(outcome) == replace,"stale response published");
    if (replace) {
        require(outcome->request.snapshot == next && outcome->request.rule == changed &&
                std::get<Events>(outcome->result) == Events{{{2,10,1},{2,10,1}}},"wrong generation or rule");
    }
}
} // namespace

int main()
{
    try {
        boundaries();
        for (bool replace : {false,true}) {
            late(replace,Events{});
            late(replace,core::ThresholdError::resource_error);
            late(replace,core::ThresholdError::cancelled);
        }
        std::cout << "Threshold boundaries and six controlled stale completions passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
