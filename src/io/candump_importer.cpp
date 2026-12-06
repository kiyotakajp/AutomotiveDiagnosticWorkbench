#include <adw/io/candump_importer.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <istream>
#include <memory>
#include <span>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <share.h>
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace adw::io {
namespace {

ImportStatus open_failure(std::error_code error)
{
    if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) {
        return ImportStatus::not_found;
    }
    if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted) {
        return ImportStatus::access_denied;
    }
    return ImportStatus::open_error;
}

using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;

File open_read_only(const std::filesystem::path& path)
{
#ifdef _WIN32
    return File{_wfsopen(path.c_str(), L"rb", _SH_DENYNO), &std::fclose};
#else
    return File{std::fopen(path.c_str(), "rb"), &std::fclose};
#endif
}

std::optional<std::uint64_t> open_file_size(std::FILE* file)
{
#ifdef _WIN32
    const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file)));
    LARGE_INTEGER size{};
    if (handle == INVALID_HANDLE_VALUE || !GetFileSizeEx(handle, &size)) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(size.QuadPart);
#else
    struct stat info{};
    if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode)) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(info.st_size);
#endif
}

struct BlockRead {
    std::size_t count;
    bool eof;
    bool failed;
};

BlockRead read_block(std::istream& input, std::span<char> block)
{
    try {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
    } catch (const std::ios_base::failure&) {
        // EOF can throw too when the caller has enabled the stream's exception mask.
        if (input.bad() || !input.eof()) {
            return {0, false, true};
        }
    }
    return {static_cast<std::size_t>(input.gcount()), input.eof(), input.bad() || (input.fail() && !input.eof())};
}

BlockRead read_block(std::FILE* input, std::span<char> block)
{
    const auto count = std::fread(block.data(), 1, block.size(), input);
    return {count, std::feof(input) != 0, std::ferror(input) != 0};
}

class Reader {
public:
    Reader(const ImportCallbacks& callbacks, std::stop_token stop, const ImportLimits& limits,
           std::optional<std::uint64_t> total_bytes)
        : callbacks_(callbacks), stop_(stop), limits_{std::min(limits.frames, import_max_frames),
              std::min(limits.diagnostics, import_max_diagnostics), std::min(limits.bytes, import_max_bytes)}
    {
        report_.progress.total_bytes = total_bytes;
    }

    template <typename Input>
    ImportReport read(Input&& input)
    {
        publish_progress();
        if (report_.progress.total_bytes > limits_.bytes) {
            return finish(ImportStatus::file_limit);
        }

        std::array<char, 64 * 1024> block;
        while (!stop_.stop_requested()) {
            const auto [count, eof, failed] = read_block(input, block);
            if (stop_.stop_requested()) {
                break;
            }
            if (failed) {
                return finish(ImportStatus::read_error);
            }
            if (count > limits_.bytes - report_.progress.bytes_read) {
                return finish(ImportStatus::file_limit);
            }
            report_.progress.bytes_read += count;
            if (const auto status = consume({block.data(), count}); status != ImportStatus::completed) {
                return finish(status);
            }
            publish_progress();
            if (eof) {
                return finish_at_eof();
            }
        }
        return finish(ImportStatus::cancelled);
    }

private:
    ImportReport finish(ImportStatus status)
    {
        report_.status = status;
        return std::move(report_);
    }

    ImportReport finish_at_eof()
    {
        if (stop_.stop_requested()) {
            return finish(ImportStatus::cancelled);
        }
        const auto& progress = report_.progress;
        if (progress.total_bytes && *progress.total_bytes != progress.bytes_read) {
            return finish(ImportStatus::size_changed);
        }
        if (line_size_ || overlong_) {
            if (const auto status = end_line(); status != ImportStatus::completed) {
                return finish(status);
            }
        }
        return finish(send_batch() && !stop_.stop_requested() ? ImportStatus::completed
                                                              : ImportStatus::cancelled);
    }

