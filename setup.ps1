# OLAS — Open Local Audio Scribe (Windows) — build preparation
#
# Prepares a checkout of OLAS so it can be configured and built:
#
#   1. verifies the toolchain (CMake, git, a C++ compiler, tar)
#   2. fetches the models the app can load, into .\models\
#   3. reports what CMake needs and how to run it
#
# Idempotent: re-run any time to repair or top up.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File setup.ps1
#   powershell -ExecutionPolicy Bypass -File setup.ps1 -Language ar,de
#   powershell -ExecutionPolicy Bypass -File setup.ps1 -Force
#   powershell -ExecutionPolicy Bypass -File setup.ps1 -SkipModels
#
# With no -Language this fetches the release default: Medium and Small
# English plus Small Spanish. Anything else comes from tools\languages.tsv —
# run tools\ChangeLanguage.ps1 for a window with the full list.
#
# A release build bundles the models, so end users never run this. It is for
# building from source.

[CmdletBinding()]
param(
    [string[]]$Languages = @(),
    [switch]$SkipModels,
    [switch]$Force
)

$ErrorActionPreference = "Stop"

function Write-Step([string]$msg) {
    Write-Host ""
    Write-Host "==> $msg" -ForegroundColor Cyan
}
function Write-Ok([string]$msg)   { Write-Host "    [ok] $msg" -ForegroundColor Green }
function Write-Warn([string]$msg) { Write-Host "    [warn] $msg" -ForegroundColor Yellow }
function Write-Err([string]$msg)  { Write-Host "    [err] $msg" -ForegroundColor Red }

function Find-Tool([string]$name) {
    return (Get-Command $name -ErrorAction SilentlyContinue)
}

# Where the models actually land.
#
# This has to agree with tools\fetch-streaming-models.ps1, which targets the
# folder holding olas_win.exe: build\ in a cmake tree, the root in an
# extracted release, and the root again before anything is built. setup.ps1
# used to assume the root unconditionally, so once the fetcher started
# targeting build\ this check looked in the wrong place and reported
# "models\ was not created; model fetch failed" on a fetch that had in fact
# just downloaded and verified every model.
function Resolve-AppDir([string]$root) {
    foreach ($sub in @("build", "")) {
        $dir = if ($sub) { Join-Path $root $sub } else { $root }
        if (Test-Path (Join-Path $dir "olas_win.exe")) { return $dir }
    }
    return $root
}

# Script lives at the repo root.
$Root = $PSScriptRoot
if (-not $Root) { $Root = Split-Path -Parent $MyInvocation.MyCommand.Path }
Set-Location $Root

Write-Host ""
Write-Host "OLAS 1.6 - build preparation" -ForegroundColor Cyan
Write-Host "repository: $Root"

# ---------------------------------------------------------------------------
# 1. Toolchain
# ---------------------------------------------------------------------------

Write-Step "Checking the toolchain"

if ($PSVersionTable.PSVersion.Major -lt 5) {
    throw "PowerShell 5.1 or newer is required."
}

$arch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture
if ($arch -ne "X64") {
    Write-Warn "Windows $arch detected; only x64 builds are supported."
}

$missing = @()

if (Find-Tool cmake) {
    $cmakeVer = (& cmake --version | Select-Object -First 1)
    Write-Ok "$cmakeVer"
} else {
    $missing += "cmake"
    Write-Err "CMake not found. Install from https://cmake.org/download/ or 'winget install Kitware.CMake'."
}

if (Find-Tool git) {
    Write-Ok "git present (CMake uses it to fetch Moonshine)"
} else {
    $missing += "git"
    Write-Err "git not found. Install from https://git-scm.com/ or 'winget install Git.Git'."
}

if (Find-Tool tar.exe) {
    Write-Ok "tar.exe present"
} else {
    $missing += "tar"
    Write-Err "tar.exe not found; Windows 10 1803 or newer is required."
}

# A C++ toolchain. CMake will look for MSVC or MinGW itself; this is a hint.
if (Find-Tool cl) {
    Write-Ok "MSVC cl.exe on PATH"
} elseif (Find-Tool g++) {
    Write-Ok "g++ on PATH (MinGW)"
} else {
    Write-Warn "No C++ compiler on PATH. CMake can still find MSVC through"
    Write-Warn "Visual Studio, but the 'Desktop development with C++' workload"
    Write-Warn "must be installed:"
    Write-Warn "  winget install Microsoft.VisualStudio.2022.BuildTools"
}

if ($missing.Count -gt 0) {
    Write-Host ""
    Write-Err "Install the missing tool(s) above, then re-run this script."
    exit 1
}

