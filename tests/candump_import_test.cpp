#include <adw/application/import_session.hpp>

#include "synthetic_can_log.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

using namespace std::chrono_literals;
using namespace adw;
using io::ImportStatus;

constexpr std::string_view sample = "(1700000000.123456789) can0 123#0123456789ABCDEF\n";

void require(bool condition, const char* context)
{
    if (!condition) {
        throw std::runtime_error(context);
    }
}

struct TestFile {
    TestFile()
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() / ("adw-import-" + std::to_string(stamp));
        require(std::filesystem::create_directory(dir), "Could not create temporary fixture directory");
        path = dir / std::filesystem::path{u8"ログ_проверка.candump"};
    }

    ~TestFile()
    {
        std::error_code error;
        std::filesystem::remove(path, error);
        std::filesystem::remove(dir, error);
    }

    void write(std::string_view text) const
    {
        std::ofstream output(path, std::ios::binary);
        output << text;
        output.close();
        require(static_cast<bool>(output), "Fixture write failed");
    }

    void generate(unsigned frames) const
    {
        std::ofstream output(path, std::ios::binary);
        test::write_synthetic_log(output, frames);
        output.close();
        require(static_cast<bool>(output), "Load fixture write failed");
    }

    std::filesystem::path dir;
    std::filesystem::path path;
};

