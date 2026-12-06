#include "export_file.hpp"

#include <random>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace adw::io::detail {
namespace {

#ifdef _WIN32
using Handle = HANDLE;
const Handle invalid_handle = INVALID_HANDLE_VALUE;

std::error_code last_error()
{
    const auto error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
        return std::make_error_code(std::errc::file_exists);
    }
    if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL) {
        return std::make_error_code(std::errc::no_space_on_device);
    }
    return {static_cast<int>(error), std::system_category()};
}
#else
using Handle = int;
constexpr Handle invalid_handle = -1;

std::error_code last_error()
{
    return {errno, std::generic_category()};
}
#endif

class NativeExportFile final : public ExportFile {
public:
    ~NativeExportFile() override { (void)cleanup(); }

    std::error_code create(const std::filesystem::path& destination) override
    {
        const auto parent = destination.parent_path();
        const auto first = destination.filename().native().front();
        const char* prefix = first == 'a' || first == 'A' ? "bdw-export-" : "adw-export-";
        std::random_device random;
        for (int attempt = 0; attempt < 64; ++attempt) {
            auto candidate = parent / (prefix + std::to_string(random()) + "-" + std::to_string(random()) + ".tmp");
#ifdef _WIN32
            handle_ = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL, nullptr);
#else
            handle_ = ::open(candidate.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
            if (handle_ != invalid_handle) {
                temporary_ = std::move(candidate);
                return {};
            }
            const auto error = last_error();
            if (error != std::errc::file_exists) {
                return error;
            }
        }
        return std::make_error_code(std::errc::file_exists);
    }

    std::error_code write(std::string_view bytes) override
    {
        while (!bytes.empty()) {
#ifdef _WIN32
            DWORD count{};
            if (!WriteFile(handle_, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)) {
                return last_error();
            }
#else
            const auto count = ::write(handle_, bytes.data(), bytes.size());
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return last_error();
            }
#endif
            if (count == 0) {
                return std::make_error_code(std::errc::io_error);
            }
            bytes.remove_prefix(static_cast<std::size_t>(count));
        }
        return {};
    }

    std::error_code flush() override
    {
#ifdef _WIN32
        return FlushFileBuffers(handle_) ? std::error_code{} : last_error();
#else
        while (::fsync(handle_) != 0) {
            if (errno != EINTR) {
                return last_error();
            }
        }
        return {};
#endif
    }

    std::error_code close() noexcept override
    {
        if (handle_ == invalid_handle) {
            return {};
        }
#ifdef _WIN32
        if (!CloseHandle(handle_)) {
            return last_error();
        }
        handle_ = invalid_handle;
#else
        const auto handle = std::exchange(handle_, invalid_handle);
        if (::close(handle) != 0) {
            return last_error();
        }
#endif
        return {};
    }

    std::error_code publish(const std::filesystem::path& destination) override
    {
#ifdef _WIN32
        // Same-directory move. Leaving both replace and copy flags unset is part of the contract.
        if (!MoveFileExW(temporary_.c_str(), destination.c_str(), 0)) {
            return last_error();
        }
        temporary_.clear();
#else
        // The new name is created exclusively; the staging name is removed by cleanup().
        if (::link(temporary_.c_str(), destination.c_str()) != 0) {
            return last_error();
        }
#endif
        return {};
    }

    std::error_code cleanup() noexcept override
    {
        const auto close_error = close();
        if (temporary_.empty()) {
            return close_error;
        }
#ifdef _WIN32
        if (!DeleteFileW(temporary_.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            return last_error();
        }
#else
        if (::unlink(temporary_.c_str()) != 0 && errno != ENOENT) {
            return last_error();
        }
#endif
        temporary_.clear();
        return close_error;
    }

private:
    std::filesystem::path temporary_;
    Handle handle_{invalid_handle};
};

} // namespace

std::unique_ptr<ExportFile> make_export_file()
{
    return std::make_unique<NativeExportFile>();
}

} // namespace adw::io::detail
