#include <adw/application/time_series_session.hpp>

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace adw;
using namespace std::chrono_literals;

void require(bool ok, const char* message)
{
    if (!ok) {
        throw std::runtime_error(message);
    }
}

struct Gate {
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<std::string> entered;
    bool proceed{};
    bool saw_stop{};

    void wait()
    {
        std::unique_lock lock(mutex);
        require(condition.wait_for(lock, 5s, [&] { return !entered.empty(); }), "Worker did not reach gate");
    }

    void release()
    {
        std::lock_guard lock(mutex);
        proceed = true;
        condition.notify_all();
    }
};

application::TimeSeriesRequest request(std::string name)
{
    auto compiled = core::compile_profile({{{core::CanIdFormat::standard, 0x123}, "Message", 1,
        {{.name = "Signal", .bit_length = 8}}}});
    auto profile = std::make_shared<const application::DbcProfileSnapshot>(application::DbcProfileSnapshot{
        "test.dbc", {{std::get<core::DbcProfile>(std::move(compiled)), {}}, "fixture"}});
    return {std::make_shared<const application::CanLog>(), std::move(profile), "can0",
        {"can0", {core::CanIdFormat::standard, 0x123}, std::move(name)}};
}

application::TimeSeriesSnapshotResult success(const application::TimeSeriesRequest& input)
{
    return application::TimeSeriesSnapshot{input.log, input.profile, input.selection, {}};
}

auto gated(const std::shared_ptr<Gate>& gate, application::TimeSeriesSnapshotResult stale)
{
    return [gate, stale = std::move(stale)](const auto& input, std::stop_token stop) {
        std::unique_lock lock(gate->mutex);
        gate->entered.push_back(input.selection.signal_name);
        if (input.selection.signal_name != "Old") {
            return success(input);
        }
        gate->condition.notify_all();
        require(gate->condition.wait_for(lock, 5s, [&] { return gate->proceed; }), "Gate was not released");
        gate->saw_stop = stop.stop_requested();
        return stale;
    };
}

application::TimeSeriesOutcome receive(application::TimeSeriesSession& session)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (auto result = session.poll()) {
            return std::move(*result);
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Missing session result");
}

void supersedes(application::TimeSeriesSnapshotResult stale, const application::TimeSeriesRequest& old)
{
    const auto gate = std::make_shared<Gate>();
    application::TimeSeriesSession session(gated(gate, std::move(stale)));
    (void)session.submit(old);
    gate->wait();
    (void)session.submit(request("Discarded"));
    auto latest = request("Current");
    latest.bound_interface = latest.selection.interface_name = "can1";
    const auto id = session.submit(latest);
    gate->release();
    const auto outcome = receive(session);
    const auto* result = std::get_if<application::TimeSeriesSnapshot>(&outcome.result);
    require(outcome.id == id && result && result->log == latest.log && result->profile == latest.profile
            && result->selection == latest.selection, "Stale outcome or context was published");
    require(gate->entered == std::vector<std::string>{"Old", "Current"} && gate->saw_stop,
            "Pending request was not replaced or active request was not stopped");
    require(!session.active() && !session.poll(), "Unexpected extra result");
}

void cancellation(const application::TimeSeriesRequest& old, bool pending)
{
    const auto gate = std::make_shared<Gate>();
    application::TimeSeriesSession session(gated(gate, success(old)));
    auto id = session.submit(old);
    gate->wait();
    if (pending) {
        id = session.submit(request("Pending"));
    }
    session.cancel();
    if (!pending) {
        gate->release();
    }
    const auto outcome = receive(session);
    require(outcome.id == id && std::get<core::TimeSeriesError>(outcome.result) == core::TimeSeriesError::cancelled,
            "The current cancellation did not publish exactly one Cancelled result");
    gate->release();
    const auto retry = session.submit(request("Retry"));
    require(receive(session).id == retry && gate->entered == std::vector<std::string>{"Old", "Retry"},
            "Cancelled pending request ran or Retry did not complete");
}

void invalidation_and_destruction(const application::TimeSeriesRequest& old)
{
    const auto gate = std::make_shared<Gate>();
    std::weak_ptr<const application::CanLog> log;
    {
        auto actual = old;
        actual.log = std::make_shared<const application::CanLog>();
        log = actual.log;
        application::TimeSeriesSession session(gated(gate, core::TimeSeriesError::invalid_source));
        (void)session.submit(std::move(actual));
        gate->wait();
        session.invalidate();
        require(!session.poll(), "Invalidated work was published");
    }
    require(!log.expired(), "Worker did not own its log after owner destruction");
    gate->release();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!log.expired() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    require(log.expired(), "Worker retained the snapshot after completion");
    std::lock_guard lock(gate->mutex);
    require(gate->saw_stop, "Owner teardown did not cancel the request");
}

} // namespace

int main()
{
    try {
        const auto old = request("Old");
        supersedes(success(old), old);
        supersedes(core::TimeSeriesError::invalid_source, old);
        supersedes(core::TimeSeriesError::cancelled, old);
        cancellation(old, false);
        cancellation(old, true);
        invalidation_and_destruction(old);
        application::TimeSeriesSession actual;
        const auto valid = actual.submit(request("Signal"));
        const auto ready = receive(actual);
        require(ready.id == valid && std::get<application::TimeSeriesSnapshot>(ready.result).series.samples.empty(),
                "Real builder did not return an empty series for an empty log");
        const auto invalid = actual.submit(request("Unknown"));
        const auto error = receive(actual);
        require(error.id == invalid && std::get<core::TimeSeriesError>(error.result) == core::TimeSeriesError::unknown_signal,
                "Current error was lost");
        std::cout << "Time-series session lifecycle and real builder passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
