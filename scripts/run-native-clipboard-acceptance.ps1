param(
    [Parameter(Mandatory)]
    [string]$PackageDirectory
)

$ErrorActionPreference = 'Stop'
$sandbox = Join-Path $env:SystemRoot 'System32\WindowsSandbox.exe'
if (-not (Test-Path -LiteralPath $sandbox -PathType Leaf)) {
    throw 'Native Clipboard Acceptance: NOT RUN. Windows Sandbox is unavailable.'
}

$package = (Resolve-Path -LiteralPath $PackageDirectory).Path
foreach ($file in @('adw_native_clipboard_acceptance.exe', 'adw_native_clipboard_probe.exe', 'platforms\qwindows.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $package $file) -PathType Leaf)) {
        throw "Native Clipboard Acceptance: incomplete package, missing $file"
    }
}
$hostDirectory = [System.Security.SecurityElement]::Escape($package)
$configuration = Join-Path $env:TEMP ("adw-clipboard-" + [guid]::NewGuid().ToString('N') + ".wsb")
@"
<Configuration>
    <ClipboardRedirection>Disable</ClipboardRedirection>
    <Networking>Disable</Networking>
    <MappedFolders>
        <MappedFolder>
            <HostFolder>$hostDirectory</HostFolder>
            <SandboxFolder>C:\ADWClipboardAcceptance</SandboxFolder>
            <ReadOnly>true</ReadOnly>
        </MappedFolder>
    </MappedFolders>
    <LogonCommand>
        <Command>cmd.exe /k C:\ADWClipboardAcceptance\adw_native_clipboard_acceptance.exe -platform windows</Command>
    </LogonCommand>
</Configuration>
"@ | Set-Content -LiteralPath $configuration -Encoding utf8

Start-Process -FilePath $sandbox -ArgumentList ('"{0}"' -f $configuration)
Write-Output "Read the acceptance result in the Windows Sandbox console. Configuration $configuration"
