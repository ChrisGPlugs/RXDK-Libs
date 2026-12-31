# Build the RXDK-Libs distribution libraries with the RXDK LLVM toolchain, via the
# .NET engine's `build-sdk` (RXDK-Tools). The
# engine compiles + archives every SDK lib from build/sdk/*.json, assembles libcompat, and stages the public headers.
param(
    [string]$Root = (Join-Path $PSScriptRoot '..'),
    [ValidateSet('libs')]
    [string]$Target = 'libs',
    [ValidateSet('Debug', 'ReleaseSmall')]
    [string]$Optimize = 'Debug',
    [switch]$SkipSubmoduleCheck,
    [switch]$NoHeaders,
    # Leave the objects as clang wrote them (skip split-sections.ps1).
    [switch]$NoSectionSplit,
    # Build only these libs (names from build\sdk\sdk.json, e.g. -Lib libd3d8,libxapi) with the
    # engine's build-sdk-lib, and split/re-archive only them; the others in build-out\lib stay as
    # they are. libcompat and the staged headers are not redone (a full build does them).
    [string[]]$Lib
)

$ErrorActionPreference = 'Stop'
$Root = [IO.Path]::GetFullPath($Root)
Set-Location -LiteralPath $Root

function Require-Submodules {
    param([string]$RepoRoot)
    $required = @(
        (Join-Path $RepoRoot 'vendor\picolibc\libc\include\stdio.h')
        (Join-Path $RepoRoot 'vendor\llvm-project\libcxx\include\iostream')
    )
    foreach ($path in $required) {
        if (-not (Test-Path -LiteralPath $path)) {
            throw "Missing vendor sources: $path`nRun: git submodule update --init --recursive"
        }
    }
}

# Locate the RXDK engine CLI: RXDK_CLI (a built Rxdk.Cli.dll, or the installed
# single-file Rxdk.Cli.exe) wins; otherwise a sibling RXDK-Tools checkout's built
# dll, otherwise `dotnet run` against it.
function Resolve-EngineCli {
    param([string]$RepoRoot)
    if ($env:RXDK_CLI -and (Test-Path -LiteralPath $env:RXDK_CLI)) {
        $kind = if ($env:RXDK_CLI -like '*.exe') { 'exe' } else { 'dll' }
        return @{ Kind = $kind; Path = $env:RXDK_CLI }
    }
    $toolsRoot = Join-Path (Split-Path $RepoRoot -Parent) 'RXDK-Tools'
    $proj = Join-Path $toolsRoot 'src\Rxdk.Cli'
    if (Test-Path -LiteralPath $proj) {
        # Only bin\: obj\ holds the intermediate assembly, which has no runtimeconfig/deps
        # next to it ("hostpolicy.dll ... was not found") and is often the newest copy.
        $dll = Get-ChildItem -LiteralPath (Join-Path $proj 'bin') -Recurse -Filter 'Rxdk.Cli.dll' -ErrorAction SilentlyContinue |
               Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($dll) { return @{ Kind = 'dll'; Path = $dll.FullName } }
        return @{ Kind = 'project'; Path = $proj }
    }
    throw "RXDK engine CLI not found. Set RXDK_CLI to a built Rxdk.Cli.dll or the installed Rxdk.Cli.exe, or check out RXDK-Tools next to RXDK-Libs."
}

if (-not $SkipSubmoduleCheck) {
    Require-Submodules -RepoRoot $Root
}

$cfg = if ($Optimize -eq 'ReleaseSmall') { 'Release' } else { 'Debug' }
$cli = Resolve-EngineCli -RepoRoot $Root
$sdkArgs = @('build-sdk', '--repo-root', $Root, '--config', $cfg)
if ($NoHeaders) { $sdkArgs += '--no-headers' }

function Invoke-Engine {
    param([string[]]$EngineArgs)
    if ($cli.Kind -eq 'exe') {
        & $cli.Path @EngineArgs
    }
    elseif ($cli.Kind -eq 'dll') {
        & dotnet $cli.Path @EngineArgs
    }
    else {
        & dotnet run --project $cli.Path -- @EngineArgs
    }
}

if ($Lib) {
    $Lib = @($Lib | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    foreach ($name in $Lib) {
        $manifest = Join-Path $Root "build\sdk\$name.json"
        if (-not (Test-Path -LiteralPath $manifest)) { throw "no manifest for '$name' ($manifest)" }
        Write-Host "==> engine build-sdk-lib $name --config $cfg" -ForegroundColor Cyan
        Invoke-Engine @('build-sdk-lib', '--repo-root', $Root, '--manifest', $manifest, '--config', $cfg)
        if ($LASTEXITCODE -ne 0) { throw "engine build-sdk-lib $name failed (exit $LASTEXITCODE)" }
    }
}
else {
    Write-Host "==> engine build-sdk --config $cfg" -ForegroundColor Cyan
    Invoke-Engine $sdkArgs
    if ($LASTEXITCODE -ne 0) { throw "engine build-sdk failed (exit $LASTEXITCODE)" }
}

# Per-function COMDATs for code_seg/data_seg code and data, so titles can drop unused
# library functions (see split-sections.ps1); re-archives the libs.
if (-not $NoSectionSplit) {
    if ($Lib) {
        & (Join-Path $PSScriptRoot 'split-sections.ps1') -Root $Root -Lib $Lib
    }
    else {
        & (Join-Path $PSScriptRoot 'split-sections.ps1') -Root $Root
    }
}

Write-Host "Done ($(if ($Lib) { $Lib -join ', ' } else { $Target }), $Optimize)." -ForegroundColor Green
