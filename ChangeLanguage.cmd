@echo off
rem ===========================================================================
rem  OLAS -- change the languages
rem ===========================================================================
rem
rem  Double-click this file to open the language chooser. Pick two languages
rem  from the lists, press Start, wait for the download, and OLAS will use
rem  them from then on.
rem
rem  This file just runs tools\ChangeLanguage.ps1 with the right settings.
rem  It exists so the chooser can be opened with a double-click -- Windows
rem  will not run a .ps1 that way, and asking a user to type a command with
rem  -ExecutionPolicy Bypass is not reasonable.
rem
rem ===========================================================================

setlocal EnableExtensions
cd /d "%~dp0"
title OLAS - change languages

echo.
echo   OLAS - choose your languages
echo   ============================
echo.

set "PS1=%~dp0tools\ChangeLanguage.ps1"

if not exist "%PS1%" (
    echo   Could not find the chooser:
    echo       %PS1%
    echo.
    echo   This file and the tools folder must sit together in the OLAS
    echo   folder -- the one that came out of the OLAS zip.
    echo.
    pause
    exit /b 1
)

where powershell >nul 2>&1
if errorlevel 1 (
    echo   Windows PowerShell was not found on this machine, so the
    echo   chooser cannot open.
    echo.
    echo   Ask whoever gave you OLAS to help, or see the README for the
    echo   manual way to add a language.
    echo.
    pause
    exit /b 1
)

rem  -ExecutionPolicy Bypass is required: the default policy blocks .ps1
rem  files on most machines, and this window has to close without error.
powershell -NoProfile -ExecutionPolicy Bypass -File "%PS1%"
set "RC=%ERRORLEVEL%"

if not "%RC%"=="0" (
    echo.
    echo   The chooser closed with an error (code %RC%).
    echo   Nothing already downloaded has been lost -- run this file again.
    echo.
    pause
)

endlocal
