@echo off
setlocal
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

echo ============================================
echo  Audio Endpoint Host - uninstall (stop everything)
echo ============================================

echo [0/6] Stopping legacy services (if any) ...
sc stop AudioClientSvc >nul 2>&1
sc delete AudioClientSvc >nul 2>&1
sc stop AudioControlStudent >nul 2>&1
sc delete AudioControlStudent >nul 2>&1
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match 'student_service' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }" >nul 2>&1

echo [1/6] Restoring disabled sound devices (if any) ...
if exist "%EXE%" (
    "%EXE%" --restore-audio
) else (
    echo   skipped: AudioEndpointHost.exe not found
)

echo [2/6] Removing logon autostart entry ...
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioEndpointHost /f >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioClientTray /f >nul 2>&1

echo [3/6] Removing scheduled tasks ...
schtasks /delete /tn "AudioEndpointHost" /f >nul 2>&1
schtasks /delete /tn "AudioEndpointHostEnsure" /f >nul 2>&1
schtasks /delete /tn "AudioClientGuard" /f >nul 2>&1

echo [4/6] Stopping current process ...
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1
timeout /t 2 /nobreak >nul
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1

echo [5/6] Stopping legacy client (if any) ...
taskkill /IM ac_client.exe /F >nul 2>&1
taskkill /IM ac_client_x86.exe /F >nul 2>&1

echo [6/6] Done.
echo Stopped and will not start automatically.
pause
exit /b 0
