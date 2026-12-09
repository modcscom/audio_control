@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

echo Removing Audio Endpoint Host service ...
set "EXE=%~dp0AudioEndpointHost.exe"
if not exist "%EXE%" set "EXE=%~dp0AudioEndpointHost32.exe"
"%EXE%" --uninstall
exit /b %errorlevel%
