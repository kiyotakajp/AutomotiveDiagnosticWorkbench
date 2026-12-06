[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [string]$QtRoot = 'C:\Qt\6.12.0\mingw_64',
    [string]$MingwRoot = 'C:\Qt\Tools\mingw1510_64',
    [switch]$Run
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$preset = $Configuration.ToLowerInvariant()

$qtConfig = Join-Path $QtRoot 'lib\cmake\Qt6\Qt6Config.cmake'
$compiler = Join-Path $MingwRoot 'bin\g++.exe'
$resourceCompiler = Join-Path $MingwRoot 'bin\windres.exe'
foreach ($file in @($qtConfig, $compiler, $resourceCompiler)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Qt MinGW kit file not found: $file. See docs/development.md."
    }
}

$previousQtRoot = $env:ADW_QT_ROOT
$previousMingwRoot = $env:ADW_MINGW_ROOT
$previousPath = $env:Path

Push-Location -LiteralPath $projectRoot
try {
    $env:ADW_QT_ROOT = (Resolve-Path -LiteralPath $QtRoot).Path
    $env:ADW_MINGW_ROOT = (Resolve-Path -LiteralPath $MingwRoot).Path

    cmake --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)." }

    cmake --build --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)." }

    ctest --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)." }

    if ($Run) {
        $env:Path = "$env:ADW_MINGW_ROOT\bin;$env:ADW_QT_ROOT\bin;$previousPath"
        $executable = Join-Path $projectRoot "build\$preset\bin\adw.exe"
        $application = Start-Process -FilePath $executable -PassThru -Wait
        if ($application.ExitCode -ne 0) { throw "ADW exited with code $($application.ExitCode)." }
    }
} finally {
    $env:Path = $previousPath
    $env:ADW_QT_ROOT = $previousQtRoot
    $env:ADW_MINGW_ROOT = $previousMingwRoot
    Pop-Location
}
