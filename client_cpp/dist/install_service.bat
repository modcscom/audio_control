@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

echo Installing Audio Endpoint Host service ...
echo WARNING: service mode runs in session 0 and CANNOT block volume keys.
echo          Use install_autostart.bat instead unless you know you need a service.
set "EXE=%~dp0AudioEndpointHost.exe"
if not exist "%EXE%" set "EXE=%~dp0AudioEndpointHost32.exe"
if not exist "%EXE%" (
    echo [ERROR] AudioEndpointHost.exe or AudioEndpointHost32.exe not found next to this script.
    pause
    exit /b 1
)
"%EXE%" --install
set "RC=%errorlevel%"
if not "%RC%"=="0" echo [ERROR] Service installation failed with exit code %RC%.
exit /b %RC%
