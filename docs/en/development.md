# Build and tests

[日本語](../development.md) · **English** · [Русский](../ru/development.md)

The desktop application targets Windows x64. The verified kit uses CMake 3.25 or newer, Ninja, Qt 6.12.0 with Widgets and LinguistTools, and the matching MinGW-w64 15.1.0 x64 toolchain. Make sure PowerShell can find CMake and Ninja.

## Desktop application

With Qt installed under the default `C:\Qt`, run the following from the repository root. The first command builds Debug and runs the registered tests. The second does the same for Release and then opens the application. Native keyboard tests require an active Windows desktop.

```powershell
.\scripts\build.ps1 -Configuration Debug
.\scripts\build.ps1 -Configuration Release -Run
```

For a different installation, pass `-QtRoot` and `-MingwRoot` to the script. The Release executable is `build/release/bin/adw.exe`.

## Libraries and tests without Qt

With a C++20 compiler and Ninja available, run these commands from the repository root.

```powershell
cmake -S . -B build/portable -G Ninja -DADW_BUILD_DESKTOP=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/portable --parallel 4
ctest --test-dir build/portable -j 1 --output-on-failure
```

The [samples guide](samples.md) lists the captures and DBC used by the standard tests. Acceptance cases for external vehicle recordings are registered separately when the corresponding inputs are supplied.

[Project overview](README.md)
