@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

echo Adding firewall rules for TCP 8888 and 8080 ...
netsh advfirewall firewall delete rule name="AudioVolumeConsole-8888" >nul 2>&1
netsh advfirewall firewall delete rule name="AudioVolumeConsole-8080" >nul 2>&1
netsh advfirewall firewall add rule name="AudioVolumeConsole-8888" dir=in action=allow protocol=TCP localport=8888
netsh advfirewall firewall add rule name="AudioVolumeConsole-8080" dir=in action=allow protocol=TCP localport=8080
echo Done.
pause
