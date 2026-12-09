@echo off
setlocal
cd /d "%~dp0"

echo ============================================
echo  Audio Endpoint Host - uninstall (stop everything)
echo ============================================

echo [1/5] Removing logon autostart entry ...
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioEndpointHost /f >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioClientTray /f >nul 2>&1

echo [2/5] Removing watchdog task ...
schtasks /delete /tn "AudioEndpointHost" /f >nul 2>&1
schtasks /delete /tn "AudioClientGuard" /f >nul 2>&1

echo [3/5] Stopping current process ...
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1
timeout /t 2 /nobreak >nul
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1

echo [4/5] Stopping legacy client (if any) ...
taskkill /IM ac_client.exe /F >nul 2>&1
taskkill /IM ac_client_x86.exe /F >nul 2>&1

echo [5/5] Done.
echo Stopped and will not start automatically.
pause
exit /b 0
