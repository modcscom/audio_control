@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

schtasks /End /TN "AudioVolumeConsole" >nul 2>&1
schtasks /Delete /TN "AudioVolumeConsole" /F
echo Done.
pause
