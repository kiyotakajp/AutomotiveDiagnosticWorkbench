#include <adw/application/interval_session.hpp>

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
void require(bool value, const char* description)
{
    if (!value) throw std::runtime_error(description);
}

core::CanFrame frame(std::int64_t ns, std::string bus = "can0")
{
    return {.timestamp = core::CanTimestamp{ns}, .interface_name = std::move(bus)};
}

core::FrameSequence sequence(const std::vector<core::CanFrame>& items)
{
    return {items.size(), [&items](core::FrameIndex index) -> const core::CanFrame& { return items.at(index); }};
}

void expect(const core::IntervalResult& result, std::uint64_t duration, std::size_t count)
{
    const auto* interval = std::get_if<core::ObservedInterval>(&result);
    require(interval && interval->duration_ns == duration && interval->interior_count == count,
            "Incorrect duration or count");
}

void coreChecks()
{
    const std::vector items{frame(50), frame(10), frame(100,"can1"), frame(20), frame(90),
                            frame(10), frame(90), frame(11,"can1"), frame(89), frame(8), frame(200)};
    const auto frames = sequence(items);
    expect(core::measure_interval(frames, 1, 4), 80, 3);
    expect(core::measure_interval(frames, 4, 1), 80, 3);
    expect(core::measure_interval(frames, 1, 5), 0, 0);
    require(std::get<core::IntervalError>(core::measure_interval(frames, 2, 3)) == core::IntervalError::different_interface,
            "different interfaces");
    require(std::get<core::IntervalError>(core::measure_interval(frames, 4, 4)) == core::IntervalError::same_frame,
            "reused source index");
    require(std::get<core::IntervalError>(core::measure_interval(frames, 1, 90)) == core::IntervalError::invalid_index,
            "invalid source index");
    require(std::get<core::IntervalError>(core::measure_interval({}, 0, 0)) == core::IntervalError::invalid_index,
            "empty source");
    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    const std::vector extremes{frame(max), frame(std::numeric_limits<std::int64_t>::min()), frame(max - 1), frame(0)};
    expect(core::measure_interval(sequence(extremes), 0, 1), UINT64_MAX, 2);
    expect(core::measure_interval(sequence(extremes), 0, 2), 1, 0);

    std::stop_source stop;
    auto interrupted = frames;
    interrupted.at = [&](core::FrameIndex i) -> const core::CanFrame& {
        if (i == frames.size - 1) stop.request_stop();
        return items.at(i);
    };
    require(std::get<core::IntervalError>(core::measure_interval(interrupted, 1, 4, stop.get_token()))
            == core::IntervalError::cancelled, "stop during final access");
    require(std::get<core::IntervalError>(core::measure_interval(frames, 1, 5, stop.get_token()))
            == core::IntervalError::cancelled, "stop before equal-time shortcut");
}

std::shared_ptr<const application::CanLog> load()
{
    application::ImportSession importer;
    require(importer.start("traffic-gaps/recorder.candump"), "start importing fixture");
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto outcome = importer.poll().outcome) {
            require(outcome->log.has_value(), "import recorder fixture");
            return std::make_shared<const application::CanLog>(std::move(*outcome->log));
        }
        std::this_thread::yield();
    }
    throw std::runtime_error("import timed out");
}

struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    int calls{};
    bool released{}, sawStop{};
};

std::optional<core::IntervalResult> finish(application::IntervalSession& session)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    std::optional<core::IntervalResult> outcome;
    while (session.active() && std::chrono::steady_clock::now() < deadline) {
        if (const auto next = session.poll()) {
            require(!outcome, "multiple results");
            outcome = next;
        }
        std::this_thread::yield();
    }
    require(!session.active(), "scan timed out");
    return outcome;
}

// Hold a running scan so each owner operation occurs before its deliberately late success.
enum class Operation { invalidate, replace, destroy };

void lifecycle(Operation operation)
{
    auto gate = std::make_shared<Gate>();
    auto session = std::make_unique<application::IntervalSession>(
        [gate](const auto& frames, auto start, auto end, auto token) -> core::IntervalResult {
            std::unique_lock lock(gate->mutex);
            if (++gate->calls == 1) {
                gate->cv.notify_all();
                if (!gate->cv.wait_for(lock, 5s, [&] { return gate->released; })) throw std::runtime_error("gate timeout");
                gate->sawStop = token.stop_requested();
                return core::ObservedInterval{777, 777};
            }
            lock.unlock();
            return core::measure_interval(frames, start, end, token);
        });
    auto prior = load();
    std::weak_ptr<const application::CanLog> stale = prior;
    session->submit(std::move(prior), 0, 1);
    {
        std::unique_lock lock(gate->mutex);
        require(gate->cv.wait_for(lock, 5s, [&] { return gate->calls == 1; }), "scan not running");
    }
    if (operation == Operation::replace) {
        auto next = load();
        session->submit(next, 0, 1);
        session->submit(std::move(next), 12, 11);
    } else if (operation == Operation::invalidate) {
        session->invalidate();
    } else {
        session.reset();
    }
    require(!stale.expired() && (!session || !session->poll()), "stale state while in flight");
    {
        std::lock_guard lock(gate->mutex);
        gate->released = true;
    }
    gate->cv.notify_all();
    if (session) {
        const auto outcome = finish(*session);
        if (operation == Operation::replace) {
            require(outcome.has_value(), "latest measurement missing");
            expect(*outcome, 19'000'000, 0);
        } else require(!outcome, "invalidated measurement published");
    }
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!stale.expired() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    require(stale.expired(), "stale snapshot retained");
    std::lock_guard lock(gate->mutex);
    require(gate->sawStop && gate->calls == (operation == Operation::replace ? 2 : 1), "stop or coalescing failed");
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 1) coreChecks();
        else if (argc == 2 && std::string_view(argv[1]) == "--session") {
            lifecycle(Operation::invalidate);
            lifecycle(Operation::replace);
            lifecycle(Operation::destroy);
        } else throw std::invalid_argument("use no arguments or --session");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
