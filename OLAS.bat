@echo off
rem OLAS launcher.
rem
rem Windows cannot attach an icon to a .bat file -- the shell draws batch files
rem with the generic prompt glyph. To get the OLAS wave on the desktop and in
rem the taskbar, this script creates a .lnk shortcut pointing at olas_win.exe
rem with OLAS.ico, and uses it from then on. The shortcut is what you pin or
rem launch; this file stays as the thing you can double-click straight out of
rem the zip.
setlocal
cd /d "%~dp0"

set "EXE=%~dp0olas_win.exe"
if not exist "%EXE%" set "EXE=%~dp0build\olas_win.exe"
if not exist "%EXE%" (
    echo.
    echo OLAS: olas_win.exe not found.
    echo   Looked in this folder and in build\.
    echo   Build it first:  setup.ps1 then cmake, per README.md
    echo.
    pause
    exit /b 1
)

rem ---- self-iconising shortcut -------------------------------------------
rem Written next to the app, and launched instead of the exe so the taskbar
rem and alt-tab entry carry the icon. Best-effort: if the shortcut cannot be
rem made, fall back to running the exe directly.
set "LNK=%~dp0OLAS.lnk"
set "ICO=%~dp0OLAS.ico"

rem  The shortcut is rebuilt every run rather than only when missing.
rem
rem  An older version of this file wrote "-l en,es" into it, and a shortcut is
rem  created once and reused, so simply changing the arguments here would
rem  never reach anyone who already had one: their old .lnk would keep forcing
rem  English and Spanish for ever, and the model picked in Options would look
rem  like it never saved.
rem
rem  Detecting the bad arguments is not reliable -- a .lnk stores them as
rem  UTF-16, so a plain text search for "-l en,es" does not match. Rebuilding
rem  unconditionally sidesteps that, and costs one cscript call.
if exist "%LNK%" del "%LNK%" >nul 2>&1

if not exist "%LNK%" if exist "%ICO%" (
    set "TMPVBS=%TEMP%\olas_mklnk.vbs"
    > "%TMPVBS%" echo Set s = CreateObject("WScript.Shell")
    >>"%TMPVBS%" echo Set l = s.CreateShortcut("%LNK%")
    >>"%TMPVBS%" echo l.TargetPath = "%EXE%"
    >>"%TMPVBS%" echo l.WorkingDirectory = "%~dp0"
    >>"%TMPVBS%" echo l.IconLocation = "%ICO%"
    rem  No arguments. Passing "-l en,es" here (as this used to) overrides
    rem  olas-languages.txt: the command line always wins over the saved
    rem  choice, so the app would load English and Spanish on every launch no
    rem  matter which model the user had picked -- from the Settings menu or
    rem  from ChangeLanguage.cmd. Without the flag the app reads the saved
    rem  choice, and falls back to English and Spanish only when there is no
    rem  choice to read, which is the first run.
    >>"%TMPVBS%" echo l.Save
    cscript //nologo "%TMPVBS%" >nul 2>&1
    del "%TMPVBS%" >nul 2>&1
)

if exist "%LNK%" (
    start "" "%LNK%"
) else (
    rem  No "-l en,es": see the note above. It would override the saved
    rem  model choice.
    start "" "%EXE%"
)
endlocal
