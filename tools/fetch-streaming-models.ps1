#Requires -Version 5.1
<#
.SYNOPSIS
  Download Moonshine speech models for OLAS.

.DESCRIPTION
  Reads tools\languages.tsv (the catalog) and downloads the models you ask
  for into .\models\<folder>, where the folder name is the one in the
  catalog (for example english-stream-medium, spanish-community-base).

  Two different layouts exist on the Moonshine CDN and both are handled:

    streaming   model/<spec>/<version>/<files>
                version is a dated folder such as quantized_26_08_24
    community   model/<spec>/quantized/<spec>/<files>
                version is the literal word "quantized"

  The catalog records which layout each entry uses, so this script never has
  to guess.

.PARAMETER Language
  One or more catalog folder names, or language codes. Examples:
      -Language spanish-stream-small
      -Language es
      -Language en,es,arabic-stream-tiny

.PARAMETER All
  Fetch every entry in the catalog. This is a few hundred MB plus the two
  large English models; mainly useful for making a complete release.

.PARAMETER Force
  Re-download files that are already present.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1 -Language ar
  powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1 -All
#>
[CmdletBinding()]
param(
    [string[]]$Language = @(),
    [switch]$All,
    [switch]$Force
)

$ErrorActionPreference = "Stop"

# TLS 1.2+ is required by download.moonshine.ai. Windows PowerShell 5.1
# defaults to older protocols and fails with a connection error without this.
[Net.ServicePointManager]::SecurityProtocol =
    [Net.SecurityProtocolType]::Tls12 -bor [Net.SecurityProtocolType]::Tls11

# The CDN rejects requests with no User-Agent (403), including PowerShell's
# default. Identify honestly rather than pretending to be a browser.
$UserAgent = "OLAS-model-fetcher/1.0"

# ---------------------------------------------------------------------------
# Locate the repo root and the catalog
# ---------------------------------------------------------------------------

$scriptDir = $PSScriptRoot
if (-not $scriptDir) { $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path }
$root = Split-Path -Parent $scriptDir

# Models go beside the executable, the same place the app looks for them and
# the same place the language chooser writes. In an extracted release that is
# the root; in a cmake build tree it is build\, because the exe is there and
# a copy of the models in the repo root would never be found. Falls back to
# the root when nothing has been built yet -- setup.ps1 fetches models before
# the first build, and the dist target picks them up from wherever they are.
function Resolve-AppDir([string]$r) {
    foreach ($sub in @("build", "")) {
        $dir = if ($sub) { Join-Path $r $sub } else { $r }
        if (Test-Path (Join-Path $dir "olas_win.exe")) { return $dir }
    }
    return $r
}

$appDir = Resolve-AppDir $root
$modelsRoot = Join-Path $appDir "models"
$catalogPath = Join-Path $scriptDir "languages.tsv"

function Write-Ok([string]$m)   { Write-Host "  [ok] $m"   -ForegroundColor Green }
function Write-Warn([string]$m) { Write-Host "  [warn] $m" -ForegroundColor Yellow }
function Write-Err([string]$m)  { Write-Host "  [err] $m"  -ForegroundColor Red }

if (-not (Test-Path $catalogPath)) {
    Write-Err "catalog not found: $catalogPath"
    exit 1
}

# ---------------------------------------------------------------------------
# Catalog
# ---------------------------------------------------------------------------

function Read-Catalog {
    $rows = @()
    $n = 0
    foreach ($line in Get-Content $catalogPath) {
        $n++
        if ($line -match '^\s*#') { continue }
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $f = $line -split "`t"
        if ($f.Count -lt 9) {
            Write-Warn "catalog line $n has $($f.Count) fields, expected 9; skipped"
            continue
        }
        $rows += [pscustomobject]@{
            Folder  = $f[0].Trim()
            Spec    = $f[1].Trim()
            Layout  = $f[2].Trim()
            Version = $f[3].Trim()
            Lang    = $f[4].Trim()
            Kind    = $f[5].Trim()
            Size    = $f[6].Trim()
            Display = $f[7].Trim()
            NonLatin = $f[8].Trim()
        }
    }
    return $rows
}

$Catalog = Read-Catalog
if ($Catalog.Count -eq 0) {
    Write-Err "catalog is empty: $catalogPath"
    exit 1
}

# Files per layout. Community (non-streaming) models are a different set:
# a merged decoder and a plain encoder, no streaming frontend, no
# streaming_config.json.
function Get-FilesFor([string]$layout) {
    if ($layout -eq "streaming") {
        return @(
            "adapter.ort", "cross_kv.ort", "decoder_kv.ort", "encoder.ort",
            "frontend.model.ort", "frontend.weights.ort",
            "streaming_config.json", "tokenizer.bin"
        )
    }
    return @("decoder_model_merged.ort", "encoder_model.ort", "tokenizer.bin")
}

# The file that proves a model is complete and loadable. streaming_config.json
# for streaming models; the decoder for community ones (there is no streaming
# config in that layout).
function Get-SentinelFor([string]$layout) {
    if ($layout -eq "streaming") { return "streaming_config.json" }
    return "decoder_model_merged.ort"
}

