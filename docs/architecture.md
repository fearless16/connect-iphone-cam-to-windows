# iPhone Camera Stream → Windows OBS relay

Stream the iPhone rear camera at **4K60** over USB to `receiver.exe`, which relays
the HEVC bitstream to OBS over local UDP. In OBS, use a Media Source at
`udp://127.0.0.1:12346` with input format `mpegts`.

## Build order (do NOT skip ahead)
1. iOS: 4K60 capture + VideoToolbox HEVC encode → file  ✅ steps 1-4
2. iOS: TCP send over usbmuxd                         ✅ step 5
3. Windows: USB-network receive + UDP/MPEG-TS relay   ✅
4. OBS: Media Source with hardware HEVC decode         ✅
5. Stability test: 30+ min continuous stream
6. Vision person segmentation (future)
7. Metal background blur / replace (future)

Background blur is intentionally **deferred** until the transport is stable.

## Current 4K60 status

The iOS sender is configured for native 8-bit 420v capture when available and
hardware HEVC at 3840x2160/60. The receiver rejects corrupt or oversized
packets and emits MPEG-TS over loopback UDP. End-to-end 4K60 still requires a
30-minute phone/OBS soak test before it can be called reliable.

**Receiver CLI:** `receiver.exe [--obs-udp|--obs-tcp|--gpu-ring] [--wifi | --host <iPhone address>] [iPhone USB host]`. `--wifi` finds the phone through Bonjour (`_ipcamstream._tcp`; Wi-Fi mode must be on in the app). `--host` connects straight to `<address>:12345` and skips usbmux and the Apple-adapter bind; it wins over `--wifi`. `IPHONE_CAMERA_UDID` picks one phone when several are on USB.

**Ports:** TCP 12345 is the video stream (phone listens). TCP 12347 is the crash-report side channel (T6.1): the phone listens on it only while it holds an undelivered report, under the same USB-only / Wi-Fi opt-in rule as the stream. UDP 12346 on 127.0.0.1 is the OBS relay output (loopback only). With `--obs-tcp` (T2.6), the receiver instead listens on TCP 12346 on 127.0.0.1 for one OBS client. When OBS stops reading, it drops frames instead of queueing them (`windows/obs_tcp_flow.h`).

## Removed virtual camera

An early DirectShow / Media Foundation virtual-camera prototype was removed on
2026-12-06. OBS reads the stream through `receiver.exe` (Media Source) or the
optional OBS GPU source.

## Protocol (see protocol/stream_protocol.h)
21-byte little-endian header, then one Annex-B encoded frame:

| field         | type     | size |
|---------------|----------|------|
| magic "IPCM"  | uint32   | 4    |
| frame_number  | uint32   | 4    |
| timestamp_us  | uint64   | 8    |
| codec         | uint8    | 1    |
| frame_size    | uint32   | 4    |

Codecs: `0` HEVC (the only one the receiver relays), `1` H.264, and `0x7F`
keepalive.

A keepalive (codec `0x7F`, `frame_size` exactly 1) has a one-byte body, the
reason: `0` idle, `1` reconfiguring (waiting for the next key frame). The phone
sends one after 250 ms with nothing sent on a ready connection, such as during
a preset or orientation switch or camera recovery, so the PC can tell a media
gap from a dead link. It is not a frame: it never enters the phone's send
queue or opens its key-frame gate, and the receiver reads it into one stack
byte before any packet is allocated, counts it (`STAT ... keepalive=`), and
never relays, decodes, times or offers it to the join gate. A keepalive with
any other `frame_size` is an invalid header.

No JSON, no protobuf.

## Requirements
- iOS 17+, Developer Mode on, physical device (no simulator camera).
- Windows: Apple Devices, FFmpeg dev libs, libusbmuxd, and OBS.
