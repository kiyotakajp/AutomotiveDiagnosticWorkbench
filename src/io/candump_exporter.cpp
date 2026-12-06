#include <adw/io/candump_exporter.hpp>

#include <adw/io/candump_importer.hpp>

#include "candump_fields.hpp"
#include "export_file.hpp"

#include <charconv>

namespace adw::io {
namespace {

constexpr std::int64_t ns_per_second = 1'000'000'000;
constexpr std::size_t maximum_line = 65; // Includes LF and the longest legal interface and timestamp.
constexpr std::size_t buffer_size = 64 * 1024;
constexpr std::string_view hex = "0123456789ABCDEF";

std::optional<ExportFrameIssue> validate(const core::CanFrame& frame)
{
    if (frame.timestamp.count() < 0) {
        return ExportFrameIssue::timestamp;
    }
    if (!detail::valid_interface(frame.interface_name)) {
        return ExportFrameIssue::interface_name;
    }
    switch (frame.id_format) {
    case core::CanIdFormat::standard:
        if (frame.id > 0x7FF) {
            return ExportFrameIssue::identifier;
        }
        break;
    case core::CanIdFormat::extended:
        if (frame.id > 0x1FFFFFFF) {
            return ExportFrameIssue::identifier;
        }
        break;
    default:
        return ExportFrameIssue::id_format;
    }
    if (frame.payload_size > frame.payload.size()) {
        return ExportFrameIssue::payload_length;
    }
    return std::nullopt;
}

char* fixed_digits(char* dest, std::uint32_t value, int width, unsigned base)
{
    for (int digit = width - 1; digit >= 0; --digit) {
        dest[digit] = hex[value % base];
        value /= base;
    }
    return dest + width;
}

char* format_frame(char* dest, const core::CanFrame& frame)
{
    const auto time = frame.timestamp.count();
    *dest++ = '(';
    dest = std::to_chars(dest, dest + 10, time / ns_per_second).ptr;
    *dest++ = '.';
    dest = fixed_digits(dest, static_cast<std::uint32_t>(time % ns_per_second), 9, 10);
    *dest++ = ')';
    *dest++ = ' ';
    dest = std::copy(frame.interface_name.begin(), frame.interface_name.end(), dest);
    *dest++ = ' ';
    dest = fixed_digits(dest, frame.id, frame.id_format == core::CanIdFormat::extended ? 8 : 3, 16);
    *dest++ = '#';
    for (std::size_t byte = 0; byte < frame.payload_size; ++byte) {
        dest = fixed_digits(dest, frame.payload[byte], 2, 16);
    }
    *dest++ = '\n';
    return dest;
}

ExportReport write_export(detail::ExportFile& file, const std::filesystem::path& path,
    const core::FrameSequence& frames, const ExportControl& control)
{
    using enum ExportStatus;
    if (control.stop.stop_requested()) {
        return {cancelled};
    }
    if (frames.size > import_max_frames) {
        return {frame_limit};
    }
    if (frames.size != 0 && !frames.at) {
        return {invalid_source};
    }
    const auto name = path.filename();
    if (name.empty() || name == "." || name == ".."
        || path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
        return {invalid_destination};
    }
#ifdef _WIN32
    if (name.native().find(L':') != std::wstring::npos) {
        return {invalid_destination};
    }
#endif
    std::error_code path_error;
    const auto destination = std::filesystem::absolute(path, path_error);
    if (path_error) {
        return {.status = invalid_destination, .error = path_error};
    }
    // Fast rejection for existing paths. Publication still checks exclusively in the filesystem.
    if (std::filesystem::exists(std::filesystem::symlink_status(destination, path_error))) {
        return {destination_exists};
    }
    if (const auto error = file.create(destination)) {
        return {.status = create_error, .error = error};
    }

    ExportProgress done;
    std::array<char, buffer_size> buffer;
    auto* next = buffer.data();
    std::size_t rows_in_buffer{};
    const auto drain = [&]() -> std::error_code {
        const auto size = static_cast<std::size_t>(next - buffer.data());
        if (const auto error = file.write({buffer.data(), size})) {
            return error;
        }
        done.bytes += size;
        done.frames += rows_in_buffer;
        next = buffer.data();
        rows_in_buffer = 0;
        if (control.progress) {
            control.progress(done);
        }
        return {};
    };
    for (std::size_t row = 0; row < frames.size; ++row) {
        if (control.stop.stop_requested()) {
            return {cancelled, done};
        }
        const auto& frame = frames.at(static_cast<core::FrameIndex>(row));
        if (const auto issue = validate(frame)) {
            return {invalid_frame, done, ExportFrameError{row + 1, *issue}};
        }
        if (buffer.data() + buffer.size() - next < maximum_line) {
            if (const auto error = drain()) {
                return {.status = write_error, .progress = done, .error = error};
            }
        }
        next = format_frame(next, frame);
        ++rows_in_buffer;
    }
    if (rows_in_buffer != 0) {
        if (const auto error = drain()) {
            return {.status = write_error, .progress = done, .error = error};
        }
    }
    if (control.stop.stop_requested()) {
        return {cancelled, done};
    }
    if (const auto error = file.flush()) {
        return {.status = flush_error, .progress = done, .error = error};
    }
    if (const auto error = file.close()) {
        return {.status = close_error, .progress = done, .error = error};
    }
    if (control.stop.stop_requested()) {
        return {cancelled, done};
    }
    if (const auto error = file.publish(destination)) {
        return {.status = error == std::errc::file_exists ? destination_exists : publish_error,
                .progress = done, .error = error};
    }
    return {completed, done};
}

} // namespace

ExportReport detail::export_with_file(ExportFile& file, const std::filesystem::path& destination,
    const core::FrameSequence& frames, const ExportControl& control)
{
    ExportReport result{ExportStatus::invalid_source};
    try {
        result = write_export(file, destination, frames, control);
    } catch (const std::bad_alloc&) {
        result.status = ExportStatus::resource_error;
    } catch (const std::system_error& error) {
        result.error = error.code();
    } catch (...) {
        // The source accessor or progress callback failed.
    }
    result.cleanup_error = file.cleanup();
    return result;
}

} // namespace adw::io
