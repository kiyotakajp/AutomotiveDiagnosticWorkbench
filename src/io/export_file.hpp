#pragma once

#include <adw/io/candump_exporter.hpp>

#include <memory>

namespace adw::io::detail {

class ExportFile {
public:
    virtual ~ExportFile() = default;
    virtual std::error_code create(const std::filesystem::path& destination) = 0;
    virtual std::error_code write(std::string_view bytes) = 0;
    virtual std::error_code flush() = 0;
    virtual std::error_code close() noexcept = 0;
    virtual std::error_code publish(const std::filesystem::path& destination) = 0;
    virtual std::error_code cleanup() noexcept = 0;
};

std::unique_ptr<ExportFile> make_export_file();

// Used by the native exporter and by tests that inject a failure in a particular operation.
[[nodiscard]] ExportReport export_with_file(ExportFile& file, const std::filesystem::path& destination,
    const core::FrameSequence& frames, const ExportControl& control = {});

} // namespace adw::io::detail
