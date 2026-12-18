@echo off
setlocal
cd /d "%~dp0"

echo ===== 1. Scheduled task (raw) =====
schtasks /Query /TN "AudioVolumeConsole" /V /FO LIST
if errorlevel 1 (
    echo.
    echo [WARN] Task "AudioVolumeConsole" is NOT registered.
    echo        Run install_service.bat as Administrator first.
    pause
    exit /b 1
)

echo.
echo ===== 2. Task summary =====
powershell -NoProfile -Command "$t = Get-ScheduledTask -TaskName 'AudioVolumeConsole' -ErrorAction SilentlyContinue; if ($t) { 'State           : ' + $t.State; 'UserId          : ' + $t.Principal.UserId; 'RunLevel        : ' + $t.Principal.RunLevel; 'Execute         : ' + $t.Actions[0].Execute; 'Arguments       : ' + $t.Actions[0].Arguments; 'WorkingDirectory: ' + $t.Actions[0].WorkingDirectory; $i = $t | Get-ScheduledTaskInfo; 'LastRunTime     : ' + $i.LastRunTime; 'LastTaskResult  : 0x{0:X}' -f [int64]$i.LastTaskResult; 'NextRunTime     : ' + $i.NextRunTime; 'MissedRuns      : ' + $i.NumberOfMissedRuns } else { '[WARN] Get-ScheduledTask not available on this system' }"

echo.
echo ===== 3. Boot time =====
powershell -NoProfile -Command "'LastBootUpTime  : ' + (Get-CimInstance Win32_OperatingSystem).LastBootUpTime"

echo.
echo ===== 4. Python processes =====
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { $_.Name -eq 'pythonw.exe' -or $_.Name -eq 'python.exe' } | ForEach-Object { [string]$_.ProcessId + '  ' + $_.CommandLine }"

echo.
echo ===== 5. Listening ports 8080 / 8888 =====
netstat -ano | findstr ":8080 :8888"

echo.
echo ===== 6. Recent console.log (last 15 lines) =====
powershell -NoProfile -Command "if (Test-Path -LiteralPath (Join-Path $PWD 'console.log')) { Get-Content -LiteralPath (Join-Path $PWD 'console.log') -Tail 15 -Encoding UTF8 } else { 'console.log not found' }"

echo.
echo Tips:
echo   0x41301 on LastTaskResult means the task is still running (normal).
echo   0x0       means it exited cleanly (bad for a resident service - check console.log).
echo   0x1/0x2/0x80070002 means pythonw path or console_server.py not found by SYSTEM.
echo   0x80070005 means access denied (folder/disk permissions).
echo   Empty LastRunTime after a reboot means the boot trigger never fired.
echo.
pause
