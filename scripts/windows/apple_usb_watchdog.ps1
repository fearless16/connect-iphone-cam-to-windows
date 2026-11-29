<#
Keeps the Apple USB service (usbmuxd, from the Microsoft Store "Apple Devices"
app) usable for receiver.exe, without ever opening the Apple Devices window.

Two failures this repairs on its own, checked every second while an iPhone is
connected (every 5 seconds otherwise):
  1. The service is not running (it was closed or crashed; Apple only starts it
     at logon or when the Apple Devices window opens). The watchdog starts it
     hidden, inside the app's package, with nothing on screen.
  2. Windows has the iPhone's USB data interface, but the service lists no
     iPhone for 3 seconds (the phone stopped answering on usbmux; it never
     comes back by itself). The watchdog replugs the iPhone in software: it asks the USB hub to
     power-cycle that one port (IOCTL_USB_HUB_CYCLE_PORT). Never
     `pnputil /restart-device` on the whole composite device: Windows keeps its
     photo interface open, so that leaves it "pending reboot". After two failed
     repairs it shows one notification: the phone itself must be unlocked
     (iOS USB Restricted Mode), which no PC-side step can do.

Each connect logs which USB controller the iPhone is on. On AMD boards, ports
on the chipset controller (PCI device 1022:43xx, behind a PCIe switch) are the
ones known for USB dropouts; a port on a CPU controller is the hardware fix.

Install it as a logon task with scripts\windows\install_apple_usb_watchdog.ps1.
Run with -Status to print one check and exit. Log:
%LOCALAPPDATA%\iPhoneCameraStream\apple-usb-watchdog.log (capped at 1 MB).
#>
param([switch]$Status)

$ErrorActionPreference = 'Stop'
$PackageName = 'AppleInc.AppleDevices'
$AppleProcesses = 'AppleMobileDeviceLauncher', 'AppleMobileDeviceProcess', 'AppleMobileDeviceHelper'
$LogDir = Join-Path $env:LOCALAPPDATA 'iPhoneCameraStream'
$LogFile = Join-Path $LogDir 'apple-usb-watchdog.log'
$PollConnectedSeconds = 1      # while an iPhone is connected or being repaired
$PollIdleSeconds = 5           # no iPhone plugged in
$LostBeforeRepairSeconds = 3   # usbmuxd lists no iPhone this long while it is plugged in
$PlugInGraceSeconds = 8        # a freshly plugged (or replugged) iPhone gets this long to appear
$RepairSpacingSeconds = 8

function Write-Log([string]$Message) {
    if (-not (Test-Path $LogDir)) { New-Item -ItemType Directory -Path $LogDir | Out-Null }
    if ((Test-Path $LogFile) -and (Get-Item $LogFile).Length -gt 1MB) {
        Move-Item -Force $LogFile "$LogFile.old"
    }
    $line = '{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $Message
    Add-Content -Path $LogFile -Value $line
    if ($Status) { Write-Output $line }
}

function Read-Exact([IO.Stream]$Stream, [int]$Count) {
    $buffer = New-Object byte[] $Count
    $read = 0
    while ($read -lt $Count) {
        $n = $Stream.Read($buffer, $read, $Count - $read)
        if ($n -le 0) { throw 'usbmuxd closed the connection' }
        $read += $n
    }
    return , $buffer
}

