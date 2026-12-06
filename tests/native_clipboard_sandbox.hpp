#pragma once

#include <windows.h>

#include <filesystem>

namespace adw::test {

inline bool in_clipboard_sandbox()
{
    // Secondary guard. Isolation is configured by the host's .wsb launcher.
    wchar_t user[64]{};
    DWORD size = 64;
    if (!GetUserNameW(user, &size) || _wcsicmp(user, L"WDAGUtilityAccount") != 0) {
        return false;
    }
    wchar_t image[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, image, MAX_PATH);
    return length != 0 && length < MAX_PATH
        && _wcsicmp(std::filesystem::path(image).parent_path().c_str(), L"C:\\ADWClipboardAcceptance") == 0;
}

} // namespace adw::test
