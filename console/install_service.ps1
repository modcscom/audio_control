# Register the console server as a boot-start scheduled task running as SYSTEM.
# Called by install_service.bat (env vars AC_PYW / AC_SCRIPT / AC_WORKDIR).
# Pure ASCII on purpose: safe for Windows PowerShell 5.1 regardless of BOM.

$ErrorActionPreference = 'Stop'
$taskName = 'AudioVolumeConsole'

$pyw     = $env:AC_PYW
$script  = $env:AC_SCRIPT
$workdir = $env:AC_WORKDIR
if ($workdir) { $workdir = $workdir.TrimEnd('\') }

if (-not $pyw -or -not (Test-Path -LiteralPath $pyw)) {
    Write-Host "[ERROR] pythonw/python not found: $pyw"
    exit 1
}
if (-not $script -or -not (Test-Path -LiteralPath $script)) {
    Write-Host "[ERROR] console_server.py not found: $script"
    exit 1
}

# Remove any previous registration (ignore "not found").
try {
    Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
} catch { }

$action = New-ScheduledTaskAction -Execute $pyw -Argument ('"' + $script + '"') -WorkingDirectory $workdir
$trigger = New-ScheduledTaskTrigger -AtStartup
try { $trigger.Delay = 'PT15S' } catch { }

$principal = New-ScheduledTaskPrincipal -UserId 'NT AUTHORITY\SYSTEM' -LogonType ServiceAccount -RunLevel Highest

# Key fixes compared with plain "schtasks /Create":
#   * ExecutionTimeLimit = 0 -> schtasks default kills the task after 72 hours
#   * RestartOnFailure -> auto restart if python crashes
#   * StartWhenAvailable / battery flags -> never silently skipped
#   * MultipleInstances IgnoreNew -> no duplicate instance at boot
$settings = New-ScheduledTaskSettingsSet `
    -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable `
    -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
    -MultipleInstances IgnoreNew

Register-ScheduledTask -TaskName $taskName -Action $action -Trigger $trigger `
    -Principal $principal -Settings $settings `
    -Description 'Audio Volume Console - teacher side console (boot start, SYSTEM)' -Force | Out-Null

Write-Host "Task registered. Starting now ..."
Start-ScheduledTask -TaskName $taskName

# Read ports back from settings.json so custom ports are verified too.
$webPort = 8080
$cliPort = 8888
$settingsFile = Join-Path $workdir 'settings.json'
if (Test-Path -LiteralPath $settingsFile) {
    try {
        $s = Get-Content -LiteralPath $settingsFile -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($s.web_port)    { $webPort = [int]$s.web_port }
        if ($s.client_port) { $cliPort = [int]$s.client_port }
    } catch { }
}

$listening = $false
for ($i = 0; $i -lt 20; $i++) {
    Start-Sleep -Seconds 1
    $conn = Get-NetTCPConnection -State Listen -LocalPort $webPort -ErrorAction SilentlyContinue
    if ($conn) { $listening = $true; break }
}

$task = Get-ScheduledTask -TaskName $taskName
$info = $task | Get-ScheduledTaskInfo
$code = [int64]$info.LastTaskResult

Write-Host ""
Write-Host ("Task state      : {0}" -f $task.State)
Write-Host ("Last run time   : {0}" -f $info.LastRunTime)
Write-Host ("Last result     : 0x{0:X} ({1})" -f $code, $code)
Write-Host ("Listening {0,-5} : {1}" -f $webPort, $listening)
Write-Host ("Listening {0,-5} : {1}" -f $cliPort, ( [bool](Get-NetTCPConnection -State Listen -LocalPort $cliPort -ErrorAction SilentlyContinue) ))

if ($listening) {
    Write-Host ""
    Write-Host "[OK] Console is listening. Auto-start at boot is configured."
    exit 0
}

Write-Host ""
Write-Host "[ERROR] Console did not start listening on port $webPort."
Write-Host "        Last result 0x{0:X}. Check:" -f $code
Write-Host "        1) console.log under $workdir"
Write-Host "        2) diagnose_service.bat output"
Write-Host "        3) whether port $webPort is already used by another instance"
exit 1