# Number of iPhones usbmuxd reports over USB, or -1 when usbmuxd is not
# answering on 127.0.0.1:27015.
function Get-UsbmuxUsbDeviceCount {
    $client = New-Object Net.Sockets.TcpClient
    try {
        if (-not $client.ConnectAsync('127.0.0.1', 27015).Wait(1500)) { return -1 }
        $stream = $client.GetStream()
        $stream.ReadTimeout = 2000
        $stream.WriteTimeout = 2000
        $plist = '<?xml version="1.0" encoding="UTF-8"?><!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd"><plist version="1.0"><dict><key>MessageType</key><string>ListDevices</string><key>ClientVersionString</key><string>apple-usb-watchdog</string><key>ProgName</key><string>apple-usb-watchdog</string></dict></plist>'
        $body = [Text.Encoding]::UTF8.GetBytes($plist)
        $header = New-Object byte[] 16
        [BitConverter]::GetBytes([uint32](16 + $body.Length)).CopyTo($header, 0)
        [BitConverter]::GetBytes([uint32]1).CopyTo($header, 4)   # protocol version
        [BitConverter]::GetBytes([uint32]8).CopyTo($header, 8)   # plist message
        [BitConverter]::GetBytes([uint32]1).CopyTo($header, 12)  # tag
        $stream.Write($header, 0, 16)
        $stream.Write($body, 0, $body.Length)
        $replyHeader = Read-Exact $stream 16
        $length = [int][BitConverter]::ToUInt32($replyHeader, 0) - 16
        if ($length -le 0 -or $length -gt 1MB) { return -1 }
        $reply = [Text.Encoding]::UTF8.GetString((Read-Exact $stream $length))
        return ([regex]::Matches($reply, '<key>ConnectionType</key>\s*<string>USB</string>')).Count
    } catch {
        return -1
    } finally {
        $client.Dispose()
    }
}

# The iPhone's usbmux data interface (Apple VID 05AC, iPhone/iPad PIDs 12xx,
# interface MI_01), or $null when no iPhone is plugged in.
function Get-IPhoneDataInterface {
    Get-PnpDevice -PresentOnly -Class USBDevice -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like 'USB\VID_05AC&PID_12*&MI_01\*' -and $_.Status -eq 'OK' } |
        Select-Object -First 1
}

# "<controller name> (PCI vvvv:dddd), chipset|CPU" for the USB host controller
# above the iPhone. AMD chipset (Promontory) controllers are 1022:43xx.
function Get-IPhoneUsbController($DataInterface) {
    try {
        $id = (Get-PnpDeviceProperty -InstanceId $DataInterface.InstanceId -KeyName DEVPKEY_Device_Parent).Data
        while ($id -and $id -notlike 'PCI\*') {
            $id = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Parent).Data
        }
        if (-not $id) { return 'unknown controller' }
        $name = (Get-PnpDevice -InstanceId $id).FriendlyName
        if ($id -notmatch 'VEN_([0-9A-F]{4})&DEV_([0-9A-F]{4})') { return $name }
        $where = if ($Matches[1] -eq '1022' -and $Matches[2] -like '43*') { 'AMD chipset: move the cable to a CPU port' }
                 elseif ($Matches[1] -eq '1022') { 'AMD CPU' } else { 'other' }
        return "$name (PCI $($Matches[1]):$($Matches[2]), $where)"
    } catch {
        return "unknown controller: $($_.Exception.Message)"
    }
}

# "Port_#nnnn.Hub_#nnnn on <hub>" of a USB device (the iPhone's composite device).
function Get-UsbPortKey([string]$DeviceInstanceId) {
    $hub = (Get-PnpDeviceProperty -InstanceId $DeviceInstanceId -KeyName DEVPKEY_Device_Parent).Data
    $location = (Get-PnpDeviceProperty -InstanceId $DeviceInstanceId -KeyName DEVPKEY_Device_LocationInfo).Data
    return "$location on $hub"
}

# True when Windows shows "Unknown USB Device (Device Descriptor Request Failed)"
# on the given port: something is plugged in but cannot even be read, which is an
# electrical link fault (port, cable or the phone's connector), not software.
function Test-FailedDeviceOnPort([string]$PortKey) {
    foreach ($d in Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
                 Where-Object { $_.InstanceId -like 'USB\VID_0000&PID_000*' }) {
        if ((Get-UsbPortKey $d.InstanceId) -eq $PortKey) { return $true }
    }
    return $false
}

