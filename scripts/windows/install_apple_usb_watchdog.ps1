<#
Installs apple_usb_watchdog.ps1 as a hidden logon task for the current user,
elevated (replugging the iPhone's USB port in software needs administrator
rights), and starts it now. Run once from an elevated PowerShell:

  powershell -ExecutionPolicy Bypass -File scripts\windows\install_apple_usb_watchdog.ps1

The task runs elevated, so the script it runs is installed under Program Files,
where only administrators can change it. A copy in a user-writable folder (such
as %LOCALAPPDATA%) would let any program running as you replace it and get
administrator rights at your next logon. The log stays in
%LOCALAPPDATA%\iPhoneCameraStream.

-Uninstall removes the task and the installed copy.
#>
param([switch]$Uninstall)

$ErrorActionPreference = 'Stop'
$TaskName = 'iPhoneCameraStream Apple USB watchdog'
$InstallDir = Join-Path $env:ProgramFiles 'iPhoneCameraStream'
$Installed = Join-Path $InstallDir 'apple_usb_watchdog.ps1'
# Earlier versions installed here, in a folder the user can write to.
$OldInstalled = Join-Path (Join-Path $env:LOCALAPPDATA 'iPhoneCameraStream') 'apple_usb_watchdog.ps1'

$elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $elevated) { throw 'Run this from an elevated (Run as administrator) PowerShell.' }

function Stop-Watchdog {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" |
        # conhost --headless drops the quotes around the path, so match it bare.
        Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -notlike '*-Status*' -and
                       ($_.CommandLine -like "*-File*$Installed*" -or $_.CommandLine -like "*-File*$OldInstalled*") } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -Confirm:$false }
}

if ($Uninstall) {
    Stop-Watchdog
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
    Remove-Item $Installed, $OldInstalled -ErrorAction SilentlyContinue
    Remove-Item $InstallDir -ErrorAction SilentlyContinue   # only if empty
    Write-Output "Removed '$TaskName'."
    exit 0
}

Stop-Watchdog
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Copy-Item -Force (Join-Path $PSScriptRoot 'apple_usb_watchdog.ps1') $Installed
Remove-Item $OldInstalled -ErrorAction SilentlyContinue

# The elevated task must never run a file a standard user can change.
$usersCanWrite = (Get-Acl $Installed).Access | Where-Object {
    $_.AccessControlType -eq 'Allow' -and
    $_.IdentityReference.Value -match '\\(Users|Authenticated Users|INTERACTIVE)$|^Everyone$' -and
    # Only bits that change the file; Modify and FullControl also carry read bits.
    ($_.FileSystemRights -band [Security.AccessControl.FileSystemRights]'Write, Delete, ChangePermissions, TakeOwnership')
}
if ($usersCanWrite) { throw "Standard users can change $Installed; not installing an elevated task that runs it." }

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
Write-Output "Installed '$Installed' and started '$TaskName'. Log: $(Join-Path (Join-Path $env:LOCALAPPDATA 'iPhoneCameraStream') 'apple-usb-watchdog.log')"
