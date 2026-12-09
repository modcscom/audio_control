@echo off
setlocal
cd /d "%~dp0.."

echo ============================================
echo  AudioClient - legacy Python client (test)
echo ============================================
echo.

rem The package imports "common.protocol" and "client.*", so the working
rem directory MUST be the project root (parent of client\).
if not exist "%~dp0..\common\protocol.py" (
    echo [ERROR] common\protocol.py not found.
    echo         common\ and client\ must be sibling folders:
    echo             ^<root^>\common\protocol.py
    echo             ^<root^>\client\student_service.py
    echo         You copied only the client folder. Copy the whole project again.
    pause
    exit /b 1
)

where python >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Python not found in PATH. Install Python 3.9+ and retry.
    pause
    exit /b 1
)

findstr /i /c:"127.0.0.1" "%~dp0config.json" >nul 2>&1
if not errorlevel 1 (
    echo [WARN] config.json still points to 127.0.0.1
    echo        The console will never see this PC.
    echo        Edit client\config.json and set server_host to the teacher PC IP.
    echo.
)

echo Starting ... press Ctrl+C to stop.
echo.
python -m client.student_service
echo.
echo Client exited.
pause
