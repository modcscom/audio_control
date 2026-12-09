@echo off
if exist "%~dp0start_server.vbs" (
    start "" "%~dp0start_server.vbs"
) else (
    start /min pythonw teacher_server.py
)
exit
