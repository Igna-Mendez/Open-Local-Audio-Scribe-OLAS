<#
.SYNOPSIS
    Vendors whisper.cpp into .\tools\whisper.cpp at the pinned commit.

.DESCRIPTION
    Parakeet's C++ runtime, ggml and the Silero VAD all live in the whisper.cpp
    tree, so the build needs it before it can produce an exe. This script puts
    a pinned checkout in the one place CMake looks first.

    Why pinned: parakeet.cpp's tensor layout and the quantizer's block handling
    are tied to the model file format. A newer whisper.cpp may refuse to load
    the shipped Parakeet GGUF, and the failure looks like a corrupt model
    rather than a version mismatch.

    Equivalent one-liner, if you would rather not run a script:

        cmake -B build -DOLAS2_FETCH_DEPS=ON

.PARAMETER Force
    Re-clone even if tools\whisper.cpp already exists.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\fetch-deps.ps1
#>
[CmdletBinding()]
param(
    [switch]$Force
)

$ErrorActionPreference = 'Stop'

$Pinned = '307869af285d7f6f689ba100b3515e2d1b3feb05'
$Repo   = 'https://github.com/ggml-org/whisper.cpp.git'

$root  = Split-Path -Parent $PSScriptRoot
$dest  = Join-Path $root 'tools\whisper.cpp'

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Host 'git is required but was not found on PATH.' -ForegroundColor Red
    Write-Host 'Install Git for Windows, or vendor whisper.cpp by hand:' -ForegroundColor Yellow
    Write-Host "  git clone $Repo $dest"
    Write-Host "  cd `"$dest`" && git checkout $Pinned"
    exit 1
}

function Get-Head([string]$dir) {
    try {
        return (git -C $dir rev-parse HEAD 2>$null).Trim()
    } catch { return $null }
}

if ((Test-Path $dest) -and -not $Force) {
    if (-not (Test-Path (Join-Path $dest 'src\parakeet.cpp'))) {
        Write-Host "tools\whisper.cpp exists but has no src\parakeet.cpp." -ForegroundColor Red
        Write-Host 'Delete it and re-run, or pass -Force.' -ForegroundColor Yellow
        exit 1
    }
    $head = Get-Head $dest
    if ($head -eq $Pinned) {
        Write-Host "whisper.cpp already at $($Pinned.Substring(0,10)) - nothing to do." -ForegroundColor Green
        exit 0
    }
    Write-Host "whisper.cpp at $($head.Substring(0,10)); pinning to $($Pinned.Substring(0,10))..." -ForegroundColor Yellow
    git -C $dest fetch --depth 1 origin $Pinned
    if ($LASTEXITCODE -ne 0) { Write-Host 'fetch failed' -ForegroundColor Red; exit 1 }
    git -C $dest checkout --quiet $Pinned
    if ($LASTEXITCODE -ne 0) { Write-Host 'checkout failed' -ForegroundColor Red; exit 1 }
    Write-Host 'pinned.' -ForegroundColor Green
    exit 0
}

if ($Force -and (Test-Path $dest)) {
    Write-Host 'removing existing tools\whisper.cpp (-Force)...' -ForegroundColor Yellow
    Remove-Item -Recurse -Force $dest
}

New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null

Write-Host "cloning whisper.cpp -> $dest"
git clone --quiet $Repo $dest
if ($LASTEXITCODE -ne 0) { Write-Host 'clone failed' -ForegroundColor Red; exit 1 }

git -C $dest fetch --depth 1 origin $Pinned 2>$null
git -C $dest checkout --quiet $Pinned
if ($LASTEXITCODE -ne 0) { Write-Host 'checkout failed' -ForegroundColor Red; exit 1 }

$head = Get-Head $dest
if ($head -ne $Pinned) {
    Write-Host "expected $Pinned but got $head" -ForegroundColor Red
    exit 1
}

if (-not (Test-Path (Join-Path $dest 'src\parakeet.cpp'))) {
    Write-Host 'checkout succeeded but src\parakeet.cpp is missing (wrong commit?)' -ForegroundColor Red
    exit 1
}

Write-Host "done. whisper.cpp pinned at $($Pinned.Substring(0,10))." -ForegroundColor Green
Write-Host ''
Write-Host 'Next:'
Write-Host '  cmake -B build -DCMAKE_BUILD_TYPE=Release'
Write-Host '  cmake --build build --config Release'