application::ImportOutcome wait(application::ImportSession& session)
{
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto update = session.poll();
        if (update.outcome) {
            require(update.progress.bytes_read == update.outcome->report.progress.bytes_read,
                    "Final progress does not match the outcome");
            return std::move(*update.outcome);
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Import timed out");
}

bool wait_for_activity(const application::ImportSession& session, application::ImportActivity state,
                       std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (session.activity() == state) {
            return true;
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

void check_stream()
{
    std::vector<io::ParsedCandumpFrame> frames;
    io::ImportCallbacks collect{[&frames](io::FrameBatch batch) {
        for (auto& frame : batch) {
            frames.push_back(std::move(frame));
        }
        return true;
    }, {}};

    std::istringstream empty;
    const auto no_rows = io::import_candump(empty, collect);
    require(no_rows.status == ImportStatus::completed && no_rows.progress.lines == 0
            && frames.empty(), "Empty stream should complete without rows");

    // The overlong line crosses a read-block boundary and is followed by a valid EOF record.
    std::istringstream mixed{
        "\xEF\xBB\xBF(1700000000.123456789) can0 123#A501\r\n\r\n"
        "(0.000000) can0 123##401\n"
        "(0.000000) can0 800#\n" + std::string(200'000, 'X') + "\n"
        "(1700000000.123456) Bus-1 00000123#ff"};
    const auto report = io::import_candump(mixed, collect);
    require(report.status == ImportStatus::completed && report.progress.lines == 6
            && report.progress.accepted == 2 && report.progress.malformed == 3
            && report.progress.unsupported == 1 && frames.size() == 2, "Mixed counts and framing");
    require(frames[0].line_number == 1 && frames[1].line_number == 6, "Physical order and line numbers");
    require(frames[0].frame.timestamp.count() == 1'700'000'000'123'456'789
            && frames[1].frame.timestamp.count() == 1'700'000'000'123'456'000
            && frames[0].frame.id == frames[1].frame.id
            && frames[0].frame.id_format == core::CanIdFormat::standard
            && frames[1].frame.id_format == core::CanIdFormat::extended
            && frames[1].frame.interface_name == "Bus-1" && frames[1].frame.payload[0] == 0xFF,
            "Timestamps, interface, ID formats and payload must survive import");
    require(report.diagnostics.size() == 4 && std::get<io::CandumpDiagnostic>(report.diagnostics[0]).line_number == 2
            && std::get<io::CandumpDiagnostic>(report.diagnostics[0]).issue == io::CandumpIssue::empty_line
            && std::get<io::CandumpDiagnostic>(report.diagnostics[1]).issue == io::CandumpIssue::can_fd
            && std::get<io::CandumpDiagnostic>(report.diagnostics[3]).line_number == 5
            && std::get<io::CandumpDiagnostic>(report.diagnostics[3]).issue == io::CandumpIssue::line_too_long,
            "Diagnostics and source lines");

    std::istringstream bad_lines{"\n\n\n"};
    const auto bounded = io::import_candump(bad_lines, {}, {}, {.diagnostics = 1});
    require(bounded.diagnostics.size() == 1 && bounded.progress.malformed == 3
            && std::get<io::CandumpDiagnostic>(bounded.diagnostics.front()).line_number == 1, "Cap details, not totals");

    std::istringstream diagnostics_limit{std::string(io::import_max_diagnostics + 1, '\n')
                                         + "(0.000000) can0 123#R\n"};
    const auto diagnostic_report = io::import_candump(diagnostics_limit, {});
    require(diagnostic_report.status == ImportStatus::completed
            && diagnostic_report.diagnostics.size() == io::import_max_diagnostics
            && std::get<io::CandumpDiagnostic>(diagnostic_report.diagnostics.back()).line_number == io::import_max_diagnostics
            && diagnostic_report.progress.malformed == io::import_max_diagnostics + 1
            && diagnostic_report.progress.unsupported == 1, "Production diagnostic cap and complete counters");

    std::istringstream overlong_eof{std::string(io::candump_max_line_bytes + 1, 'X')};
    const auto long_last = io::import_candump(overlong_eof, {});
    require(long_last.progress.lines == 1 && long_last.diagnostics.size() == 1
            && std::get<io::CandumpDiagnostic>(long_last.diagnostics.front()).issue == io::CandumpIssue::line_too_long,
            "Overlong final line without LF");

    std::istringstream too_many{std::string(sample) + std::string(sample)};
    const auto capped = io::import_candump(too_many, {}, {}, {.frames = 1});
    require(capped.status == ImportStatus::frame_limit && capped.progress.accepted == 1,
            "Frame limit reports failure instead of truncating");

    std::istringstream too_large{std::string(sample)};
    require(io::import_candump(too_large, {}, {}, {.bytes = 3}).status == ImportStatus::file_limit,
            "The stream enforces the byte limit without file metadata");

    class BrokenBuffer : public std::streambuf {
        std::streamsize xsgetn(char*, std::streamsize) override { throw std::ios_base::failure("read failed"); }
    } broken;
    std::istream failing{&broken};
    failing.exceptions(std::ios_base::badbit);
    require(io::import_candump(failing, {}).status == ImportStatus::read_error, "Read error classification");

    std::stop_source stop;
    std::istringstream to_cancel{std::string(sample)};
    io::ImportCallbacks interrupt{{}, [&stop](const auto& progress) {
        if (progress.bytes_read != 0) {
            stop.request_stop();
        }
    }};
    require(io::import_candump(to_cancel, interrupt, stop.get_token()).status == ImportStatus::cancelled,
            "Cancellation after a progress update");
}

void check_drop_count_limit()
{
    // The final retained notice and following issues straddle the production detail limit.
    std::string text(io::import_max_diagnostics - 2, '\n');
    text += "DROPCOUNT: dropped 7 CAN frames on 'can0' socket (total drops 1)\n";
    text += "DROPCOUNT: dropped 1 CAN frame on 'can1' socket (total drops 42)\n";
    text += "(0.000000) can1 123#R\n";
    text += "DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 2)\n";
    text += "DROPCOUNT: broken\n";
    text += "(0.000000) can0 123#01";
    for (auto limit : {std::size_t{0}, io::import_max_diagnostics + 10}) {
        std::istringstream input{text};
        io::FrameBatch accepted;
        const auto report = io::import_candump(input, {[&](io::FrameBatch batch) {
            accepted = std::move(batch);
            return true;
        }, {}}, {}, {.diagnostics = limit});
        require(report.status == ImportStatus::completed && report.progress.lines == io::import_max_diagnostics + 4
                && report.progress.accepted == 1 && report.progress.malformed == io::import_max_diagnostics - 1
                && report.progress.unsupported == 1 && report.progress.drop_count_notices == 3
                && accepted.size() == 1 && accepted[0].line_number == report.progress.lines, "Mixed line totals");
        require(report.diagnostics.size() == std::min(limit, io::import_max_diagnostics), "Shared detail bound");
        if (limit) {
            const auto& first = std::get<io::CandumpDropCount>(report.diagnostics.at(io::import_max_diagnostics - 2));
            const auto& last = std::get<io::CandumpDropCount>(report.diagnostics.back());
            require(first.line_number == io::import_max_diagnostics - 1 && first.socket_name == "can0"
                    && first.increment() == 7 && first.total() == 1 && last.line_number == io::import_max_diagnostics
                    && last.socket_name == "can1" && last.increment() == 1 && last.total() == 42, "Retained notices");
        }
    }
}

void check_file()
{
    TestFile file;
    require(io::import_candump(file.path, {}).status == ImportStatus::not_found, "Missing file");
    require(io::import_candump(file.dir, {}).status == ImportStatus::not_regular_file, "Directory rejection");
    file.write({});
    application::ImportSession session;
    require(session.start(file.path), "Start zero-byte Unicode file");
    auto empty = wait(session);
    require(empty.log && empty.log->size() == 0 && empty.report.progress.total_bytes == 0,
            "An empty file is an empty completed log");

    file.write(sample);
    require(io::import_candump(file.path, {}, {}, {.bytes = 1}).status == ImportStatus::file_limit,
            "Oversize file must fail before reading");
    require(session.start(file.path), "Start Unicode file");
    require(!session.start(file.path), "Reject overlapping import");
    auto complete = wait(session);
    require(complete.path == file.path && complete.log && complete.log->size() == 1
            && complete.log->at(0).frame.payload_size == 8
            && complete.report.progress.bytes_read == sample.size()
            && complete.report.progress.total_bytes == sample.size(), "Completed Unicode-path import");

#ifdef _WIN32
    const HANDLE locked = CreateFileW(file.path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    require(locked != INVALID_HANDLE_VALUE, "Could not lock the fixture");
    const auto inaccessible = io::import_candump(file.path, {});
    CloseHandle(locked);
    require(inaccessible.status == ImportStatus::access_denied, "Exclusively locked file classification");
#endif

    require(session.start(file.path), "Start repeat import");
    session.cancel();
    const auto cancelled = wait(session);
    require(cancelled.report.status == ImportStatus::cancelled && !cancelled.log,
            "Cancelled import must not publish a log");

    require(session.start(file.path, {.frames = 0}), "Start limited import after cancellation");
    const auto failed = wait(session);
    require(failed.report.status == ImportStatus::frame_limit && !failed.log
            && complete.log->size() == 1, "Failed import has no provisional log and prior result survives");
    {
        std::ifstream original(file.path, std::ios::binary);
        const std::string unchanged{std::istreambuf_iterator<char>(original), {}};
        require(unchanged == sample, "Input was altered");
    }

    file.generate(5 * io::import_batch_frames);
    require(session.start(file.path), "Start import with a prior completed log");
    require(wait_for_activity(session, application::ImportActivity::waiting_for_consumer, 5s),
            "Wait until the fifth batch is blocked before truncating");
    file.write({});
    const auto changed = wait(session);
    require(changed.report.status == ImportStatus::size_changed && !changed.log
            && complete.log->size() == 1 && complete.log->at(0).frame.id == 0x123,
            "A size change must not publish a provisional log or invalidate the prior result");
}

void check_file_size_at_completion()
{
    TestFile file;
    const std::string original = "(1700000000.123456) can0 123#01020304\n"
                                 "(1700000000.123457) can1 124#05060708";
    for (const bool truncate : {false, true}) {
        file.write(original);
        bool changed{};
        const auto report = io::import_candump(file.path, {{}, [&](const auto& progress) {
            if (!changed && progress.bytes_read == original.size()) {
                if (truncate) {
                    file.write({});
                } else {
                    std::ofstream extension(file.path, std::ios::binary | std::ios::app);
                    extension << '\n' << sample;
                    extension.close();
                    require(static_cast<bool>(extension), "Could not append to the open fixture");
                }
                changed = true;
            }
        }});
        require(changed && report.status == ImportStatus::size_changed,
                truncate ? "Late truncation after the last read must fail"
                         : "Late append after the last read must fail");
    }

    // Exactly one read block. The subsequent read reports EOF, then the final callback alters the file.
    constexpr std::size_t block_bytes = 64 * 1024;
    file.write(std::string(block_bytes - original.size() - 1, ' ') + '\n' + original);
    bool handed_off{};
    const auto eof = io::import_candump(file.path, {[&](const io::FrameBatch& batch) {
        require(batch.size() == 2 && !handed_off, "Expected one provisional batch at EOF");
        handed_off = true;
        file.write({});
        return true;
    }, {}});
    require(handed_off && eof.progress.bytes_read == block_bytes && eof.status == ImportStatus::size_changed,
            "A change during final batch handoff must prevent completion");

    file.write(original);
    std::size_t delivered{};
    const auto stable = io::import_candump(file.path, {[&](const io::FrameBatch& batch) {
        delivered += batch.size();
        return true;
    }, {}});
    require(stable.status == ImportStatus::completed && delivered == 2
            && stable.progress.total_bytes == original.size(), "Unchanged file must complete");
}

std::size_t peak_working_set()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        return memory.PeakWorkingSetSize;
    }
#endif
    return 0;
}

void check_load()
{
    constexpr unsigned count = io::import_max_frames;
    TestFile file;
    file.generate(count);
    const auto before = peak_working_set();
    const auto start = std::chrono::steady_clock::now();
    application::ImportSession session;
    require(session.start(file.path), "Start load file");
    const auto outcome = wait(session);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    const auto peak = peak_working_set();
    require(outcome.report.status == ImportStatus::completed && outcome.log
            && outcome.log->size() == count && outcome.report.progress.lines == count
            && outcome.report.progress.malformed == 0 && outcome.report.progress.unsupported == 0,
            "All load frames arrive once");
    for (unsigned i = 0; i < count; ++i) {
        const auto& record = outcome.log->at(i);
        const auto& frame = record.frame;
        std::uint64_t payload{};
        for (const auto byte : frame.payload) {
            payload = (payload << 8) | byte;
        }
        const bool extended = i % 2 != 0;
        if (record.line_number != i + 1 || frame.timestamp.count() != test::timestamp_base + i * test::timestamp_step
            || frame.id_format != (extended ? core::CanIdFormat::extended : core::CanIdFormat::standard)
            || frame.interface_name != (extended ? "can1" : "can0") || frame.id != test::id_at(i)
            || frame.payload_size != 8 || payload != test::payload_at(i)) {
            throw std::runtime_error("Distinct-frame integrity failure at row " + std::to_string(i + 1));
        }
    }
    std::cout << "Synthetic import: " << count << " frames, " << outcome.report.progress.bytes_read
              << " bytes, " << elapsed.count() << " ms";
    if (before && peak >= before) {
        const auto delta = peak - before;
        std::cout << ", peak working set increase " << delta << " bytes";
        require(delta <= 512ULL * 1024 * 1024, "Import memory target exceeded");
    }
    std::cout << '\n';

    require(session.start(file.path), "Start load file again");
    require(wait_for_activity(session, application::ImportActivity::waiting_for_consumer, 5s),
            "Producer must be waiting on a full queue");
    const auto cancel_start = std::chrono::steady_clock::now();
    session.cancel();
    require(wait_for_activity(session, application::ImportActivity::finished, 1s),
            "Stop must wake the producer without draining a batch");
    const auto cancelled = wait(session);
    require(cancelled.report.status == ImportStatus::cancelled && !cancelled.log
            && std::chrono::steady_clock::now() - cancel_start <= 1s, "Cancel under backpressure");

    {
        std::ofstream append(file.path, std::ios::binary | std::ios::app);
        append << sample;
        append.close();
        require(static_cast<bool>(append), "Could not add one frame over the production limit");
    }
    require(session.start(file.path), "Start frame limit test");
    const auto over_limit = wait(session);
    require(over_limit.report.status == ImportStatus::frame_limit && over_limit.report.progress.accepted == count
            && !over_limit.log && outcome.log->size() == count, "Frame limit + 1 must reject the whole new set");
}

void check_byte_limit()
{
    TestFile file;
    file.write({});
    std::filesystem::resize_file(file.path, io::import_max_bytes);
    std::stop_source stop;
    const auto at_limit = io::import_candump(file.path, {{}, [&](const auto&) {
        stop.request_stop(); // Avoid reading a 512 MiB zero-filled fixture after it passes the size gate.
    }}, stop.get_token());
    require(at_limit.status == ImportStatus::cancelled && at_limit.progress.total_bytes == io::import_max_bytes
            && at_limit.progress.bytes_read == 0, "Production file limit must allow exact size");

    std::filesystem::resize_file(file.path, io::import_max_bytes + 1);
    const auto too_large = io::import_candump(file.path, {});
    require(too_large.status == ImportStatus::file_limit
            && too_large.progress.total_bytes == io::import_max_bytes + 1
            && too_large.progress.bytes_read == 0, "Production file limit + 1 must fail before reading");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--load") {
            check_load();
        } else {
            check_stream();
            check_drop_count_limit();
            check_file();
            check_file_size_at_completion();
            check_byte_limit();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