    ImportStatus consume(std::string_view block)
    {
        while (!block.empty()) {
            if (stop_.stop_requested()) {
                return ImportStatus::cancelled;
            }
            const auto end = block.find('\n');
            const auto part = block.substr(0, end);
            if (!overlong_) {
                if (part.size() > line_.size() - line_size_) {
                    overlong_ = true;
                } else {
                    std::copy(part.begin(), part.end(), line_.data() + line_size_);
                    line_size_ += part.size();
                }
            }
            if (end == std::string_view::npos) {
                break;
            }
            if (const auto status = end_line(); status != ImportStatus::completed) {
                return status;
            }
            block.remove_prefix(end + 1);
        }
        return ImportStatus::completed;
    }

    ImportStatus end_line()
    {
        const auto number = ++report_.progress.lines;
        auto result = overlong_ ? CandumpLineResult{CandumpDiagnostic{number, CandumpIssue::line_too_long}}
                                : parse_candump_line({line_.data(), line_size_}, number);
        line_size_ = 0;
        overlong_ = false;

        if (auto* frame = std::get_if<ParsedCandumpFrame>(&result)) {
            if (report_.progress.accepted == limits_.frames) {
                return ImportStatus::frame_limit;
            }
            ++report_.progress.accepted;
            if (callbacks_.on_frames) {
                if (batch_.empty()) {
                    batch_.reserve(std::min(import_batch_frames, limits_.frames - report_.progress.accepted + 1));
                }
                batch_.push_back(std::move(*frame));
                if (batch_.size() == import_batch_frames && !send_batch()) {
                    return ImportStatus::cancelled;
                }
            }
        } else if (auto* notice = std::get_if<CandumpDropCount>(&result)) {
            ++report_.progress.drop_count_notices;
            retain_detail(std::move(*notice));
        } else {
            const auto diagnostic = std::get<CandumpDiagnostic>(result);
            if (diagnostic.kind() == CandumpIssueKind::unsupported) {
                ++report_.progress.unsupported;
            } else {
                ++report_.progress.malformed;
            }
            retain_detail(diagnostic);
        }
        return ImportStatus::completed;
    }

    void retain_detail(auto&& detail)
    {
        if (report_.diagnostics.size() < limits_.diagnostics) {
            report_.diagnostics.emplace_back(std::forward<decltype(detail)>(detail));
        }
    }

    bool send_batch()
    {
        if (stop_.stop_requested()) {
            return false;
        }
        return batch_.empty() || callbacks_.on_frames(std::exchange(batch_, {}));
    }

    void publish_progress() const
    {
        if (callbacks_.on_progress) {
            callbacks_.on_progress(report_.progress);
        }
    }

    const ImportCallbacks& callbacks_;
    std::stop_token stop_;
    ImportLimits limits_;
    ImportReport report_;
    FrameBatch batch_;
    std::array<char, candump_max_line_bytes> line_{};
    std::size_t line_size_{};
    bool overlong_{};
};

} // namespace

ImportReport import_candump(std::istream& input, const ImportCallbacks& callbacks,
                            std::stop_token stop, const ImportLimits& limits)
{
    return Reader{callbacks, stop, limits, std::nullopt}.read(input);
}

ImportReport import_candump(const std::filesystem::path& path, const ImportCallbacks& callbacks,
                            std::stop_token stop, const ImportLimits& limits)
{
    if (stop.stop_requested()) {
        return {.status = ImportStatus::cancelled};
    }
    std::error_code error;
    const auto info = std::filesystem::status(path, error);
    if (error) {
        return {.status = open_failure(error)};
    }
    if (!std::filesystem::exists(info)) {
        return {.status = ImportStatus::not_found};
    }
    if (!std::filesystem::is_regular_file(info)) {
        return {.status = ImportStatus::not_regular_file};
    }
    errno = 0;
    const auto input = open_read_only(path);
    if (!input) {
        return {.status = open_failure({errno, std::generic_category()})};
    }
    const auto size = open_file_size(input.get());
    if (!size) {
        return {.status = ImportStatus::open_error};
    }

    auto report = Reader{callbacks, stop, limits, size}.read(input.get());
    if (report.status == ImportStatus::completed) {
        // Do this after the final callback, which may have waited for a free queue slot.
        const auto final_size = open_file_size(input.get());
        if (stop.stop_requested()) {
            report.status = ImportStatus::cancelled;
        } else if (!final_size) {
            report.status = ImportStatus::read_error;
        } else if (final_size != size) {
            report.status = ImportStatus::size_changed;
        }
    }
    return report;
}

} // namespace adw::io
