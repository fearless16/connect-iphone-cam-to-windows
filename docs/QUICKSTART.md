# Quickstart (do exactly this, in order)

You need **two machines**: a Mac (to build the iPhone app) and a Windows PC (to receive + OBS).
The iPhone plugs into the **Windows PC** with a USB cable.

---

## PART A — Mac: build & install the iPhone app

1. Install **Xcode** from the Mac App Store. Open it once; let it install components.
2. Get a **free** Apple ID if you don't have one (Settings > Apple ID, or appleid.apple.com).
3. Open `ios/iPhoneCameraStream.xcodeproj` in Xcode.
4. Click the blue project (top-left) → **Signing & Capabilities**:
   - Team → "Add an Account…" → sign in with your Apple ID (free).
   - It auto-fills a "Personal Team". If `DEVELOPMENT_TEAM` is empty, Xcode fills it here.
5. Plug your iPhone into the Mac with a cable.
6. At top, pick your **iPhone** as the run target (not a simulator).
7. **Enable Developer Mode on the phone**: iPhone → Settings → Privacy & Security → Developer Mode → On. Reboot when prompted.
8. Press **Run (▶)**. Xcode installs & launches the app.
   - First launch: iPhone shows a "Trust this Developer?" prompt → Settings → General → VPN & Device Management → trust your Apple ID. Run again.
   - The app shows a camera preview, status and diagnostics lines, and a Landscape/Portrait switch. Xcode's console prints `STATUS: Camera Active`.
9. Unplug from Mac, plug the **same iPhone into the Windows PC** now.

> The free account re-signs every 7 days; just re-Run from the Mac when it expires.

---

## PART B — Windows: build and run the OBS relay

`receiver.exe` is the supported single-PC path. It relays the iPhone's HEVC feed
over local UDP to an OBS Media Source.

**USB path:** the receiver first tries **Apple Devices** (usbmux) over the USB cable.
Only if that fails does it fall back to the iPhone **Personal Hotspot** USB network.
So install Apple Devices and keep Personal Hotspot as a backup, not the first choice.

