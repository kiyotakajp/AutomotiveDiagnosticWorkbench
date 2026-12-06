#include <adw/application/dbc_profile_session.hpp>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace adw;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void check(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class Workspace {
public:
    Workspace()
        : root_(fs::temp_directory_path() / ("adw-dbc-session-" +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))
    {
        check(fs::create_directory(root_), "could not create test directory");
    }

    ~Workspace()
    {
        std::error_code error;
        for (const auto* file : {"blocks.dbc", "first.dbc", "incoming.dbc", "bad.dbc", "next.dbc"}) {
            fs::remove(root_ / file, error);
        }
        fs::remove(root_, error);
    }

    fs::path write(const char* name, std::string_view bytes) const
    {
        const auto path = root_ / name;
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        check(bool(out), "could not write DBC fixture");
        return path;
    }

private:
    fs::path root_;
};

application::DbcProfileOutcome completed(application::DbcProfileSession& session)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (auto outcome = session.poll()) {
            return std::move(*outcome);
        }
        std::this_thread::yield();
    } while (session.active() && std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("expected completed DBC request");
}

constexpr std::string_view dbc = "BO_ 1 First: 1 N\r\n SG_ A : 0|8@1+ (1,0) [0|255] \"\" N\r\n";

void byte_stream(const Workspace& work)
{
    std::string bytes = "\xEF\xBB\xBF" + std::string(dbc);
    for (int i = 0; i < 3000; ++i) {
        bytes += " \t\r\n \r\n";
    }
    const auto path = work.write("blocks.dbc", bytes);
    std::string read;
    const auto loaded = io::load_dbc(path, {{}, [&](std::string_view part) { read += part; }});
    check(std::holds_alternative<io::LoadedDbc>(loaded) && read == bytes,
        "hash input must contain exactly the bytes parsed, including BOM and CRLF");

    std::stop_source stop;
    std::size_t observed{};
    const auto cancelled = io::load_dbc(path, {stop.get_token(), [&](std::string_view part) {
        observed += part.size();
        stop.request_stop();
    }});
    const auto* issue = std::get_if<io::DbcLoadIssue>(&cancelled);
    check(observed > 0 && observed < bytes.size() && issue && issue->code == io::DbcLoadError::cancelled,
        "cancellation after an actual partial read must discard the profile");
}

void replacement(const Workspace& work)
{
    using Result = std::variant<application::HashedDbc, io::DbcLoadIssue>;
    const auto first = work.write("first.dbc", dbc);
    const auto incoming = work.write("incoming.dbc", dbc);
    const auto invalid = work.write("bad.dbc", "BO_ invalid\n");
    const auto next = work.write("next.dbc", "BO_ 1 Next: 1 N\n SG_ B : 0|8@1+ (2,0) [0|510] \"\" N\n");
    std::mutex mutex;
    std::condition_variable_any changed;
    bool reached{};
    std::shared_ptr<const application::DbcProfileSnapshot> active;
    std::weak_ptr<const application::DbcProfileSnapshot> old;
    bool old_visible_after_cancel{};
    application::DbcProfileSession session([&](const fs::path& path, std::stop_token stop) -> Result {
        if (path == incoming) {
            const auto retained = old.lock();
            std::unique_lock lock(mutex);
            reached = true;
            changed.notify_all();
            (void)changed.wait_for(lock, stop, 5s, [] { return false; });
            check(stop.stop_requested(), "stop never reached loader");
            const auto* definition = retained
                ? retained->data.loaded.profile.definition({core::CanIdFormat::standard, 1}) : nullptr;
            old_visible_after_cancel = definition && definition->name == "First";
            // Deliberately return a valid late result to exercise generation rejection.
        }
        auto result = io::load_dbc(path);
        if (auto* loaded = std::get_if<io::LoadedDbc>(&result)) {
            return application::HashedDbc{std::move(*loaded), {}};
        }
        return std::get<io::DbcLoadIssue>(result);
    });
    const auto first_id = session.submit(first);
    auto initial = completed(session);
    check(initial.id == first_id, "wrong first request");
    active = std::get<application::DbcProfilePtr>(std::move(initial.result));
    old = active;
    check(active->source == first, "wrong profile source");
    const auto bad_id = session.submit(invalid);
    const auto rejected = completed(session);
    check(rejected.id == bad_id && std::get<io::DbcLoadIssue>(rejected.result).line == 1,
        "invalid input must return a source line and no profile");

    (void)session.submit(incoming);
    {
        std::unique_lock lock(mutex);
        check(changed.wait_for(lock, 5s, [&] { return reached; }), "worker never entered gate");
    }
    active.reset();
    const auto latest_id = session.submit(next);
    const auto latest = completed(session);
    check(latest.id == latest_id && old_visible_after_cancel, "stale request published or old profile lost");
    const auto loaded = std::get<application::DbcProfilePtr>(latest.result);
    const auto* definition = loaded->data.loaded.profile.definition({core::CanIdFormat::standard, 1});
    check(loaded->source == next && definition && definition->name == "Next", "latest profile not published");
}

void cancellation_discards_worker_and_queue(const Workspace& work)
{
    const auto slow = work.write("incoming.dbc", dbc);
    const auto queued = work.write("next.dbc", dbc);
    const auto missing = queued.parent_path() / "missing.dbc";
    std::promise<void> entered;
    std::promise<void> release;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future();
    bool queued_started = false;
    bool stop_seen = false;
    application::DbcProfileSession session([&](const fs::path& path, std::stop_token stop)
        -> std::variant<application::HashedDbc, io::DbcLoadIssue> {
        if (path == slow) {
            entered.set_value();
            check(release_future.wait_for(5s) == std::future_status::ready, "cancel gate timed out");
            stop_seen = stop.stop_requested();
        } else if (path == queued) {
            queued_started = true;
        }
        auto result = io::load_dbc(path); // Slow request still returns a valid profile after stop.
        if (auto* loaded = std::get_if<io::LoadedDbc>(&result)) {
            return application::HashedDbc{std::move(*loaded), {}};
        }
        return std::get<io::DbcLoadIssue>(result);
    });
    const auto stale = session.submit(slow);
    check(entered_future.wait_for(5s) == std::future_status::ready, "cancel worker never entered gate");
    const auto pending = session.submit(queued);
    session.cancel();
    release.set_value();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (session.active() && std::chrono::steady_clock::now() < deadline) {
        check(!session.poll(), "cancelled worker or queued request was published");
        std::this_thread::yield();
    }
    check(!session.active() && stop_seen && !queued_started, "cancel did not drain the worker and discard the queue");
    const auto missing_id = session.submit(missing);
    const auto failure = completed(session);
    check(stale < pending && pending < missing_id && failure.id == missing_id
        && std::get<io::DbcLoadIssue>(failure.result).code == io::DbcLoadError::open_error,
        "missing path after cancellation returned the wrong outcome");
    const auto new_id = session.submit(queued);
    const auto latest = completed(session);
    check(queued_started && latest.id == new_id && std::get<application::DbcProfilePtr>(latest.result)->source == queued,
        "a new request could not publish after cancellation");
}

} // namespace

int main()
{
    try {
        const Workspace work;
        byte_stream(work);
        replacement(work);
        cancellation_discards_worker_and_queue(work);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
