@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

echo ============================================
echo  Audio Endpoint Host - connection diagnostics
echo  (why the console cannot see this PC)
echo ============================================
echo.

set "OK=1"

rem ---------- 1. config ----------
echo [1/6] AudioEndpointHost.ini
if not exist "AudioEndpointHost.ini" (
    echo      FAIL: AudioEndpointHost.ini missing
    set "OK=0"
    goto :procs
)
set "HOST="
set "PORT="
for /f "usebackq tokens=1,2 delims==" %%a in (`findstr /b /i "host port" AudioEndpointHost.ini`) do (
    if /i "%%a"=="host" set "HOST=%%b"
    if /i "%%a"=="port" set "PORT=%%b"
)
if not defined PORT set "PORT=8888"
echo      host = !HOST!
echo      port = !PORT!
if "!HOST!"=="192.168.1.10" (
    echo      FAIL: host is still the sample value 192.168.1.10
    set "OK=0"
)
if "!HOST!"=="127.0.0.1" (
    echo      FAIL: host points to this PC, the console will never see it
    set "OK=0"
)

rem ---------- 2. process ----------
:procs
echo.
echo [2/6] client process
set "RUN="
for /f "tokens=1" %%p in ('tasklist /fi "imagename eq AudioEndpointHost.exe" /nh 2^>nul ^| findstr /i /c:"AudioEndpointHost.exe"') do set "RUN=1"
for /f "tokens=1" %%p in ('tasklist /fi "imagename eq AudioEndpointHost32.exe" /nh 2^>nul ^| findstr /i /c:"AudioEndpointHost32.exe"') do set "RUN=1"
if defined RUN (
    echo      running
) else (
    echo      FAIL: not running - run install_autostart.bat
    set "OK=0"
)

rem ---------- 3. tcp ----------
echo.
echo [3/6] TCP connect !HOST!:!PORT!
if defined HOST (
    powershell -NoProfile -Command "$c=New-Object Net.Sockets.TcpClient;$a=$c.BeginConnect('!HOST!',!PORT!,$null,$null);if($a.AsyncWaitHandle.WaitOne(2500)){try{$c.EndConnect($a);'      OK: console reachable'}catch{'      FAIL: port refused (firewall or console down)'}}else{'      FAIL: timeout (wrong IP or blocked)'};$c.Close()"
) else (
    echo      SKIP: no host configured
)

rem ---------- 4. log ----------
echo.
echo [4/6] logs\AudioEndpointHost.log (last 8 lines)
if exist "logs\AudioEndpointHost.log" (
    powershell -NoProfile -Command "Get-Content -LiteralPath 'logs\AudioEndpointHost.log' -Tail 8"
) else (
    echo      no log file yet - the client has never started from this folder
)

rem ---------- 5. summary ----------
echo.
echo [5/6] summary
if "!OK!"=="1" (
    echo      Config looks fine. If the console still lists nothing, check:
    echo        - console service on the teacher PC is running
    echo        - TCP !PORT! inbound allowed on the teacher PC
    echo        - both PCs are on the same subnet
) else (
    echo      Problems found above, fix them first.
)

rem ---------- 6. doctor ----------
echo.
echo [6/6] audio devices, processes, saved policy
set "DRV="
set "DARCH=%PROCESSOR_ARCHITECTURE%"
if /i "%DARCH%"=="x86" if defined PROCESSOR_ARCHITEW6432 set "DARCH=%PROCESSOR_ARCHITEW6432%"
if /i "%DARCH%"=="x86" (
    if exist "AudioEndpointHost32.exe" set "DRV=AudioEndpointHost32.exe"
) else (
    if exist "AudioEndpointHost.exe" set "DRV=AudioEndpointHost.exe"
)
if not defined DRV if exist "AudioEndpointHost.exe" set "DRV=AudioEndpointHost.exe"
if not defined DRV if exist "AudioEndpointHost32.exe" set "DRV=AudioEndpointHost32.exe"
if defined DRV (
    start "aeh_doctor" /wait "!DRV!" --doctor --no-pause
)
if exist "logs\doctor.txt" (
    echo.
    echo ---- logs\doctor.txt ----
    powershell -NoProfile -Command "Get-Content -LiteralPath 'logs\doctor.txt' -Encoding UTF8"
    echo ---- end of report ----
) else (
    echo      doctor report not generated - check that AudioEndpointHost.exe runs
)
echo.
echo ---- volume flyout probe (optional) ----
echo   close_volume_ui closes the Windows volume panel while locked.
echo   If the panel still opens on this PC, open the panel first, then run:
echo      AudioEndpointHost.exe --probe-ui
echo   and send us logs\probe_ui.txt
echo.
pause
