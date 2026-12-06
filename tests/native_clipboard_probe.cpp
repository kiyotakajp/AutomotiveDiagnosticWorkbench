#include "native_clipboard_sandbox.hpp"

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>

namespace {

struct Clipboard {
    ~Clipboard() { CloseClipboard(); }
};

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

int print_text(HANDLE handle)
{
    static_assert(sizeof(wchar_t) == 2);
    const auto capacity = std::min(GlobalSize(handle) / sizeof(wchar_t), SIZE_T{65537});
    const auto* text = static_cast<const wchar_t*>(GlobalLock(handle));
    if (!text) {
        return fail("Could not lock the CF_UNICODETEXT data.");
    }
    const auto* end = std::find(text, text + capacity, L'\0');
    const bool terminated = end != text + capacity;
    const bool binary = _setmode(_fileno(stdout), _O_BINARY) != -1;
    if (terminated && binary) {
        const auto bytes = static_cast<std::streamsize>(end - text) * static_cast<std::streamsize>(sizeof(wchar_t));
        std::cout.write(reinterpret_cast<const char*>(text), bytes);
        std::cout.flush();
    }
    GlobalUnlock(handle);
    return terminated && binary && std::cout ? 0 : fail("Could not read and emit complete UTF-16 text.");
}

} // namespace

int main(int argc, char** argv)
{
    if (!adw::test::in_clipboard_sandbox()) {
        return fail("Clipboard reader requires the ADW Windows Sandbox package.");
    }
    if (argc != 2) {
        return fail("Expected the Windows Clipboard sequence number from before Ctrl+C.");
    }
    try {
        std::size_t parsed{};
        const auto before = std::stoul(argv[1], &parsed);
        if (argv[1][parsed] != '\0') {
            return fail("Invalid Clipboard sequence number.");
        }
        const auto deadline = GetTickCount64() + 2500;
        for (;;) {
            if (OpenClipboard(nullptr)) {
                const Clipboard locked;
                // Request the format first. Windows can defer the sequence update until rendering.
                const auto handle = GetClipboardData(CF_UNICODETEXT);
                if (GetClipboardSequenceNumber() != before) {
                    return handle ? print_text(handle) : fail("Clipboard changed without CF_UNICODETEXT.");
                }
            }
            if (GetTickCount64() >= deadline) {
                return fail("Timed out waiting for new CF_UNICODETEXT after Ctrl+C.");
            }
            Sleep(15);
        }
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}
