#include <adw/application/comparison_session.hpp>

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace adw;
using namespace std::chrono_literals;

namespace {
const std::filesystem::path path_a{"traffic-analysis.candump"}, path_b{"classical-synthetic.candump"};
const std::filesystem::path rejected{"rejected-synthetic.candump"};

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

application::ComparisonSource load(const std::filesystem::path& path)
{
    application::ImportSession importer;
    require(importer.start(path), "could not start importing A");
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto outcome = importer.poll().outcome) {
            require(outcome->log.has_value(), "import A");
            return {path, std::make_shared<const application::CanLog>(std::move(*outcome->log))};
        }
        std::this_thread::yield();
    }
    throw std::runtime_error("A timed out");
}

std::optional<application::ComparisonOutcome> finish(application::ComparisonSession& session)
{
    std::optional<application::ComparisonOutcome> result;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (session.active() && std::chrono::steady_clock::now() < deadline) {
        if (auto outcome = session.poll().outcome) {
            require(!result, "multiple results");
            result = std::move(outcome);
        }
        std::this_thread::yield();
    }
    require(!session.active(), "comparison timed out");
    return result;
}

void compareFiles()
{
    auto a = load(path_a);
    application::ComparisonSession session;
    session.submit(a, path_b);
    auto completed = finish(session);
    require(completed && completed->status == application::ComparisonStatus::completed, "comparison failed");
    const auto pair = completed->snapshot;
    require(pair && pair->a.log == a.log && pair->a.path == path_a && pair->b.path == path_b,
            "comparison source identity");
    require(pair->traffic.groups.size() == 6 && pair->b.log->size() == 4, "groups and B size");
    const auto& group = pair->traffic.groups.front();
    require(group.a.count == 3 && group.b.count == 1 && group.count_delta() == -2 &&
            group.a.first_frame == 0 && group.b.first_frame == 0, "standard 123 counts or sources");
    const auto& firstA = pair->a.log->at(*group.a.first_frame);
    const auto& firstB = pair->b.log->at(*group.b.first_frame);
    require(firstA.line_number == 1 && firstB.line_number == 1 && firstA.frame.payload_size == 2 &&
            firstA.frame.payload[0] == 0xAA && firstB.frame.payload_size == 4 && firstB.frame.payload[0] == 1,
            "per-recording first frame");

    session.submit(a, rejected);
    auto partial = finish(session);
    require(partial && partial->snapshot && partial->import.progress.malformed == 4 &&
            partial->import.progress.unsupported == 3 && partial->snapshot->b.log->at(0).line_number == 8,
            "rejected input diagnostics and physical line");
    session.submit(a, path_b, {.frames = 2});
    auto over = finish(session);
    require(over && over->status == application::ComparisonStatus::import_error && !over->snapshot &&
            over->import.status == io::ImportStatus::frame_limit, "over-limit partial B escaped");
    session.submit(a, "absent-comparison-file");
    auto missing = finish(session);
    require(missing && !missing->snapshot && missing->import.status == io::ImportStatus::not_found,
            "file error indistinguishable");
    require(pair->traffic.groups.front().b.count == 1 && pair->b.log->at(0).frame.payload[3] == 4,
            "previously published pair mutated");
}

struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered{}, released{}, stopped{};
    unsigned calls{};

    void awaitEntry()
    {
        std::unique_lock lock(mutex);
        require(cv.wait_for(lock, 5s, [&] { return entered; }), "controlled comparison did not start");
    }

    void release()
    {
        std::lock_guard lock(mutex);
        released = true;
        cv.notify_all();
    }
};

application::ComparisonSession::Comparator delayed(std::shared_ptr<Gate> gate)
{
    return [gate](const auto& a, const auto& b, const core::ScanControl& control) {
        std::unique_lock lock(gate->mutex);
        if (++gate->calls == 1) {
            gate->entered = true;
            gate->cv.notify_all();
            if (!gate->cv.wait_for(lock, 5s, [&] { return gate->released; })) {
                throw std::runtime_error("release timed out");
            }
            gate->stopped = control.stop.stop_requested();
            lock.unlock();
            // A late successful implementation can ignore the stop request.
            return core::compare_traffic(a, b);
        }
        lock.unlock();
        return core::compare_traffic(a, b, control);
    };
}

void lateCompletion(bool replace)
{
    auto gate = std::make_shared<Gate>();
    application::ComparisonSession session(delayed(gate));
    auto first = load(path_a);
    std::weak_ptr<const application::CanLog> stale = first.log;
    session.submit(std::move(first), path_b);
    gate->awaitEntry();
    session.cancel();
    if (replace) {
        session.submit(load(path_a), path_b);
        session.submit(load(path_b), rejected);
    }
    require(!session.poll().outcome && !stale.expired(), "state before stale completion");
    gate->release();
    auto outcome = finish(session);
    require(stale.expired(), "stale A retained");
    {
        std::lock_guard lock(gate->mutex);
        require(gate->stopped && gate->calls == (replace ? 2u : 1u), "stop or pending request handling");
    }
    if (replace) {
        require(outcome && outcome->snapshot && outcome->snapshot->a.path == path_b &&
                outcome->snapshot->b.path == rejected, "wrong pair published after replacement");
    } else {
        require(!outcome, "cancelled request published");
    }
}

void closeWithWorker()
{
    auto gate = std::make_shared<Gate>();
    std::weak_ptr<const application::CanLog> source;
    {
        application::ComparisonSession session(delayed(gate));
        auto a = load(path_a);
        source = a.log;
        session.submit(std::move(a), path_b);
        gate->awaitEntry();
    }
    gate->release();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!source.expired() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    require(source.expired(), "closed owner's source retained by finished worker");
    std::lock_guard lock(gate->mutex);
    require(gate->stopped, "close did not stop running work");
}
} // namespace

int main()
{
    try {
        compareFiles();
        lateCompletion(false);
        lateCompletion(true);
        closeWithWorker();
        std::cout << "Compared both files, resolved independent frame sources, checked limits and stale workers.\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
