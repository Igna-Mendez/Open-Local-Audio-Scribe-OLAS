#Requires -Version 5.1
<#
.SYNOPSIS
  OLAS language setup - choose which two languages OLAS transcribes.

.DESCRIPTION
  Opens a small window with two drop-down lists. Pick a language in each,
  press Start, and this downloads the models and tells OLAS to use them.

  It is safe to run again at any time: it only downloads what is missing,
  and your existing choice keeps working until you press Start.

.PARAMETER Silent
  No window: use the two folder names given with -LanguageOne / -LanguageTwo.
  For scripting.

.EXAMPLE
  Double-click  ChangeLanguage.cmd
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\ChangeLanguage.ps1
#>
[CmdletBinding()]
param(
    [string]$LanguageOne = "",
    [string]$LanguageTwo = "",
    [switch]$Silent
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

[Net.ServicePointManager]::SecurityProtocol =
    [Net.SecurityProtocolType]::Tls12 -bor [Net.SecurityProtocolType]::Tls11

$scriptDir = $PSScriptRoot
if (-not $scriptDir) { $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path }
$root = Split-Path -Parent $scriptDir
$catalogPath = Join-Path $scriptDir "languages.tsv"

# ---------------------------------------------------------------------------
# Where do the models and the choice file belong?
# ---------------------------------------------------------------------------
#
# Next to the EXECUTABLE, always. The app reads both from beside itself, so
# writing them anywhere else means a language change appears to work -- the
# download succeeds and the file is written -- and then OLAS starts in the
# built-in English and Spanish because it never found the choice.
#
# That is what happened: this script wrote olas-languages.txt to the repo
# root while the exe being run lived in build\, so the two never met.
#
# Two layouts are supported, checked in this order:
#   build\olas_win.exe   present  -> a cmake build tree; target build\
#   olas_win.exe         present  -> an extracted release; target the root
# If neither exists (nothing built yet) fall back to the root, which is where
# setup.ps1 puts the models before a build.
function Resolve-AppDir([string]$root) {
    foreach ($sub in @("build", "")) {
        $dir = if ($sub) { Join-Path $root $sub } else { $root }
        if (Test-Path (Join-Path $dir "olas_win.exe")) { return $dir }
    }
    return $root
}

$appDir      = Resolve-AppDir $root
$modelsRoot  = Join-Path $appDir "models"
$choicePath  = Join-Path $appDir "olas-languages.txt"

Write-Host "models and the language choice go to: $appDir" -ForegroundColor Cyan

# --------------------------------------------------------------------------
# Catalog
# --------------------------------------------------------------------------
function Read-Catalog {
    $rows = @()
    foreach ($line in Get-Content $catalogPath) {
        if ($line -match '^\s*#' -or [string]::IsNullOrWhiteSpace($line)) { continue }
        $f = $line -split "`t"
        if ($f.Count -lt 9) { continue }
        $rows += [pscustomobject]@{
            Folder   = $f[0].Trim()
            Spec     = $f[1].Trim()
            Layout   = $f[2].Trim()
            Version  = $f[3].Trim()
            Lang     = $f[4].Trim()
            Kind     = $f[5].Trim()
            Size     = $f[6].Trim()
            Display  = $f[7].Trim()
            NonLatin = $f[8].Trim()
        }
    }
    return $rows
}

if (-not (Test-Path $catalogPath)) {
    [System.Windows.Forms.MessageBox]::Show(
        "Could not find the language list:`n$catalogPath`n`n" +
        "This file must sit next to OLAS in the tools folder.",
        "OLAS setup", "OK", "Error") | Out-Null
    exit 1
}

$Catalog = Read-Catalog | Sort-Object Display

# The two big English streaming models are the default install; mark the
# already-downloaded ones in the list so a user can see what they have.
function Test-Present($entry) {
    $sentinel = if ($entry.Layout -eq "streaming") { "streaming_config.json" }
                else { "decoder_model_merged.ort" }
    return Test-Path (Join-Path (Join-Path $modelsRoot $entry.Folder) $sentinel)
}

# --------------------------------------------------------------------------
# Window
# --------------------------------------------------------------------------
$form                 = New-Object System.Windows.Forms.Form
$form.Text            = "OLAS - choose your languages"
$form.Size            = New-Object System.Drawing.Size(560, 330)
$form.StartPosition   = "CenterScreen"
$form.FormBorderStyle = "FixedDialog"
$form.MaximizeBox     = $false
$form.MinimizeBox     = $false

$intro = New-Object System.Windows.Forms.Label
$intro.Text = "Pick the two languages OLAS should listen for." + [Environment]::NewLine +
              "It transcribes both at the same time, one pane each." + [Environment]::NewLine +
              [Environment]::NewLine +
              "Models are downloaded the first time and kept, so this only" + [Environment]::NewLine +
              "takes a while once. Everything runs offline afterwards."
$intro.Location = New-Object System.Drawing.Point(15, 12)
$intro.Size     = New-Object System.Drawing.Size(520, 80)
$form.Controls.Add($intro)

$lbl1 = New-Object System.Windows.Forms.Label
$lbl1.Text = "Language 1:"
$lbl1.Location = New-Object System.Drawing.Point(15, 105)
$lbl1.Size = New-Object System.Drawing.Size(90, 22)
$form.Controls.Add($lbl1)

$combo1 = New-Object System.Windows.Forms.ComboBox
$combo1.DropDownStyle = "DropDownList"
$combo1.Location = New-Object System.Drawing.Point(110, 102)
$combo1.Size     = New-Object System.Drawing.Size(410, 24)
$form.Controls.Add($combo1)

$lbl2 = New-Object System.Windows.Forms.Label
$lbl2.Text = "Language 2:"
$lbl2.Location = New-Object System.Drawing.Point(15, 140)
$lbl2.Size = New-Object System.Drawing.Size(90, 22)
$form.Controls.Add($lbl2)

$combo2 = New-Object System.Windows.Forms.ComboBox
$combo2.DropDownStyle = "DropDownList"
$combo2.Location = New-Object System.Drawing.Point(110, 137)
$combo2.Size     = New-Object System.Drawing.Size(410, 24)
$form.Controls.Add($combo2)

$status = New-Object System.Windows.Forms.Label
$status.Text = ""
$status.Location = New-Object System.Drawing.Point(15, 172)
$status.Size = New-Object System.Drawing.Size(520, 40)
$status.ForeColor = [System.Drawing.Color]::DimGray
$form.Controls.Add($status)

$progress = New-Object System.Windows.Forms.ProgressBar
$progress.Location = New-Object System.Drawing.Point(15, 212)
$progress.Size = New-Object System.Drawing.Size(520, 18)
$progress.Minimum = 0
$progress.Maximum = 100
$form.Controls.Add($progress)

$btnStart = New-Object System.Windows.Forms.Button
$btnStart.Text = "Start"
$btnStart.Location = New-Object System.Drawing.Point(360, 245)
$btnStart.Size = New-Object System.Drawing.Size(80, 28)
$form.Controls.Add($btnStart)

$btnCancel = New-Object System.Windows.Forms.Button
$btnCancel.Text = "Cancel"
$btnCancel.Location = New-Object System.Drawing.Point(450, 245)
$btnCancel.Size = New-Object System.Drawing.Size(80, 28)
$form.Controls.Add($btnCancel)

$btnCancel.Add_Click({ $form.Close() })

# Populate. "(downloaded)" marks a model already on disk so the list doubles
# as an inventory rather than just a menu.
function Fill-Combo($combo) {
    foreach ($e in $Catalog) {
        $mark = if (Test-Present $e) { " - downloaded" } else { "" }
        [void]$combo.Items.Add("$($e.Display)$mark")
    }
    if ($combo.Items.Count -gt 0) { $combo.SelectedIndex = 0 }
}
Fill-Combo $combo1
Fill-Combo $combo2

# Preselect the current choice if there is one.
if (Test-Path $choicePath) {
    $cur = @(Get-Content $choicePath | Where-Object { $_ -match '\S' })
    foreach ($c in $cur) {
        $folder = ($c -split '\|')[0]
        $idx = 0
        foreach ($e in $Catalog) {
            if ($e.Folder -eq $folder) {
                if ($combo1.SelectedIndex -eq 0) { $combo1.SelectedIndex = $idx }
                elseif ($combo2.SelectedIndex -eq 0) { $combo2.SelectedIndex = $idx }
                break
            }
            $idx++
        }
    }
}

# --------------------------------------------------------------------------
# Download (uses the same tool the release build uses, so there is one
# implementation of the URLs and layouts)
# --------------------------------------------------------------------------
$fetcher = Join-Path $root "tools\fetch-streaming-models.ps1"

function Invoke-Fetch([string[]]$folders, [string]$label) {
    if (-not (Test-Path $fetcher)) {
        throw "model fetcher not found: $fetcher"
    }
    $status.Text = "Downloading $label ... this can take a few minutes."
    $form.Refresh()
    & powershell -NoProfile -ExecutionPolicy Bypass -File $fetcher -Language $folders
    if ($LASTEXITCODE -ne 0) { throw "download failed for $label" }
}

$btnStart.Add_Click({
    $btnStart.Enabled = $false
    try {
        $e1 = $Catalog[$combo1.SelectedIndex]
        $e2 = $Catalog[$combo2.SelectedIndex]

        if ($e1.Folder -eq $e2.Folder) {
            [System.Windows.Forms.MessageBox]::Show(
                "Please choose two different languages.",
                "OLAS setup", "OK", "Warning") | Out-Null
            $btnStart.Enabled = $true
            return
        }

        $progress.Value = 10
        $need = @()
        if (-not (Test-Present $e1)) { $need += $e1.Folder }
        if (-not (Test-Present $e2)) { $need += $e2.Folder }

        if ($need.Count -gt 0) {
            Invoke-Fetch $need "the models"
        }
        $progress.Value = 80

        # Write the choice: one line per language, pipe-separated.
        #   code | model folder | arch | nonlatin
        # arch: 2=TinyStreaming 4=SmallStreaming 5=MediumStreaming 0=Tiny 1=Base
        function Arch-For($e) {
            switch ($e.Size) {
                "medium" { return 5 }
                "small"  { return 4 }
                "tiny"   { if ($e.Kind -eq "stream") { return 2 } else { return 0 } }
                "base"   { return 1 }
                default  { return 4 }
            }
        }
        $lines = @(
            "$($e1.Lang)|$($e1.Folder)|$(Arch-For $e1)|$($e1.NonLatin)",
            "$($e2.Lang)|$($e2.Folder)|$(Arch-For $e2)|$($e2.NonLatin)"
        )
        Set-Content -Path $choicePath -Value $lines -Encoding ASCII

        $progress.Value = 100
        $status.Text = "Done."
        [System.Windows.Forms.MessageBox]::Show(
            "OLAS will now start in:" + [Environment]::NewLine + [Environment]::NewLine +
            "  $($e1.Display)" + [Environment]::NewLine +
            "  $($e2.Display)" + [Environment]::NewLine + [Environment]::NewLine +
            "Start OLAS with OLAS.bat (or OLAS-Arabic.cmd etc. if you have one).",
            "OLAS setup", "OK", "Information") | Out-Null
        $form.Close()
    }
    catch {
        $progress.Value = 0
        $status.Text = "Something went wrong."
        [System.Windows.Forms.MessageBox]::Show(
            "$($_.Exception.Message)" + [Environment]::NewLine + [Environment]::NewLine +
            "Check your internet connection and try again. Nothing already" + [Environment]::NewLine +
            "downloaded has been lost.",
            "OLAS setup", "OK", "Error") | Out-Null
        $btnStart.Enabled = $true
    }
})

# --------------------------------------------------------------------------
# Silent mode for scripting
# --------------------------------------------------------------------------
if ($Silent) {
    $e1 = $Catalog | Where-Object { $_.Folder -eq $LanguageOne -or $_.Lang -eq $LanguageOne } | Select-Object -First 1
    $e2 = $Catalog | Where-Object { $_.Folder -eq $LanguageTwo -or $_.Lang -eq $LanguageTwo } | Select-Object -First 1
    if (-not $e1 -or -not $e2) { Write-Error "unknown language"; exit 1 }
    $fetcher = Join-Path $root "tools\fetch-streaming-models.ps1"
    & powershell -NoProfile -ExecutionPolicy Bypass -File $fetcher -Language $e1.Folder,$e2.Folder
    Write-Host "silent mode: choice not written (not implemented yet)"
    exit 0
}

[void]$form.ShowDialog()
