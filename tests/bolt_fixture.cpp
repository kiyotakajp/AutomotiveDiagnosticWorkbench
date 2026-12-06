#include "bolt_fixture.hpp"
#include "bolt_fixture_paths.hpp"

#include <stdexcept>

#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;
#endif

namespace adw::test {

void require_bolt_fixture(const std::filesystem::path& profile, const std::filesystem::path& capture)
{
    namespace fs = std::filesystem;
    const auto cmake = fs::path{bolt_cmake};
    const auto script = fs::path{bolt_check_script};
    const auto dbc = fs::absolute(profile);
    const auto log = fs::absolute(capture);

#ifdef _WIN32
    // The CRT builds the child's command line from this array. Quote path arguments
    // and use forward slashes so a trailing separator cannot escape a closing quote.
    const auto quoted_cmake = L'"' + cmake.generic_wstring() + L'"';
    const auto quoted_script = L'"' + script.generic_wstring() + L'"';
    const auto quoted_dbc = L'"' + dbc.generic_wstring() + L'"';
    const auto quoted_log = L'"' + log.generic_wstring() + L'"';
    const wchar_t* args[]{quoted_cmake.c_str(), L"-P", quoted_script.c_str(), L"--",
        quoted_dbc.c_str(), quoted_log.c_str(), nullptr};
    const auto status = _wspawnv(_P_WAIT, cmake.c_str(), args);
    if (status == -1) {
        throw std::runtime_error("Could not start the Bolt fixture integrity checker");
    }
    const bool verified = status == 0;
#else
    auto executable = cmake.native();
    auto script_arg = script.native();
    auto dbc_arg = dbc.native();
    auto log_arg = log.native();
    char script_mode[] = "-P";
    char end_options[] = "--";
    char* args[]{executable.data(), script_mode, script_arg.data(), end_options, dbc_arg.data(), log_arg.data(), nullptr};
    pid_t child{};
    if (posix_spawn(&child, executable.c_str(), nullptr, nullptr, args, environ) != 0) {
        throw std::runtime_error("Could not start the Bolt fixture integrity checker");
    }
    int status{};
    pid_t waited{};
    do {
        waited = waitpid(child, &status, 0);
    } while (waited == -1 && errno == EINTR);
    const bool verified = waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
    if (!verified) {
        throw std::runtime_error("Bolt fixture integrity check failed");
    }
}

}