# ---------------------------------------------------------------------------
# 2. Models
# ---------------------------------------------------------------------------

$appDir    = Resolve-AppDir $Root
$modelsDir = Join-Path $appDir "models"

Write-Host "    models live in: $modelsDir" -ForegroundColor DarkGray

if ($SkipModels) {
    Write-Step "Skipping model download (-SkipModels)"
} else {
    Write-Step "Fetching models"

    # Delegate to the one script that knows the model layouts and the CDN
    # folder names, so there is a single source of truth (tools\languages.tsv
    # is the catalog). With no -Language the fetcher downloads exactly what a
    # release ships: Medium and Small English plus Small Spanish.
    $fetch = Join-Path $Root "tools\fetch-streaming-models.ps1"
    if (-not (Test-Path $fetch)) {
        throw "tools\fetch-streaming-models.ps1 not found; is this the repo root?"
    }

    # Run the fetcher as a SEPARATE process, not with `& $fetch`.
    #
    # Calling a script in-session does not set $LASTEXITCODE -- that is only
    # set by an external executable. So the old `& $fetch` followed by
    # `if ($LASTEXITCODE -ne 0)` read whatever an EARLIER external command had
    # left behind (cmake, git), and could report "model fetch failed" on the
    # same run that had just checked and printed every downloaded model.
    #
    # Spawning powershell.exe makes the exit code real, and -ExecutionPolicy
    # Bypass keeps the child from being blocked on a machine whose policy
    # forbids scripts -- which is the other way this step failed.
    $argList = @(
        "-NoProfile",
        "-ExecutionPolicy", "Bypass",
        "-File", "`"$fetch`""
    )
    if ($Languages.Count -gt 0) {
        $argList += @("-Language", ($Languages -join ","))
    }
    if ($Force) { $argList += "-Force" }

    & powershell @argList
    if ($LASTEXITCODE -ne 0) {
        Write-Err "model fetch failed (exit $LASTEXITCODE)"
        Write-Err "Run it directly to see the error:"
        Write-Err "  powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1"
        exit 1
    }

    if (-not (Test-Path $modelsDir)) {
        Write-Err "models\ was not created at $modelsDir; model fetch failed."
        Write-Err "Run it directly to see the error:"
        Write-Err "  powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1"
        exit 1
    }
}

# ---------------------------------------------------------------------------
# 3. Report
# ---------------------------------------------------------------------------

Write-Step "Model inventory"

# Folder names come from tools\languages.tsv. A bare setup.ps1 fetches the
# release default; -Language brings in anything else from the catalog.
$expected = @(
    @{ dir = "english-stream-medium"; mode = "Normal mode (English)" },
    @{ dir = "english-stream-small";  mode = "Potato mode (English)" },
    @{ dir = "spanish-stream-small";  mode = "Spanish (both modes)"  }
)

foreach ($e in $expected) {
    $p = Join-Path $modelsDir $e.dir
    $cfg = Join-Path $p "streaming_config.json"
    if (Test-Path $cfg) {
        $sizeMB = [math]::Round(
            ((Get-ChildItem $p -File | Measure-Object -Property Length -Sum).Sum / 1MB), 1)
        Write-Ok "$($e.dir)  ($sizeMB MB)  - $($e.mode)"
    } else {
        Write-Warn "$($e.dir) missing - $($e.mode) will not work"
    }
}

Write-Host ""
Write-Host "Preparation complete." -ForegroundColor Green
Write-Host ""
Write-Host "Want other languages? Run the chooser:" -ForegroundColor Cyan
Write-Host "    powershell -ExecutionPolicy Bypass -File tools\ChangeLanguage.ps1"
Write-Host "or double-click ChangeLanguage.cmd"
Write-Host ""
Write-Host "Configure and build:" -ForegroundColor Cyan
Write-Host "    mkdir build"
Write-Host "    cd build"
Write-Host "    cmake -G Ninja -DCMAKE_BUILD_TYPE=Release .."
Write-Host "    cmake --build . --config Release -j"
Write-Host ""
Write-Host "The first configure downloads the Moonshine SDK (~26 MB, a prebuilt"
Write-Host "release with headers and libs) and takes a minute or two. ONNX"
Write-Host "Runtime ships inside it, so there is nothing to build from source."
Write-Host ""
Write-Host "Then run:  .\OLAS.bat      (or build\olas_win.exe from the build dir)"
Write-Host ""
Write-Host "On first launch OLAS asks whether to use Normal mode (Medium"
Write-Host "English) or Potato mode (Small English)."