function Get-BaseUrl($entry) {
    $b = "https://download.moonshine.ai/model/$($entry.Spec)/$($entry.Version)"
    if ($entry.Layout -eq "community") {
        # community layout repeats the spec as a subfolder
        $b = "$b/$($entry.Spec)"
    }
    return $b
}

# ---------------------------------------------------------------------------
# Selection
# ---------------------------------------------------------------------------

function Resolve-Selection([string[]]$wanted, [bool]$all) {
    $chosen = @()
    if ($all) {
        $chosen = $Catalog
    } elseif ($wanted.Count -eq 0) {
        # Default: exactly what a shipped release carries.
        $chosen = $Catalog | Where-Object {
            $_.Folder -in @("english-stream-medium", "english-stream-small",
                            "spanish-stream-small")
        }
    } else {
        foreach ($w in $wanted) {
            $hit = $Catalog | Where-Object { $_.Folder -eq $w }
            if (-not $hit) { $hit = $Catalog | Where-Object { $_.Lang -eq $w } }
            if (-not $hit) { $hit = $Catalog | Where-Object { $_.Spec -eq $w } }
            if (-not $hit) {
                Write-Err "no catalog entry matches '$w'"
                Write-Host "  known folders:"
                $Catalog | ForEach-Object { Write-Host "    $($_.Folder)" }
                exit 1
            }
            $chosen += $hit
        }
    }
    # de-duplicate (asking for a lang may match several sizes)
    $seen = @{}
    $out = @()
    foreach ($c in $chosen) {
        if ($seen.ContainsKey($c.Folder)) { continue }
        $seen[$c.Folder] = $true
        $out += $c
    }
    return $out
}

# Accept both "-Language a,b" (one string) and "-Language a b" (two items).
# Windows binds the first form as a single array element; splitting here means
# the same command works however it is typed or scripted.
$Language = @($Language | ForEach-Object { $_ -split ',' } |
              ForEach-Object { $_.Trim() } |
              Where-Object { $_ -ne '' })

$Selection = Resolve-Selection $Language ([bool]$All)

# ---------------------------------------------------------------------------
# Download
# ---------------------------------------------------------------------------

function Fetch-One($entry) {
    $base = Get-BaseUrl $entry
    $dst  = Join-Path $modelsRoot $entry.Folder
    $files = Get-FilesFor $entry.Layout
    $sentinel = Get-SentinelFor $entry.Layout

    Write-Host ""
    Write-Host "== $($entry.Folder)  ($($entry.Display))" -ForegroundColor Cyan
    Write-Host "   layout : $($entry.Layout)"
    Write-Host "   source : $base"
    Write-Host "   target : $dst"

    if ((Test-Path (Join-Path $dst $sentinel)) -and -not $Force) {
        Write-Ok "already present"
        return $true
    }

    New-Item -ItemType Directory -Force -Path $dst | Out-Null

    foreach ($f in $files) {
        $out = Join-Path $dst $f
        if ((Test-Path $out) -and -not $Force -and (Get-Item $out).Length -gt 0) {
            Write-Host ("   {0,-24} cached" -f $f)
            continue
        }
        Write-Host ("   {0,-24} downloading..." -f $f) -NoNewline
        try {
            Invoke-WebRequest -Uri "$base/$f" -OutFile $out `
                -UseBasicParsing -UserAgent $UserAgent
            $mb = [math]::Round((Get-Item $out).Length / 1MB, 1)
            Write-Host ("`r   {0,-24} {1,8} MB          " -f $f, $mb)
        } catch {
            Write-Host ""
            Write-Err "failed on $f : $($_.Exception.Message)"
            return $false
        }
    }

    if (-not (Test-Path (Join-Path $dst $sentinel))) {
        Write-Err "finished but $sentinel is missing; model is incomplete"
        return $false
    }
    Write-Ok "ready"
    return $true
}

Write-Host ""
Write-Host "OLAS model fetch" -ForegroundColor Cyan
Write-Host "catalog : $catalogPath"
Write-Host "target  : $modelsRoot"
Write-Host "entries : $($Selection.Count)"

$failed = @()
foreach ($e in $Selection) {
    if (-not (Fetch-One $e)) { $failed += $e.Folder }
}

Write-Host ""
if ($failed.Count -gt 0) {
    Write-Err "not fetched: $($failed -join ', ')"
    Write-Host "  Re-run to retry; completed files are skipped." -ForegroundColor Yellow
    exit 1
}

# Report sizes so a mis-built catalog is obvious.
Write-Host "Model inventory" -ForegroundColor Cyan
foreach ($e in $Selection) {
    $p = Join-Path $modelsRoot $e.Folder
    $mb = [math]::Round(
        ((Get-ChildItem $p -File -ErrorAction SilentlyContinue |
          Measure-Object -Property Length -Sum).Sum / 1MB), 1)
    Write-Ok ("{0,-26} {1,8} MB  {2}" -f $e.Folder, $mb, $e.Display)
}
Write-Host ""
Write-Ok "done"
exit 0
