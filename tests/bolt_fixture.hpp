#pragma once

#include <filesystem>

namespace adw::test {
void require_bolt_fixture(const std::filesystem::path& profile, const std::filesystem::path& capture);
}