**Keep Apple's USB service healthy (once per PC).** Apple starts its USB service
only at logon or when the Apple Devices window opens, and the service can lose
a plugged-in iPhone. Run once from an elevated PowerShell:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\windows\install_apple_usb_watchdog.ps1
```

The hidden logon task restarts the service when it is missing. When the
service loses a still-plugged-in iPhone for 3 seconds, it replugs the phone in
software by power-cycling its USB port, so the stream is back in about 5
seconds. It shows a notification when only unlocking or replugging the phone
can help. The installer copies the watchdog to
`C:\Program Files\iPhoneCameraStream`, where only administrators can change it,
because the task runs elevated. Rerun the installer after you update the repo.
Check it with `apple_usb_watchdog.ps1 -Status`; the log is
`%LOCALAPPDATA%\iPhoneCameraStream\apple-usb-watchdog.log`.

**If the log shows repeated drops, change the port before the cable.** Both
`-Status` and every connect line in the log name the USB controller the iPhone
is on. On AMD boards (B650, X670 and similar), the chipset controller (PCI
`1022:43xx`) is known for USB dropouts. Plug the phone into a port on a CPU
controller instead: try the port your keyboard or webcam uses, and check that
the log line says `AMD CPU`. If the log says Windows cannot read the iPhone
(Device Descriptor Request Failed), no software step helps. Unplug the phone,
clean its Lightning socket, and use another port.

### Option 1 (recommended): build exactly like CI with MSYS2

1. Install MSYS2 from msys2.org and open the **MSYS2 UCRT64** shell.
2. Install the toolchain and libraries:
   ```
   pacman -S --needed mingw-w64-ucrt-x86_64-toolchain mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-libusbmuxd mingw-w64-ucrt-x86_64-python mingw-w64-ucrt-x86_64-pkgconf git
   ```
3. From the repo root run `sh scripts/build_receiver_msys2.sh`. It runs the C++
   tests and writes `build/windows-binaries/receiver.exe` plus its DLLs, so the
   folder also runs outside the MSYS2 shell. The **MINGW64** shell works too if
   you installed the `mingw-w64-x86_64-*` packages instead.

### Option 2: Visual Studio and vcpkg

1. Install **Visual Studio 2022** (Community is free) with the **"Desktop development with C++"** workload.
2. Install **vcpkg** (one-time):
   ```
   git clone https://github.com/microsoft/vcpkg.git C:\vcpkg
   C:\vcpkg\bootstrap-vcpkg.bat
   ```
3. Install FFmpeg via vcpkg (takes a while):
   ```
   C:\vcpkg\vcpkg install ffmpeg --triplet x64-windows
   ```
4. Build **libusbmuxd** (`usbmuxd.lib`):
   - From https://github.com/libimobiledevice/libusbmuxd (cmake, x64-windows). Note its `include/` and `usbmuxd.lib`.
5. Install **Apple Devices** from Microsoft Store (already installed on this PC).
6. Configure & build this project:
   ```
   cd windows
   cmake -B build -S . ^
     -DCMAKE_TOOLCHAIN_FILE=C:\vcpkg\scripts\buildsystems\vcpkg.cmake ^
     -DUSBMUXD_INCLUDE_DIR=C:\path\to\libusbmuxd\include ^
     -DUSBMUXD_LIBRARY=C:\path\to\libusbmuxd\lib\usbmuxd.lib
   cmake --build build --config Release
   ```
7. Keep the iPhone USB cable connected and tap **Trust** if requested. If the
   receiver cannot reach the phone through Apple Devices, turn on **Settings →
   Personal Hotspot → Allow Others to Join** as the fallback. Apple Devices
   provides the Windows USB-network driver for it. This is still USB (not Wi-Fi).
8. In OBS, follow [OBS-SETUP.md](../OBS-SETUP.md) to add the Media Source.
   For the lowest delay (about 115 ms instead of about 200 ms at 4K60), use the
   optional **iPhone 4K60 (GPU)** source with `receiver.exe --gpu-ring`
   instead; the last section of OBS-SETUP.md has the steps.
9. Start the receiver:
   ```
   cd windows\build\Release
   receiver.exe
   ```
   Confirm `mode=OBS_UDP_HEVC` and a stable receive rate while the iPhone app is
   running. Perform the planned 30-minute soak test before treating 4K60 as
   reliable.

---

## PART C — Run

- Phone must be plugged into the Windows PC via USB, with the app open in the foreground (the screen stays awake by design).
- The phone encodes video only while `receiver.exe` is connected. Until then the
  preview stays live, the status shows `HEVC paused` and the HEVC rate is 0, which
  keeps the phone cooler. Video starts on a keyframe within about a second of the
  receiver connecting.
- Start the OBS Media Source before `receiver.exe`; relay-write errors are
  counted as `relayDrop` and do not end the iPhone connection.

---

## Background (optional)

The **BG Off / Blur / Remove** control on the phone changes only what is behind
the person, using Apple's own person segmentation. It works with every quality
preset and never changes the preset, frame rate, or bit rate. The phone preview
stays the plain camera; look at OBS to see the result.

- **Blur**: the background is blurred.
- **Remove**: the background is solid green. In OBS, right-click the camera
  source → **Filters → Effect Filters → + → Chroma Key** (Key Color Type: Green).
  Put any image or scene below the camera source.

Whenever the person cannot be detected for half a second, the whole picture is
blurred (or green): the room is never shown by accident. When the PC connects, the
video waits up to half a second for the first detection instead. If the effect
itself keeps failing for about a second, the picture goes black, the phone says so,
and the background comes back when it works again; turn it off to show the room.
`DROPS background` counts frames left out because their background was not ready.
It costs phone GPU time and heat, so watch `THERMAL` on a long 4K60 stream. A hot
phone detects the person less often (edges follow fast moves a little later); the
camera quality is never lowered for it.

If the phone gets too hot, iOS itself pauses the camera: the phone shows
`CAMERA paused by iOS • phone too hot`. Only cooling helps; the video comes back by
itself. A camera that runs but delivers no frames is restarted by the app after
about 4 s.

---

## Wi-Fi mode (optional)

USB is the default and the best path. Wi-Fi is an opt-in alternative for when a
cable is not practical.

1. Put the phone and the PC on the same network.
2. On the phone, turn on the **Wi-Fi** switch (top right). It is off by default
   and remembers its setting. The status panel then shows
   `WI-FI <ip>:12345 • visible to this network`.
3. On the PC run `receiver.exe` as usual. With no flags it tries USB first on
   every attempt and switches to Wi-Fi by itself when no USB iPhone answers. It
   finds the phone through Bonjour (`_ipcamstream._tcp`). While USB streams it
   keeps the phone's Wi-Fi address ready and prints `Wi-Fi standby ready at <ip>`:
   **check for that line before you go live.** `Wi-Fi standby: no iPhone on Wi-Fi`
   means a USB failure would stop the video. A USB link that goes silent,
   carries no video, or is lost twice within a minute is rested for a minute:
   while the Wi-Fi standby is ready, Wi-Fi is tried first. If Wi-Fi then goes
   silent or carries no video, USB is tried again at once.
   A running Wi-Fi session is not moved back to USB; the next reconnect after
   that minute tries USB first again.
   `receiver.exe --wifi` uses Wi-Fi only, and `receiver.exe --usb-only` never
   tries Wi-Fi. If discovery finds nothing (some routers block multicast), run
   `receiver.exe --host <ip>` with the address from step 2.

Flipping the switch does not interrupt a USB stream that is already running;
turning it off ends only a Wi-Fi connection.

Expect more latency and jitter than USB. While the switch is on, the stream is
unauthenticated and visible to every device on that network. Turn the switch off
when you finish: the phone then refuses Wi-Fi and cellular connections again and
only the USB path works.

---

## Crash reports (automatic)

If the app crashes, iOS (MetricKit) hands the app a crash report the next time it
launches. The app keeps only that newest report (at most 256 KB, one small file)
and offers it to the PC once, over USB or Wi-Fi, on a separate port (12347) that
is open only while a report is waiting. When `receiver.exe` connects, it saves
the report to a `crash-reports` folder next to `receiver.exe` and prints
`iPhone crash report saved to ...`. Only then does the phone delete its copy.
Send that file when asking for help debugging a crash. With Wi-Fi mode off, the
report can only travel over USB. iOS can take a while to deliver a report, and
may not deliver one at all if analytics sharing is off in iPhone Settings.

## Troubleshooting (first things to check)

| Symptom | Fix |
|---|---|
| Xcode: "Failed to code sign" | Set a Team in Signing & Capabilities (Part A step 4). |
| App won't launch on phone | Trust developer: Settings → General → VPN & Device Management. |
| Receiver keeps retrying | Keep USB connected, leave the camera app open in the foreground, and answer any "Trust This Computer" prompt. If Apple Devices cannot connect, turn on Personal Hotspot as the fallback. |
| Stream stalls or drops at random | Windows: Control Panel → Power Options → Change plan settings → Change advanced power settings → USB settings → USB selective suspend setting → **Disabled**. |
| Connection is unreliable | Use a USB port directly on the motherboard (no hub) and a data-capable cable, not a charge-only one. |
| Phone asks "Trust This Computer?" | Tap Trust and enter the passcode once. Without it the PC cannot reach the app. |
| iOS asks "Allow accessory to connect?" | Allow it. |
| Find the phone on Wi-Fi without typing its address | Plain `receiver.exe` falls back to Wi-Fi when no USB iPhone answers; `receiver.exe --wifi` uses Wi-Fi only. Wi-Fi mode must be on in the app. `--host` wins if both are given. |
| Never try Wi-Fi | Run `receiver.exe --usb-only`. |
| Changing the quality preset (for example 4K → 1080p) freezes OBS for about 3 s, or moves the stream to Wi-Fi | Known issue LS-1 (being fixed, [LINK_STABILITY_PLAN](plan/LINK_STABILITY_PLAN.md)). Plain `receiver.exe` ends a connection after 2 s without data, and the phone sends nothing while it switches the camera; USB is then rested for a minute. Until the fix: run `receiver.exe --usb-only` (waits 15 s, so a switch keeps the connection, but there is no Wi-Fi failover), or pick the preset before you go live. |
| After a quality change the picture is small, in the top-left corner | Give the OBS source a bounding box: [OBS-SETUP.md](../OBS-SETUP.md) step 5. |
| Receiver says `another receiver.exe is already running; close it first` | Only one receiver runs per PC; two would keep taking the phone and the OBS port from each other. Close the other receiver window (or end `receiver.exe` in Task Manager), then start it again. |
| iPhone 4K60 (GPU) source stays black | Run `receiver.exe --gpu-ring` (not plain `receiver.exe`). Every preset and orientation works; after a switch the source is blank until the new size's first frame. Use a plugin and a receiver from the same build: the ring layout is v2, and an older plugin never attaches. The OBS log line starting `[iphone-gpu-source]` says why it cannot attach. |
| Stop the receiver from limiting OBS's CPUs while OBS opens its decoder (TCP only, see OBS-SETUP.md) | Run `receiver.exe --obs-tcp --no-obs-thread-cap`. |
| Connect to a specific phone address (Wi-Fi or tests) | Run `receiver.exe --host <ip>`. It connects straight to `<ip>:12345` and skips usbmux. |
| Receiver needs a different iPhone USB address | Run `receiver.exe <iPhone-USB-gateway>` or set `IPHONE_CAMERA_HOST`; normally it auto-detects it. |
| Several iPhones/iPads plugged in, receiver picks the wrong one | The receiver lists every USB device's `udid` once. Set `IPHONE_CAMERA_UDID=<udid>` before starting it. |
| `avformat-*.dll was not found` when starting receiver.exe | Keep every DLL from the `windows-binaries` folder next to `receiver.exe`. CI builds before this fix shipped the exe alone; download a newer artifact. |
| OBS Media Source shows no video | Confirm its input is `udp://127.0.0.1:12346` (or `tcp://127.0.0.1:12346` with `receiver.exe --obs-tcp`), then check the receiver console and phone stream. |
| Video froze after clicking the receiver window | Fixed in this receiver build (QuickEdit is disabled). On old builds, press Esc in the console. |
| Black frame in OBS | Transport not yet flowing; check the receiver console / phone is streaming. |

---

## What is deliberately NOT built yet (per plan)

Audio, settings, and installer. We stabilize **4K60 over USB with `receiver.exe`
and OBS** first.
