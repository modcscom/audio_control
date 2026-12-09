@echo off
setlocal
cd /d "%~dp0"

where python >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Python 3.9+ not found in PATH.
    echo Install Python and add it to PATH, then retry.
    pause
    exit /b 1
)

echo Starting volume console on http://127.0.0.1:8080 ...
python console_server.py
echo.
echo Console stopped.
pause
