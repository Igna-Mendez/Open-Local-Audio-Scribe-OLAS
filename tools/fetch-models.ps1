<#
.SYNOPSIS
    Downloads the models Olas 2 needs into .\models beside the program.

.DESCRIPTION
    Parakeet TDT 0.6B v3 is the default engine: one quantised model, 25
    European languages, language detected automatically. Silero VAD is the
    speech detector that gates the model so an idle room costs 0 % CPU.

    Both files are large (Parakeet is ~640 MiB). The script skips a file that
    is already present and the right size, so re-running it is free.

.PARAMETER Whisper
    Also fetch Whisper small, the fallback backend for the 74 languages
    Parakeet does not cover.

.PARAMETER Force
    Re-download even if the file already exists.

.PARAMETER ModelsDir
    Destination folder. Leave it out and the script decides: models\ beside
    itself when it sits next to olas2.exe (the shipping layout), otherwise
    models\ at the repository root (the tools\ layout). Use this only for an
    arrangement neither rule covers.

.EXAMPLE
    .\fetch-models.ps1
    .\fetch-models.ps1 -Whisper
    .\fetch-models.ps1 -ModelsDir D:\Olas2\models
#>
[CmdletBinding()]
param(
    [switch]$Whisper,
    [switch]$Force,
    # Destination folder. Empty = work it out from where this script sits.
    [string]$ModelsDir = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'Continue'

# Where the models go.
#
# The rule is one thing only: "models\ must sit next to olas2.exe", because
# that is where the executable looks (beside_exe() in main_win.cpp/main_cli.c
# resolves "models\x.gguf" against the EXE's own directory, not the cwd).
#
# This script lives in two different layouts and must handle both, because a
# hardcoded Split-Path -Parent is right in one and silently wrong in the other:
#
#   <repo>\tools\fetch-models.ps1   -> parent = <repo>,        models = <repo>\models
#   <dist>\fetch-models.ps1         -> parent = <dist>\..,     WRONG, one level too high
#
# The second layout is what ships in the zip: the dist target copies this file
# next to olas2.exe. Taking its parent there dropped the models into
# build\dist\models while olas2.exe was in build\dist\OLAS2-win64\ -- the folder
# the user was looking at stayed empty and the app could not see them.
#
# So: if models\ already exists beside the script, or olas2.exe sits beside the
# script, the script IS next to the program and models go here. Otherwise it is
# the repo's tools\ directory and models go one level up at the repo root.
# -ModelsDir overrides everything for an unusual layout.
if ($ModelsDir) {
    $modelsDir = $ModelsDir
} else {
    $beside_script = Join-Path $PSScriptRoot 'models'
    $exe_beside    = Join-Path $PSScriptRoot 'olas2.exe'
    if ((Test-Path $beside_script) -or (Test-Path $exe_beside)) {
        $modelsDir = $beside_script
    } else {
        $modelsDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'models'
    }
}
$modelsDir = [System.IO.Path]::GetFullPath($modelsDir)
New-Item -ItemType Directory -Force -Path $modelsDir | Out-Null
Write-Host "  models -> $modelsDir" -ForegroundColor DarkGray

# file name -> (url, expected minimum bytes)
#
# The size floor is deliberately loose (85 % of nominal): it catches a truncated
# download or an HTML error page saved as .gguf, without breaking if upstream
# re-quantises the model and the size shifts by a few percent.
$files = [ordered]@{
    # Repo and filename BOTH take the ggml- form, and the repo is
    # ggml-org/parakeet-GGUF (no "-tdt-0.6b-v3-" in the repo name). The previous
    # URL pointed at ggml-org/parakeet-tdt-0.6b-v3-GGUF/resolve/main/
    # parakeet-tdt-0.6b-v3-q8_0.gguf, which does not exist; HuggingFace answers
    # 401 rather than 404 for it, so the failure looked like an auth problem.
    # This now matches tools/fetch-models.sh exactly.
    'parakeet-tdt-0.6b-v3-q8_0.gguf' = @{
        Url = 'https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q8_0.bin'
        Min = 500MB
        Why = 'Parakeet TDT 0.6B v3 (default engine, 25 European languages)'
    }
    'ggml-silero-v5.1.2.bin' = @{
        Url = 'https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v5.1.2.bin'
        # ~864 KiB is the REAL size. A 1MB floor rejected a perfectly good
        # download on every run, deleted it, and re-fetched it to fail again.
        # 700KB still catches an HTML error page while accepting the real file.
        Min = 700KB
        Why = 'Silero VAD (speech detector; without it the energy gate is used)'
    }
}

if ($Whisper) {
    $files['ggml-small-q8_0.bin'] = @{
        Url = 'https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-small-q8_0.bin'
        Min = 200MB
        Why = 'Whisper small (fallback for languages Parakeet lacks)'
    }
}

function Format-Size([long]$b) {
    if ($b -ge 1GB) { return '{0:N2} GiB' -f ($b / 1GB) }
    if ($b -ge 1MB) { return '{0:N1} MiB' -f ($b / 1MB) }
    return '{0:N0} KiB' -f ($b / 1KB)
}

$failed = @()

foreach ($name in $files.Keys) {
    $spec = $files[$name]
    $dest = Join-Path $modelsDir $name

    Write-Host ''
    Write-Host ("  {0}" -f $spec["Why"]) -ForegroundColor Cyan
    Write-Host "  -> $dest"

    if ((Test-Path $dest) -and -not $Force) {
        $len = (Get-Item $dest).Length
        if ($len -ge $spec.Min) {
            Write-Host ("  already present ({0}), skipping" -f (Format-Size $len)) -ForegroundColor DarkGray
            continue
        }
        Write-Host ("  present but only {0} -- re-downloading" -f (Format-Size $len)) -ForegroundColor Yellow
    }

    try {
        # Invoke-WebRequest's built-in progress bar costs 3-5x on large files.
        # The old code therefore silenced it completely - but then a 640 MiB
        # download printed NOTHING for minutes and looked like a hang (it got
        # Ctrl-C'd three times in one session). Use .NET's HttpClient instead:
        # full download speed, and we can print our own byte counter.
        Write-Host '  downloading...' -ForegroundColor DarkGray

        Add-Type -AssemblyName System.Net.Http | Out-Null
        $client  = [System.Net.Http.HttpClient]::new()
        $client.Timeout = [TimeSpan]::FromHours(1)
        $resp    = $client.GetAsync($spec.Url, [System.Net.Http.HttpCompletionOption]::ResponseHeadersRead).GetAwaiter().GetResult()
        if (-not $resp.IsSuccessStatusCode) {
            throw ("HTTP {0} {1}" -f [int]$resp.StatusCode, $resp.ReasonPhrase)
        }

        $total = $resp.Content.Headers.ContentLength
        $in    = $resp.Content.ReadAsStreamAsync().GetAwaiter().GetResult()
        $out   = [System.IO.File]::Create($dest)
        $buf   = New-Object byte[] (1MB)
        $done  = 0L
        $last  = [DateTime]::UtcNow
        try {
            while (($n = $in.Read($buf, 0, $buf.Length)) -gt 0) {
                $out.Write($buf, 0, $n)
                $done += $n
                # Once a second is enough to prove it is alive without
                # flooding the console.
                if (([DateTime]::UtcNow - $last).TotalSeconds -ge 1) {
                    $last = [DateTime]::UtcNow
                    if ($total) {
                        Write-Host ("`r  {0} / {1}  ({2:N0}%)" -f (Format-Size $done), (Format-Size $total), (100.0 * $done / $total)) -NoNewline
                    } else {
                        Write-Host ("`r  {0}" -f (Format-Size $done)) -NoNewline
                    }
                }
            }
        } finally {
            $out.Close(); $in.Close(); $client.Dispose()
            Write-Host ''
        }
    }
    catch {
        Write-Host ("  FAILED: {0}" -f $_.Exception.Message) -ForegroundColor Red
        if (Test-Path $dest) { Remove-Item $dest -Force }
        $failed += $name
        continue
    }

    $len = (Get-Item $dest).Length
    if ($len -lt $spec.Min) {
        Write-Host ("  check FAILED: got {0}, expected at least {1}" -f (Format-Size $len), (Format-Size $spec.Min)) -ForegroundColor Red
        Write-Host '  (the server may have returned an error page instead of the file)' -ForegroundColor Red
        $failed += $name
        continue
    }
    Write-Host ("  ok ({0})" -f (Format-Size $len)) -ForegroundColor Green
}

Write-Host ''
if ($failed.Count -gt 0) {
    Write-Host "Some downloads failed:" -ForegroundColor Red
    foreach ($f in $failed) { Write-Host "  $f" -ForegroundColor Red }
    Write-Host ''
    Write-Host 'Download them by hand into:' -ForegroundColor Yellow
    Write-Host "  $modelsDir"
    foreach ($f in $failed) { Write-Host ("  {0}  <-  {1}" -f $f, $files[$f].Url) -ForegroundColor Yellow }
    exit 1
}

Write-Host 'All models present. Start the app with OLAS2.bat' -ForegroundColor Green
