#pragma once

#include <adw/io/candump_importer.hpp>
#include <QString>

namespace adw::desktop {
[[nodiscard]] QString importErrorMessage(io::ImportStatus status);
[[nodiscard]] QString dropCountSuffix(const io::ImportProgress& progress);
}