function Start-AppleUsbService {
    $package = Get-AppxPackage $PackageName | Select-Object -First 1
    if (-not $package) { Write-Log 'Apple Devices is not installed; install it from the Microsoft Store'; return }
    Invoke-CommandInDesktopPackage -PackageFamilyName $package.PackageFamilyName -AppId 'AMPDevicesAgent' `
        -Command (Join-Path $package.InstallLocation 'AppleMobileDeviceLauncher.exe') -PreventBreakaway
}

function Stop-AppleUsbService {
    Get-Process $AppleProcesses -ErrorAction SilentlyContinue | Stop-Process -Force -Confirm:$false
    Start-Sleep -Seconds 2
}

function Test-Elevated {
    ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
}

# The kernel32 calls are declared in memory with Reflection.Emit. Add-Type would
# run the C# compiler, which writes its source and DLL to %TEMP%; this script
# runs elevated and %TEMP% is a folder the user (and any program running as
# them) can write to, so a planted file there could run as administrator.
function New-UsbPortNativeType {
    $assembly = [AppDomain]::CurrentDomain.DefineDynamicAssembly(
        (New-Object Reflection.AssemblyName 'IPhoneUsbPortNative'), [Reflection.Emit.AssemblyBuilderAccess]::Run)
    $type = $assembly.DefineDynamicModule('IPhoneUsbPortNative').DefineType(
        'IPhoneUsbPortNative', [Reflection.TypeAttributes]'Public, Sealed, Abstract')
    $dllImport = [Runtime.InteropServices.DllImportAttribute]
    $fields = [Reflection.FieldInfo[]]@($dllImport.GetField('SetLastError'), $dllImport.GetField('CharSet'))
    $values = [object[]]@($true, [Runtime.InteropServices.CharSet]::Unicode)
    $methods = @(
        @('CreateFileW', [IntPtr], [Type[]]@([string], [uint32], [uint32], [IntPtr], [uint32], [uint32], [IntPtr])),
        @('DeviceIoControl', [bool], [Type[]]@([IntPtr], [uint32], [byte[]], [int], [byte[]], [int],
                                                [int].MakeByRefType(), [IntPtr])),
        @('CloseHandle', [bool], [Type[]]@([IntPtr]))
    )
    foreach ($m in $methods) {
        $method = $type.DefineMethod($m[0], [Reflection.MethodAttributes]'Public, Static, PinvokeImpl', $m[1], $m[2])
        $method.SetCustomAttribute((New-Object Reflection.Emit.CustomAttributeBuilder(
            $dllImport.GetConstructor([Type[]]@([string])), [object[]]@('kernel32.dll'), $fields, $values)))
    }
    [void]$type.CreateType()
}
New-UsbPortNativeType

# IOCTL_USB_HUB_CYCLE_PORT on the hub: the hub powers the port off and on, the
# same as unplugging and replugging the cable.
function Invoke-UsbHubCyclePort([string]$HubInterfacePath, [int]$Port) {
    $handle = [IPhoneUsbPortNative]::CreateFileW($HubInterfacePath, [uint32]0x40000000, 2, [IntPtr]::Zero, 3, 0, [IntPtr]::Zero)
    if ($handle.ToInt64() -eq -1) { return 'open hub failed: ' + [Runtime.InteropServices.Marshal]::GetLastWin32Error() }
    try {
        $buffer = New-Object byte[] 8                          # USB_CYCLE_PORT_PARAMS
        [BitConverter]::GetBytes([int]$Port).CopyTo($buffer, 0)  # ConnectionIndex
        $returned = 0
        if (-not [IPhoneUsbPortNative]::DeviceIoControl($handle, [uint32]0x220444, $buffer, 8, $buffer, 8,
                                                          [ref]$returned, [IntPtr]::Zero)) {
            return 'cycle port failed: ' + [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        }
        return 'port cycled, status ' + [BitConverter]::ToUInt32($buffer, 4)
    } finally { [void][IPhoneUsbPortNative]::CloseHandle($handle) }
}

# Software replug: power-cycle the USB port the iPhone is plugged into. Restarting
# only the data interface or the Apple service does not bring back an iPhone
# that stopped answering; this does, within about a second.
function Reset-IPhoneUsbPort($DataInterface) {
    $composite = (Get-PnpDeviceProperty -InstanceId $DataInterface.InstanceId -KeyName DEVPKEY_Device_Parent).Data
    $hub = (Get-PnpDeviceProperty -InstanceId $composite -KeyName DEVPKEY_Device_Parent).Data
    $location = (Get-PnpDeviceProperty -InstanceId $composite -KeyName DEVPKEY_Device_LocationInfo).Data
    if ($location -notmatch 'Port_#(\d+)') { return "no port number in '$location'" }
    $hubPath = '\\?\' + ($hub -replace '\\', '#') + '#{f18a0e88-c30c-11d0-8815-00a0c906bed8}'  # GUID_DEVINTERFACE_USB_HUB
    return "$location on ${hub}: " + (Invoke-UsbHubCyclePort $hubPath ([int]$Matches[1]))
}

# Repair 1 replugs the port in software. Repair 2 also restarts the Apple USB
# service first, in case the service itself is the stuck side.
function Repair-AppleUsb($DataInterface, [int]$Attempt) {
    if ($Attempt -ge 2) {
        Stop-AppleUsbService
        Start-AppleUsbService
        Start-Sleep -Seconds 3
    }
    if (Test-Elevated) {
        Write-Log ('software replug: ' + (Reset-IPhoneUsbPort $DataInterface))
    } else {
        Write-Log 'not elevated: cannot replug the iPhone port in software'
    }
}

function Show-Notification([string]$Title, [string]$Text) {
    try {
        [void][Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime]
        $xml = [Windows.UI.Notifications.ToastNotificationManager]::GetTemplateContent(
            [Windows.UI.Notifications.ToastTemplateType]::ToastText02)
        $nodes = $xml.GetElementsByTagName('text')
        [void]$nodes.Item(0).AppendChild($xml.CreateTextNode($Title))
        [void]$nodes.Item(1).AppendChild($xml.CreateTextNode($Text))
        $toast = New-Object Windows.UI.Notifications.ToastNotification $xml
        $appId = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'
        [Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($appId).Show($toast)
    } catch {
        Write-Log "notification failed: $($_.Exception.Message)"
    }
}

if ($Status) {
    $phone = Get-IPhoneDataInterface
    $service = Get-Process AppleMobileDeviceProcess -ErrorAction SilentlyContinue
    Write-Output ('service running: {0}; usbmuxd USB iPhones: {1}; iPhone USB data interface: {2}; controller: {3}; elevated: {4}' -f
        [bool]$service, (Get-UsbmuxUsbDeviceCount), $(if ($phone) { $phone.InstanceId } else { 'none' }),
        $(if ($phone) { Get-IPhoneUsbController $phone } else { 'none' }), (Test-Elevated))
    exit 0
}

$mutex = New-Object Threading.Mutex($false, 'Local\iPhoneCameraStream.AppleUsbWatchdog')
if (-not $mutex.WaitOne(0)) { exit 0 }   # already running in this session

Write-Log ("watchdog started (pid $PID, elevated: $(Test-Elevated))")
$lastStart = [datetime]::MinValue
$lostSince = $null
$repairs = 0
$lastRepair = [datetime]::MinValue
$gaveUp = $false
$wasConnected = $false
$phoneSince = $null      # when Windows last started showing the iPhone's data interface
$lastPort = $null        # USB port the iPhone was last connected on
$warnedFailedPort = $false
$drops = 0

while ($true) {
    try {
        $now = Get-Date
        $count = Get-UsbmuxUsbDeviceCount
        $service = Get-Process AppleMobileDeviceProcess -ErrorAction SilentlyContinue
        if (-not $service -or $count -lt 0) {
            # Give a freshly started service 20 s to open its port.
            if (($now - $lastStart).TotalSeconds -gt 20) {
                Write-Log 'Apple USB service not running; starting it hidden'
                Start-AppleUsbService
                $lastStart = Get-Date
            }
        } elseif ($count -gt 0) {
            # Connected: one loopback request per second, no device enumeration.
            if (-not $wasConnected) {
                $phone = Get-IPhoneDataInterface
                $where = 'unknown controller'
                if ($phone) {
                    $where = Get-IPhoneUsbController $phone
                    $lastPort = Get-UsbPortKey (Get-PnpDeviceProperty -InstanceId $phone.InstanceId -KeyName DEVPKEY_Device_Parent).Data
                }
                $warnedFailedPort = $false
                Write-Log "iPhone connected through usbmuxd ($count) on $where"
            }
            if ($repairs -gt 0 -or $gaveUp) { Write-Log "repair worked ($drops drops since the watchdog started)" }
            if (-not $phoneSince) { $phoneSince = $now }
            $wasConnected = $true; $lostSince = $null; $repairs = 0; $gaveUp = $false
        } else {
            $phone = Get-IPhoneDataInterface
            if (-not $phone) {
                # A software replug hides the phone for about a second: that is not an unplug.
                if (($now - $lastRepair).TotalSeconds -gt 5) {
                    if ($lastPort -and -not $warnedFailedPort -and (Test-FailedDeviceOnPort $lastPort)) {
                        $warnedFailedPort = $true
                        Write-Log "Windows cannot read the iPhone on $lastPort (Device Descriptor Request Failed): the port, cable or Lightning socket is failing; unplug it and use another port"
                        Show-Notification 'iPhone camera: USB link failed' `
                            'Windows cannot read the iPhone on this USB port. Unplug it, clean the Lightning socket, and use a port on a CPU USB controller.'
                    } elseif ($wasConnected) { Write-Log 'iPhone unplugged' }
                    $wasConnected = $false; $lostSince = $null; $repairs = 0; $gaveUp = $false
                }
                $phoneSince = $null
            } else {
                # Plugged in, Windows sees it, the service does not.
                if (-not $phoneSince) { $phoneSince = $now }
                if ($wasConnected) { $drops++; Write-Log "usbmuxd lost the iPhone while it is still plugged in (drop $drops)" }
                $wasConnected = $false
                if (-not $lostSince) { $lostSince = $now }
                $stuck = ($now - $lostSince).TotalSeconds -ge $LostBeforeRepairSeconds -and
                         ($now - $phoneSince).TotalSeconds -ge $PlugInGraceSeconds -and
                         ($now - $lastRepair).TotalSeconds -ge $RepairSpacingSeconds
                if ($stuck -and $gaveUp -and ($now - $lastRepair).TotalSeconds -ge 60) {
                    # Keep trying once a minute: unlocking the phone is often all it was waiting for.
                    Write-Log 'retry: usbmuxd still lists no iPhone'
                    Repair-AppleUsb $phone 1
                    $lastRepair = Get-Date; $lostSince = $lastRepair
                } elseif ($stuck -and -not $gaveUp) {
                    if ($repairs -lt 2) {
                        $repairs++
                        Write-Log "repair $repairs of 2: usbmuxd lists no iPhone"
                        Repair-AppleUsb $phone $repairs
                        $lastRepair = Get-Date; $lastStart = $lastRepair; $lostSince = $lastRepair
                    } else {
                        $gaveUp = $true
                        Write-Log 'phone is not answering on USB: unlock the iPhone, or unplug and replug the cable'
                        Show-Notification 'iPhone camera: unlock or replug the iPhone' `
                            'The PC sees the cable but the iPhone refuses USB data. Unlock it; if that is not enough, unplug and replug.'
                    }
                }
            }
        }
    } catch {
        Write-Log "error: $($_.Exception.Message)"
    }
    $active = $wasConnected -or $lostSince -or ((Get-Date) - $lastRepair).TotalSeconds -lt 30
    Start-Sleep -Seconds $(if ($active) { $PollConnectedSeconds } else { $PollIdleSeconds })
}
