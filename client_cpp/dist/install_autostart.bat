@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "EXE=%~dp0AudioEndpointHost.exe"
if not exist "%EXE%" set "EXE=%~dp0AudioEndpointHost32.exe"
if not exist "%EXE%" (
    echo [ERROR] AudioEndpointHost.exe not found next to this script.
    pause
    exit /b 1
)

echo ============================================
echo  Audio Endpoint Host - install
echo ============================================

echo [0/4] Removing previous installation ...
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioClientTray /f >nul 2>&1
schtasks /delete /tn "AudioClientGuard" /f >nul 2>&1
schtasks /delete /tn "AudioEndpointHost" /f >nul 2>&1
taskkill /IM ac_client.exe /F >nul 2>&1
taskkill /IM ac_client_x86.exe /F >nul 2>&1
rem IMPORTANT: kill the CURRENT audio host too, otherwise the freshly
rem copied exe never takes effect (single instance mutex makes the new
rem process exit immediately while the old image keeps running).
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1
ping -n 3 127.0.0.1 >nul

echo [1/4] Adding logon autostart entry ...
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioEndpointHost /t REG_SZ /d "\"%EXE%\"" /f >nul
if errorlevel 1 (
    echo [ERROR] Failed to write registry.
    pause
    exit /b 1
)

echo [2/4] Registering watchdog task (every 5 minutes) ...
schtasks /create /tn "AudioEndpointHost" /tr "\"%EXE%\" --ensure" /sc minute /mo 5 /f >nul
if errorlevel 1 (
    echo [WARN] Could not register scheduled task. The built-in guard still works,
    echo        but a full kill of both processes will not be auto-restarted.
)

echo [3/4] Starting now ...
start "" "%EXE%"

echo [4/4] Done. Running in the notification area.
echo NOTE: if the console is unreachable, edit AudioEndpointHost.ini host= first.
echo To remove everything, run uninstall_autostart.bat as Administrator.
pause
exit /b 0
