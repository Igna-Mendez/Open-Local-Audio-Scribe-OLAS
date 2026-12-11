@echo off
rem OLAS2.bat - start Olas 2 with the models and config beside this file.
rem
rem The executable resolves its models, config, transcript and debug log
rem relative to ITS OWN directory, not the working directory, so this launcher
rem is a convenience rather than a necessity. Change directory anyway so any
rem relative path a user passes on the command line also behaves predictably.
cd /d "%~dp0"

if not exist "olas2.exe" (
    echo.
    echo   olas2.exe is not here.
    echo.
    echo   Build it first:
    echo     cmake -B build
    echo     cmake --build build --config Release
    echo   and copy build\olas2.exe next to this file, or run this .bat
    echo   from the folder that contains it.
    echo.
    pause
    exit /b 1
)

if not exist "models\parakeet-tdt-0.6b-v3-q8_0.gguf" (
    echo.
    echo   The Parakeet model is missing.
    echo.
    echo   Run this once to download it (about 640 MiB):
    echo     powershell -ExecutionPolicy Bypass -File tools\fetch-models.ps1
    echo.
    choice /c YN /m "Download now"
    if errorlevel 2 goto :nope
    powershell -ExecutionPolicy Bypass -File tools\fetch-models.ps1
    if errorlevel 1 (
        echo.
        echo   Download failed. See the messages above.
        pause
        exit /b 1
    )
    goto :run
)

:nope
:run
start "" "olas2.exe" %*
