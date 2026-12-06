#include "active_export_fixture.hpp"

#include <adw/application/export_session.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <thread>

namespace {
using namespace adw;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

#define CHECK(...) do { if (!(__VA_ARGS__)) { throw std::runtime_error(std::to_string(__LINE__) + ": " + #__VA_ARGS__); } } while (false)

struct Workspace {
    Workspace()
    {
        std::random_device random;
        auto candidate = fs::temp_directory_path() / ("adw-export-session-" + std::to_string(random()));
        CHECK(fs::create_directory(candidate));
        path = std::move(candidate);
    }

    ~Workspace()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

std::shared_ptr<const application::CanLog> import(const fs::path& path)
{
    application::ImportSession session;
    CHECK(session.start(path));
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto update = session.poll(); update.outcome) {
            CHECK(update.outcome->report.status == io::ImportStatus::completed && update.outcome->log);
            return std::make_shared<const application::CanLog>(std::move(*update.outcome->log));
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Import did not finish");
}

io::ExportReport finish(application::ExportSession& session, std::size_t expected)
{
    std::size_t previous{};
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto update = session.poll();
        CHECK(update.total == expected && update.progress.frames >= previous && update.progress.frames <= expected);
        previous = update.progress.frames;
        if (update.outcome) {
            CHECK(!session.active());
            return *update.outcome;
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Export did not finish");
}

std::string read(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    CHECK(input.is_open());
    return {std::istreambuf_iterator<char>(input), {}};
}

auto indices(std::initializer_list<core::FrameIndex> rows)
{
    return std::make_shared<const std::vector<core::FrameIndex>>(rows);
}

void run()
{
    Workspace dir;
    const auto original = dir.path / "original.candump";
    const auto filtered = dir.path / "filtered.candump";
    const auto full = dir.path / "full.candump";
    const auto empty = dir.path / "empty.candump";
    const auto invalid = dir.path / "invalid.candump";
    const auto other = dir.path / "other.candump";
    CHECK(fs::copy_file("can-export.candump", original));
    const auto golden = read(original);
    auto log = import(original);
    auto applied = indices({0, 1, 4});
    std::weak_ptr<const application::CanLog> old_log = log;
    std::weak_ptr<const std::vector<core::FrameIndex>> old_indices = applied;

    application::ExportSession session;
    CHECK(!session.start(filtered, {}));
    CHECK(session.start(filtered, {log, applied}));
    CHECK(!session.start(other, {log, {}}));
    log = import("traffic-analysis.candump");
    applied = indices({3});
    CHECK(finish(session, 3).status == io::ExportStatus::completed);
    CHECK(old_log.expired() && old_indices.expired());
    CHECK(!fs::exists(other));
    CHECK(read(filtered) ==
        "(1700000000.123456780) can0 123#\n"
        "(1700000000.123456781) can0 00000123#00017F80FEFFAA55\n"
        "(9223372036.854775807) Interface123456 1FFFFFFF#0123456789ABCDEF\n");

    log = import(original);
    CHECK(session.start(full, {log, {}}));
    CHECK(finish(session, 5).status == io::ExportStatus::completed && read(full) == golden);
    CHECK(session.start(original, {log, applied}));
    CHECK(finish(session, 1).status == io::ExportStatus::destination_exists && read(original) == golden);
    CHECK(session.start(empty, {log, indices({})}));
    CHECK(finish(session, 0).status == io::ExportStatus::completed && fs::file_size(empty) == 0);
    for (const auto& bad : {indices({1, 0}), indices({1, 1}), indices({5})}) {
        CHECK(session.start(invalid, {log, bad}));
        CHECK(finish(session, bad->size()).status == io::ExportStatus::invalid_source && !fs::exists(invalid));
    }
}

void check_active(application::ExportSession& session, const test::ExportGate& gate, std::size_t count,
    const fs::path& destination)
{
    CHECK(gate.wait(5s));
    const auto held = gate.observation();
    CHECK(held && held->written.frames > 0 && held->written.frames < count && held->written.bytes > 0);
    const auto update = session.poll();
    CHECK(update.total == count && update.progress.frames == held->written.frames
        && update.progress.bytes == held->written.bytes && !update.outcome && session.active());
    CHECK(!held->stop.stop_requested() && !fs::exists(destination));
    CHECK(test::export_temporary_files(destination.parent_path()) == 1);
}

void run_active()
{
    Workspace dir;
    const auto original = dir.path / "original.candump";
    const auto filtered = dir.path / "filtered.candump";
    const auto cancelled = dir.path / "cancelled.candump";
    const auto retry = dir.path / "retry.candump";
    CHECK(test::write_export_fixture(original));
    auto log = import(original);
    auto applied = [] {
        std::vector<core::FrameIndex> rows;
        for (core::FrameIndex index = 0; index < test::active_export_frames; index += 2) {
            rows.push_back(index);
        }
        return std::make_shared<const std::vector<core::FrameIndex>>(std::move(rows));
    }();
    const auto selected = applied->size();
    std::weak_ptr<const application::CanLog> old_log = log;
    std::weak_ptr<const std::vector<core::FrameIndex>> old_indices = applied;

    application::ExportSession session;
    {
        test::ExportGate gate(filtered, test::ExportStage::partial_write);
        CHECK(session.start(filtered, {log, applied}));
        check_active(session, gate, selected, filtered);
        log = import("traffic-analysis.candump");
        applied = indices({3});
        CHECK(!session.start(retry, {log, applied}));
        CHECK(gate.observation() && !old_log.expired() && !old_indices.expired());
        gate.release();
        CHECK(finish(session, selected).status == io::ExportStatus::completed);
    }
    CHECK(old_log.expired() && old_indices.expired());
    CHECK(test::check_export_fixture(filtered, test::SyntheticRows::standard).empty());
    CHECK(test::export_temporary_files(dir.path) == 0 && !fs::exists(retry));

    log = import(original);
    {
        test::ExportGate gate(cancelled, test::ExportStage::partial_write);
        CHECK(session.start(cancelled, {log, {}}));
        check_active(session, gate, test::active_export_frames, cancelled);
        session.cancel();
        const auto held = gate.observation();
        CHECK(held && held->stop.stop_requested() && !session.poll().outcome);
        gate.release();
        const auto result = finish(session, test::active_export_frames);
        CHECK(result.status == io::ExportStatus::cancelled && !result.cleanup_error);
        CHECK(result.progress.frames == held->written.frames && result.progress.bytes == held->written.bytes);
    }
    CHECK(!fs::exists(cancelled) && test::export_temporary_files(dir.path) == 0);
    CHECK(session.start(retry, {log, {}}));
    CHECK(finish(session, test::active_export_frames).status == io::ExportStatus::completed);
    CHECK(test::check_export_fixture(retry, test::SyntheticRows::all).empty());
    CHECK(test::export_temporary_files(dir.path) == 0);
}

} // namespace

int main()
{
    try {
        run();
        run_active();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
