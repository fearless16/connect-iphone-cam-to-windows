<#
Installs apple_usb_watchdog.ps1 as a hidden logon task for the current user,
elevated (restarting the iPhone's USB data interface needs administrator
rights), and starts it now. Run once from an elevated PowerShell:

  powershell -ExecutionPolicy Bypass -File scripts\windows\install_apple_usb_watchdog.ps1

-Uninstall removes the task and the installed copy.
#>
param([switch]$Uninstall)

$ErrorActionPreference = 'Stop'
$TaskName = 'iPhoneCameraStream Apple USB watchdog'
$InstallDir = Join-Path $env:LOCALAPPDATA 'iPhoneCameraStream'
$Installed = Join-Path $InstallDir 'apple_usb_watchdog.ps1'

$elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $elevated) { throw 'Run this from an elevated (Run as administrator) PowerShell.' }

function Stop-Watchdog {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" |
        # conhost --headless drops the quotes around the path, so match it bare.
        Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -like "*-File*$Installed*" -and
                       $_.CommandLine -notlike '*-Status*' } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -Confirm:$false }
}

if ($Uninstall) {
    Stop-Watchdog
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
    Remove-Item $Installed -ErrorAction SilentlyContinue
    Write-Output "Removed '$TaskName'."
    exit 0
}

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Stop-Watchdog
Copy-Item -Force (Join-Path $PSScriptRoot 'apple_usb_watchdog.ps1') $Installed

# conhost --headless runs PowerShell with no console window at all.
$action = New-ScheduledTaskAction -Execute "$env:WINDIR\System32\conhost.exe" `
    -Argument "--headless `"$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe`" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$Installed`""
$user = "$env:USERDOMAIN\$env:USERNAME"
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
    -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal `
    -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $TaskName
Write-Output "Installed and started '$TaskName'. Log: $(Join-Path $InstallDir 'apple-usb-watchdog.log')"
