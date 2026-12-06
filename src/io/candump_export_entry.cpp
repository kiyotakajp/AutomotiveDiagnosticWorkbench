#include "export_file.hpp"

#include <new>

namespace adw::io {

ExportReport export_candump(const std::filesystem::path& destination, const core::FrameSequence& frames,
    const ExportControl& control)
{
    try {
        auto file = detail::make_export_file();
        return detail::export_with_file(*file, destination, frames, control);
    } catch (const std::bad_alloc&) {
        return {ExportStatus::resource_error};
    }
}

} // namespace adw::io
