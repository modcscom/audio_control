@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "EXE="
set "ARCH=%PROCESSOR_ARCHITECTURE%"
if /i "%ARCH%"=="x86" if defined PROCESSOR_ARCHITEW6432 set "ARCH=%PROCESSOR_ARCHITEW6432%"
if /i "%ARCH%"=="x86" (
    if exist "%~dp0AudioEndpointHost32.exe" set "EXE=%~dp0AudioEndpointHost32.exe"
) else (
    if exist "%~dp0AudioEndpointHost.exe" set "EXE=%~dp0AudioEndpointHost.exe"
)
if not defined EXE if exist "%~dp0AudioEndpointHost.exe" set "EXE=%~dp0AudioEndpointHost.exe"
if not defined EXE if exist "%~dp0AudioEndpointHost32.exe" set "EXE=%~dp0AudioEndpointHost32.exe"
if not defined EXE (
    echo [ERROR] AudioEndpointHost.exe not found next to this script.
    pause
    exit /b 1
)

rem Administrator is required: the client must run elevated so the teacher
rem console can really disable the sound card (PnP device disable).
fltmc >nul 2>&1
if errorlevel 1 net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    echo         Elevated startup is required for the "disable sound card" feature.
    pause
    exit /b 1
)

echo ============================================
echo  Audio Endpoint Host - install
echo ============================================

echo [0/4] Removing previous installation ...
rem Legacy Windows services run in Session 0: the Local\ mutex cannot see them,
rem so they keep connecting with the same computer name and fight the tray
rem client forever (the console log spams "duplicate registration"). Stop and
rem delete them before installing the logon task.
sc stop AudioClientSvc >nul 2>&1
sc delete AudioClientSvc >nul 2>&1
sc stop AudioControlStudent >nul 2>&1
sc delete AudioControlStudent >nul 2>&1
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match 'student_service' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }" >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioClientTray /f >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioEndpointHost /f >nul 2>&1
schtasks /delete /tn "AudioClientGuard" /f >nul 2>&1
schtasks /delete /tn "AudioEndpointHost" /f >nul 2>&1
schtasks /delete /tn "AudioEndpointHostEnsure" /f >nul 2>&1
taskkill /IM ac_client.exe /F >nul 2>&1
taskkill /IM ac_client_x86.exe /F >nul 2>&1
rem IMPORTANT: kill the CURRENT audio host too, otherwise the freshly
rem copied exe never takes effect (single instance mutex makes the new
rem process exit immediately while the old image keeps running).
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1
ping -n 3 127.0.0.1 >nul

echo [1/4] Registering elevated logon task ...
schtasks /create /tn "AudioEndpointHost" /tr "\"%EXE%\"" /sc onlogon /rl HIGHEST /f >nul
if errorlevel 1 (
    echo [ERROR] Failed to register logon task.
    pause
    exit /b 1
)

echo [2/4] Registering watchdog task (every 5 minutes, elevated) ...
schtasks /create /tn "AudioEndpointHostEnsure" /tr "\"%EXE%\" --ensure" /sc minute /mo 5 /rl HIGHEST /f >nul
if errorlevel 1 (
    echo [WARN] Could not register watchdog task. The built-in guard still works,
    echo        but a full kill of both processes will not be auto-restarted.
)

echo [3/4] Starting now (elevated) ...
start "" "%EXE%"

echo [4/4] Done. Running in the notification area as Administrator.
echo NOTE: if the console is unreachable, edit AudioEndpointHost.ini host= first.
echo To remove everything, run uninstall_autostart.bat as Administrator.
pause
exit /b 0
