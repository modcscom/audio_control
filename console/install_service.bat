@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

set "PYW="
for %%I in (pythonw.exe) do set "PYW=%%~$PATH:I"
if not defined PYW (
    echo [ERROR] pythonw.exe not found in PATH.
    pause
    exit /b 1
)

echo Registering AudioVolumeConsole to start at boot as SYSTEM ...
schtasks /Create /TN "AudioVolumeConsole" /TR "\"%PYW%\" \"%~dp0console_server.py\"" /SC ONSTART /RU SYSTEM /RL HIGHEST /F
if errorlevel 1 (
    echo [ERROR] Failed to create scheduled task.
    pause
    exit /b 1
)

schtasks /Run /TN "AudioVolumeConsole"
echo.
echo Done. Console: http://127.0.0.1:8080
echo Remove with uninstall_service.bat
pause
