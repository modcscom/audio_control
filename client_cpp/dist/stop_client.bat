@echo off
cd /d "%~dp0"

echo ============================================
echo  Audio Endpoint Host - stop before upgrade
echo ============================================
echo [1/3] Removing watchdog tasks and legacy services ...
schtasks /delete /tn "AudioEndpointHost" /f >nul 2>&1
schtasks /delete /tn "AudioEndpointHostEnsure" /f >nul 2>&1
schtasks /delete /tn "AudioClientGuard" /f >nul 2>&1
sc stop AudioClientSvc >nul 2>&1
sc delete AudioClientSvc >nul 2>&1
sc stop AudioControlStudent >nul 2>&1
sc delete AudioControlStudent >nul 2>&1
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match 'student_service' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }" >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioEndpointHost /f >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v AudioClientTray /f >nul 2>&1

echo [2/3] Ending running clients ...
taskkill /IM AudioEndpointHost.exe /F >nul 2>&1
taskkill /IM AudioEndpointHost32.exe /F >nul 2>&1
taskkill /IM ac_client.exe /F >nul 2>&1
taskkill /IM ac_client_x86.exe /F >nul 2>&1
taskkill /IM SndVol.exe /F >nul 2>&1
ping -n 3 127.0.0.1 >nul

echo [3/3] Done. No client should be running now.
echo.
echo Next steps:
echo   1. copy the new AudioEndpointHost.exe / .ini into this folder
echo      (it will fail to copy while a client is still running)
echo   2. run install_autostart.bat to restart it
echo.
pause
