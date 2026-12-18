@echo off
setlocal
cd /d "%~dp0"

rem ---- require Administrator ----
fltmc >nul 2>&1
if errorlevel 1 net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please run this script as Administrator.
    pause
    exit /b 1
)

rem ---- locate the real pythonw.exe (avoid Store alias pitfalls) ----
set "PYEXE="
for /f "usebackq delims=" %%I in (`python -c "import sys;print(sys.executable)" 2^>nul`) do set "PYEXE=%%I"
if not defined PYEXE (
    for /f "delims=" %%I in ('where python.exe 2^>nul') do if not defined PYEXE set "PYEXE=%%I"
)
if not defined PYEXE (
    echo [ERROR] Python not found in PATH.
    pause
    exit /b 1
)
for %%F in ("%PYEXE%") do if exist "%%~dpFpythonw.exe" (set "PYW=%%~dpFpythonw.exe") else (set "PYW=%PYEXE%")

if not exist "%~dp0console_server.py" (
    echo [ERROR] console_server.py not found next to this script.
    pause
    exit /b 1
)

echo Python : %PYW%
echo Script : %~dp0console_server.py
echo.
echo Registering scheduled task "AudioVolumeConsole" (boot start, SYSTEM) ...

set "AC_PYW=%PYW%"
set "AC_SCRIPT=%~dp0console_server.py"
set "AC_WORKDIR=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_service.ps1"
set "RC=%ERRORLEVEL%"

echo.
if "%RC%"=="0" (
    echo Done. Task is running now and will start automatically at boot.
    echo Console: http://127.0.0.1:8080
    echo Check status anytime with diagnose_service.bat
    echo Remove with uninstall_service.bat
) else (
    echo [ERROR] Installation or verification failed ^(exit %RC%^).
    echo Run diagnose_service.bat and check console.log for details.
)
pause
exit /b %RC%
