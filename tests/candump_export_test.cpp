#include <adw/io/candump_exporter.hpp>
#include <adw/io/candump_importer.hpp>

#include "export_file.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <span>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace adw;
using io::ExportFrameIssue;
using io::ExportStatus;
using namespace std::chrono_literals;

#define CHECK(...) do { if (!(__VA_ARGS__)) { throw std::runtime_error(std::to_string(__LINE__) + ": " + #__VA_ARGS__); } } while (false)

struct Workspace {
    Workspace()
    {
        std::random_device random;
        const auto parent = fs::temp_directory_path();
        for (int attempt = 0; attempt < 64; ++attempt) {
            auto candidate = parent / ("adw-export-test-" + std::to_string(random()) + "-" + std::to_string(random()));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("Could not create fixture directory");
    }

    ~Workspace()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

std::string read(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    CHECK(input.is_open());
    return {std::istreambuf_iterator<char>(input), {}};
}

void put(const fs::path& path, std::string_view content)
{
    std::ofstream file(path, std::ios::binary);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    file.close();
    CHECK(file);
}

core::CanFrame frame(core::CanTimestamp time, std::string name, std::uint32_t id,
    core::CanIdFormat format, std::initializer_list<std::uint8_t> payload)
{
    core::CanFrame result{time, std::move(name), id, format};
    std::ranges::copy(payload, result.payload.begin());
    result.payload_size = payload.size();
    return result;
}

core::FrameSequence sequence(std::span<const core::CanFrame> frames)
{
    return {frames.size(), [frames](core::FrameIndex index) -> const core::CanFrame& { return frames[index]; }};
}

void equal_frame(const core::CanFrame& actual, const core::CanFrame& expected)
{
    CHECK(actual.timestamp == expected.timestamp);
    CHECK(actual.interface_name == expected.interface_name && actual.id == expected.id);
    CHECK(actual.id_format == expected.id_format && actual.payload_size == expected.payload_size);
    CHECK(std::ranges::equal(std::span(actual.payload).first(actual.payload_size),
        std::span(expected.payload).first(expected.payload_size)));
}

void verify_import(const fs::path& path, const core::FrameSequence& frames)
{
    std::size_t row{};
    const auto report = io::import_candump(path, {
        .on_frames = [&](const io::FrameBatch& batch) {
            for (const auto& parsed : batch) {
                CHECK(row < frames.size);
                CHECK(parsed.line_number == row + 1);
                equal_frame(parsed.frame, frames.at(static_cast<core::FrameIndex>(row++)));
            }
            return true;
        },
    });
    CHECK(report.status == io::ImportStatus::completed);
    CHECK(row == frames.size && report.progress.accepted == row && report.progress.lines == row);
    CHECK(report.progress.malformed == 0 && report.progress.unsupported == 0);
}

void round_trip()
{
    using enum core::CanIdFormat;
    const auto t = 1'700'000'000'123'456'780ns;
    const core::CanFrame frames[] = {
        frame(t, "can0", 0x123, standard, {}),
        frame(t + 1ns, "can0", 0x123, extended, {0, 1, 0x7F, 0x80, 0xFE, 0xFF, 0xAA, 0x55}),
        frame(t + 1ns, "vcan1", 0x7FF, standard, {0}),
        frame(0ns, "can0", 0, standard, {0xAB}),
        frame(core::CanTimestamp::max(), "Interface123456", 0x1FFFFFFF, extended, {1, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}),
    };
    Workspace dir;
    const auto unicode = dir.path / fs::path(u8"出力_кадры");
    CHECK(fs::create_directory(unicode));
    const auto result = unicode / fs::path(u8"書き出し_лог.candump");
    CHECK(io::export_candump(result, sequence(frames)).status == ExportStatus::completed);
    CHECK(read(result) == read("can-export.candump"));
    verify_import(result, sequence(frames));
    const auto original = read(result);
    CHECK(io::export_candump(result, sequence(std::span(frames).first(1))).status == ExportStatus::destination_exists);
    CHECK(read(result) == original);

    const auto empty = dir.path / "empty.candump";
    const auto empty_report = io::export_candump(empty, {});
    CHECK(empty_report.status == ExportStatus::completed && fs::file_size(empty) == 0);
    CHECK(empty_report.progress.frames == 0 && empty_report.progress.bytes == 0 && !empty_report.cleanup_error);
    verify_import(empty, {});
    const auto one = dir.path / "one.candump";
    CHECK(io::export_candump(one, sequence(std::span(frames).first(1))).status == ExportStatus::completed);
    CHECK(read(one) == "(1700000000.123456780) can0 123#\n");
    verify_import(one, sequence(std::span(frames).first(1)));

    std::vector<core::CanFrame> every_length;
    for (std::size_t length = 0; length <= 8; ++length) {
        auto value = frames[1];
        value.payload_size = length;
        every_length.push_back(std::move(value));
    }
    const auto lengths = dir.path / "lengths.candump";
    CHECK(io::export_candump(lengths, sequence(every_length)).status == ExportStatus::completed);
    verify_import(lengths, sequence(every_length));
}

void invalid_inputs()
{
    Workspace dir;
    const auto dest = dir.path / "invalid.candump";
    const auto good = frame(10ns, "can0", 0x123, core::CanIdFormat::standard, {0});
    const auto rejected = [&](const core::CanFrame& bad, ExportFrameIssue issue) {
        const core::CanFrame input[]{good, bad};
        const auto result = io::export_candump(dest, sequence(input));
        CHECK(result.status == ExportStatus::invalid_frame && result.invalid);
        CHECK(result.invalid->position == 2 && result.invalid->issue == issue && !result.cleanup_error);
        CHECK(fs::is_empty(dir.path));
    };
    auto bad = good;
    bad.id = 0x800;
    rejected(bad, ExportFrameIssue::identifier);
    bad.id_format = core::CanIdFormat::extended;
    bad.id = 0x20000000;
    rejected(bad, ExportFrameIssue::identifier);
    bad = good;
    bad.id_format = static_cast<core::CanIdFormat>(99);
    rejected(bad, ExportFrameIssue::id_format);
    bad = good;
    bad.payload_size = 9;
    rejected(bad, ExportFrameIssue::payload_length);
    for (const auto* name : {"", ".", "..", "not/can", "can:0", "can\t0", "can\n0", "interfaceTooLong"}) {
        bad = good;
        bad.interface_name = name;
        rejected(bad, ExportFrameIssue::interface_name);
    }
    bad = good;
    bad.interface_name = std::string{"can\0abc", 7};
    rejected(bad, ExportFrameIssue::interface_name);
    bad = good;
    bad.timestamp = -1ns;
    rejected(bad, ExportFrameIssue::timestamp);
    bad.timestamp = core::CanTimestamp::min();
    rejected(bad, ExportFrameIssue::timestamp);
    CHECK(io::export_candump({}, {}).status == ExportStatus::invalid_destination);
    CHECK(io::export_candump(dest, {1, {}}).status == ExportStatus::invalid_source);
    CHECK(io::export_candump(dest, {io::import_max_frames + 1, {}}).status == ExportStatus::frame_limit);
}

enum class Fault { permission, no_space, write, flush, close, publish, race, cancel_after_close };

struct FaultFile final : io::detail::ExportFile {
    FaultFile(Fault fault, std::stop_source& stop) : fault(fault), stop(stop) {}

    std::error_code create(const fs::path& path) override
    {
        if (fault == Fault::permission) {
            return std::make_error_code(std::errc::permission_denied);
        }
        return actual->create(path);
    }

    std::error_code write(std::string_view bytes) override
    {
        if (fault == Fault::write || fault == Fault::no_space) {
            CHECK(!actual->write(bytes.substr(0, bytes.size() / 2)));
            return std::make_error_code(fault == Fault::no_space ? std::errc::no_space_on_device : std::errc::io_error);
        }
        return actual->write(bytes);
    }

    std::error_code flush() override
    {
        return fault == Fault::flush ? std::make_error_code(std::errc::io_error) : actual->flush();
    }

    std::error_code close() noexcept override
    {
        const auto error = actual->close();
        if (fault == Fault::cancel_after_close) {
            stop.request_stop();
        }
        return !error && fault == Fault::close ? std::make_error_code(std::errc::io_error) : error;
    }

    std::error_code publish(const fs::path& path) override
    {
        publication_attempted = true;
        if (fault == Fault::race) {
            put(path, raced_contents);
        }
        return fault == Fault::publish ? std::make_error_code(std::errc::permission_denied) : actual->publish(path);
    }

    std::error_code cleanup() noexcept override { return actual->cleanup(); }

    static constexpr std::string_view raced_contents{"external\0file\n", 14};
    const Fault fault;
    std::stop_source& stop;
    std::unique_ptr<io::detail::ExportFile> actual = io::detail::make_export_file();
    bool publication_attempted{};
};

void file_failures()
{
    using enum ExportStatus;
    const core::CanFrame input[] = {frame(1ns, "can0", 1, core::CanIdFormat::standard, {0xAB})};
    const std::pair<Fault, ExportStatus> failure_cases[] = {
        {Fault::permission, create_error}, {Fault::no_space, write_error}, {Fault::write, write_error},
        {Fault::flush, flush_error}, {Fault::close, close_error}, {Fault::publish, publish_error},
        {Fault::race, destination_exists}, {Fault::cancel_after_close, cancelled},
    };
    for (const auto [fault, status] : failure_cases) {
        Workspace dir;
        const auto path = dir.path / "destination.candump";
        std::stop_source stop;
        FaultFile file(fault, stop);
        const auto result = io::detail::export_with_file(file, path, sequence(input), {stop.get_token()});
        CHECK(result.status == status && !result.cleanup_error);
        CHECK(file.publication_attempted == (fault == Fault::publish || fault == Fault::race));
        if (fault == Fault::no_space) {
            CHECK(result.error == std::errc::no_space_on_device);
        }
        if (fault == Fault::race) {
            CHECK(read(path) == FaultFile::raced_contents);
            CHECK(std::distance(fs::directory_iterator(dir.path), fs::directory_iterator{}) == 1);
        } else {
            CHECK(fs::is_empty(dir.path));
        }
    }
    Workspace dir;
    const auto missing = dir.path / "missing" / "destination.candump";
    CHECK(io::export_candump(missing, sequence(input)).status == create_error);
    const auto cancelled_dest = dir.path / "cancelled.candump";
    std::stop_source stop;
    const core::FrameSequence many{10'000, [&](core::FrameIndex) -> const core::CanFrame& { return input[0]; }};
    const auto cancelled_report = io::export_candump(cancelled_dest, many, {
        stop.get_token(), [&](io::ExportProgress written) { if (written.frames > 0) { stop.request_stop(); } },
    });
    CHECK(cancelled_report.status == cancelled && cancelled_report.progress.frames > 0
        && cancelled_report.progress.frames < many.size);
    CHECK(fs::is_empty(dir.path));
}

struct GeneratedLog {
    core::FrameSequence view(std::size_t length, core::FrameIndex stride)
    {
        return {length, [this, stride](core::FrameIndex row) -> const core::CanFrame& {
            const auto source = row * stride;
            current.timestamp = 1'700'000'000s + core::CanTimestamp{source * 997LL};
            current.id = source;
            current.payload[3] = static_cast<std::uint8_t>(source);
            return current;
        }};
    }
    core::CanFrame current = frame(0ns, "can0", 0, core::CanIdFormat::extended, {1,2,3,4,5,6,7,8});
};

void load()
{
    Workspace dir;
    for (const auto [count, stride] : {std::pair{100'000U, 1U}, {1'000'000U, 1U}, {1'000U, 997U}}) {
        const auto path = dir.path / ("load-" + std::to_string(count) + ".candump");
        GeneratedLog fixture;
        const auto input = fixture.view(count, stride);
        const auto start = std::chrono::steady_clock::now();
        const auto report = io::export_candump(path, input);
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        CHECK(report.status == ExportStatus::completed && !report.cleanup_error);
        CHECK(report.progress.frames == count && report.progress.bytes == fs::file_size(path));
        CHECK(report.progress.bytes == count * 54ULL);
        verify_import(path, input);
        std::cout << count << " frames, stride " << stride << ": " << report.progress.bytes
                  << " bytes, " << time << " ms (write + publish)\n";
    }
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)));
    std::cout << "Peak working set incl. round-trip: " << memory.PeakWorkingSetSize << " bytes\n";
    CHECK(memory.PeakWorkingSetSize < 64ULL * 1024 * 1024);
#endif
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--load") {
            load();
        } else {
            round_trip();
            invalid_inputs();
            file_failures();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
