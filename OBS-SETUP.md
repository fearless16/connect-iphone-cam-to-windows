# OBS 4K60 USB setup

Use the receiver's supported HEVC relay mode. It keeps the iPhone's HEVC
bitstream compressed through the USB receiver and lets OBS perform hardware
decode on the selected GPU. It does not use the Windows Camera Frame Server or
`regsvr32`.

1. Start the iPhone app and leave it open in the foreground.
2. Double-click `receiver.exe` (OBS relay is the default). For the lowest
   delay, use the optional **iPhone 4K60 (GPU)** source instead (see the end
   of this page); it needs `receiver.exe --gpu-ring`.
3. In OBS, add a **Media Source** with these settings:

   | Setting | Value |
   |---|---|
   | Local File | off |
   | Input | `udp://127.0.0.1:12346` |
   | Input Format | `mpegts` |
   | Use hardware decoding when available | on |
   | Restart playback when source becomes active | **off** (OBS defaults to on) |
   | Close file when inactive | **off** |
   | Network Buffering | **0 MB** |
   | FFmpeg Options | leave empty |

   **Why these values matter.** OBS plays a Media Source by its timestamps,
   starting from the first frame it decodes. Any backlog it holds at that
   moment stays for the rest of the session.

   - **Restart playback when source becomes active = off.** With it on, hiding
     the source or switching scenes stops OBS from reading while the UDP socket
     stays open. On Windows, FFmpeg's receive thread keeps queueing the live
     stream into a 5.4 MB buffer. When the source becomes active again, OBS
     plays that buffer from its oldest frame, and the delay stays. The delay
     equals the time the source was hidden, up to about 5.4 MB ÷ bit rate:
     about 1 s at 4K (40 Mbps), 2–3 s at 1080p, and 4 s or more at 720p. Hidden
     any longer, the buffer overruns, and OBS logs `Circular buffer overrun`,
     then `I/O error`, and reconnects (about 2–3 s of frozen video). With it
     off, OBS keeps reading while the source is hidden, so the source always
     comes back live.
   - **Network Buffering = 0.** Any value above 0 turns off FFmpeg's
     `nobuffer` flag. OBS then plays the packets it read while probing the
     stream, so that probe time becomes permanent delay. On Windows, FFmpeg's
     receive thread already empties the socket, so a larger buffer does not
     prevent keyframe loss.
4. Set the OBS canvas/output to 3840x2160 at 60 FPS when the final stream or
   recording is intended to remain 4K60.
5. Make the source fill the canvas at every quality preset. The source size
   follows the phone's preset (4K, 1080p, 720p). An OBS scene item keeps its
   scale when its source changes size, so without a bounding box a switch from
   4K to 1080p leaves a quarter-size picture in the top-left corner. Right-click
   the source → **Transform** → **Edit Transform**, then set **Bounding Box
   Type** to **Scale to inner bounds**, **Bounding Box Size** to the canvas size
   (for example 3840 x 2160), and **Alignment in Bounding Box** to **Center**.
   (Device check pending: [LINK_STABILITY_PLAN](docs/plan/LINK_STABILITY_PLAN.md) DC-L item 3.)

The receiver reports `mode=OBS_UDP_HEVC`; OBS must show the Media Source as
active. If the iPhone stream disconnects, the receiver reconnects and starts a
new MPEG-TS program with a fresh HEVC IDR. OBS then continues from the next
random-access frame.

If the delay has grown on UDP, don't use right-click → **Restart**. It keeps the
same socket and plays the queued backlog. Restarting `receiver.exe` doesn't
help either, because OBS keeps its UDP socket open. Instead, open the source's
**Properties** and click **OK**. For a network input, OBS then closes and
reopens it with an empty buffer. Latency
measurement, microphone sync, and how to read the on-screen and console
numbers are in [docs/LATENCY.md](docs/LATENCY.md).

## TCP relay (`--obs-tcp`, in testing)

Over UDP the receiver can't see what OBS has queued. Over TCP it can. When
OBS stops reading (a hidden source, a scene switch, a busy PC), the receiver
drops frames instead of queueing them. When OBS reads again, the receiver
resumes at the next keyframe, with timestamps that carry no gap. A backlog
therefore can't build up, whatever the OBS settings are. Over UDP the delay
equals however long OBS stopped reading. Over TCP it stays at about 50–80 ms
of frames that are already in the socket buffers. TCP also never loses a
packet of a keyframe on loopback.

1. Start `receiver.exe --obs-tcp`. It logs
   `OBS relay listening; Media Source input=tcp://127.0.0.1:12346`. It
   listens on 127.0.0.1 only.
2. In the Media Source, set **Input** to `tcp://127.0.0.1:12346`. Keep the
   other settings from the table above, including **Input Format** `mpegts`.
3. The receiver logs `OBS connected to tcp://127.0.0.1:12346`, and video
   starts at the next keyframe (within about 1 s). The receiver reports
   `mode=OBS_TCP_HEVC`.

Start the receiver before OBS, or open the source's **Properties** and click
**OK** after starting it: OBS connects when it opens the input. If OBS
reconnects, the receiver replaces the old connection and starts a fresh
MPEG-TS program at the next keyframe. The log line `OBS stopped reading`
means OBS paused reading and frames are being dropped. That's expected while
a source is hidden. UDP stays the default until TCP has been checked on the
phone. Go back to it with plain `receiver.exe` and the `udp://` input.

### Decoder thread cap (TCP only)

OBS opens the Media Source decoder with one frame thread per CPU plus one, at
most 16. Each thread holds a frame, so on a 16-thread PC the decoder holds 15
frames: 250 ms at 60 fps. OBS has no setting for this. FFmpeg counts the CPUs
OBS may use at the moment the decoder opens. So when OBS (`obs64.exe`)
connects, the receiver limits OBS to 2 CPUs from the first frame it sends.
That gives 3 decoder threads, which hold 2 frames (33 ms). After 3 s it gives
OBS all of its CPUs back, which is long after OBS opened its decoder (about
0.4 s). The decoder keeps its 3 threads, and they can then run on any CPU.

The receiver logs `OBS decoder thread cap: OBS (pid …) on 2 CPUs` and then
`OBS decoder thread cap released`. If the CPU affinity changed in the
meantime, for example in Task Manager, the receiver leaves it as it is. It
also restores OBS right away when OBS disconnects, when the phone session
ends, or when the receiver closes. If the receiver is killed in Task Manager
during those 3 s, OBS stays on 2 CPUs until OBS restarts.

Measured glass to glass in OBS with software decoding, the delay was 0.41 s
with 16 decoder threads and 0.24 s with 1. Other clients, such as ffplay or
VLC, are never touched. To turn the cap off, run
`receiver.exe --obs-tcp --no-obs-thread-cap`.

The cap applies again every time the Media Source reconnects, including while
you are live or recording. For those 3 s OBS has only 2 CPUs, so if OBS
encodes on the CPU (x264), the stream or recording can drop frames then. With
a GPU encoder (NVENC, AMF, QuickSync) this rarely matters. If it does, use
`--no-obs-thread-cap`, or avoid reopening the source while live.

## Lowest latency: the iPhone 4K60 (GPU) source (optional)

The Media Source buffers on purpose: it paces frames by their timestamps and
decodes with several FFmpeg threads. The **iPhone 4K60 (GPU)** source skips
all of that. `receiver.exe --gpu-ring` decodes the HEVC stream on the GPU into
four shared textures, and the source shows whichever frame is newest each time
OBS renders. There is no queue, no MPEG-TS, and no copy of the picture through
the CPU. Measured glass to glass on one PC (4K60, OBS preview): about 115 ms
with this source, against about 200 ms with the UDP Media Source.

1. Get the plugin: download the `obs-gpu-source` artifact from the CI run, or
   build it from the MSYS2 UCRT64 or MINGW64 shell with
   `sh scripts/build_obs_gpu_source_msys2.sh`. Copy the `iphone-gpu-source`
   folder into `C:\ProgramData\obs-studio\plugins\` and restart OBS.
2. In OBS, add **Sources → + → iPhone 4K60 (GPU)**. It has no settings.
3. Start `receiver.exe --gpu-ring` instead of plain `receiver.exe`. In this
   mode the receiver feeds only this source, so a Media Source stays black.
   Start OBS and the receiver in either order. The source shows nothing until
   the receiver runs, and attaches again by itself when the receiver restarts.

Requirements:

- The phone may send any preset (720p, 1080p or 4K) in either orientation.
  When it switches, the receiver sets the ring up again at the new size and
  the source follows it after a short blank (the log says `GPU ring follows
  the stream to ...`). The source keeps the name "iPhone 4K60 (GPU)".
- An OBS plugin from before this change does not see a new receiver's ring
  (the ring layout is now v2): update the plugin and the receiver together.
- OBS must render with **Direct3D 11** (the Windows default) on the **same
  GPU** the receiver decodes on.
- Run OBS and `receiver.exe` the same way: both normally, or both as
  administrator. If only the receiver runs as administrator, OBS cannot open
  it and the source stays black; the OBS log then says `OpenProcess denied`.

The OBS log (Help → Log Files) shows `[iphone-gpu-source] attached to
receiver ring` when it works, and `receiver session ended` with the number of
frames shown when the receiver stops. When the source cannot use the ring, the
log says why once, for example `OBS renders on a different GPU than the
receiver decodes on` or `ring texture is not 3840x2160 NV12`. A failure that
can pass, such as the receiver rebuilding its ring, ends with `; retrying`,
and the source tries again about twice a second. On the receiver
side, the console reports `mode=GPU_RING`, and `ringDrop` counts the frames it
had to skip because OBS still held every slot.
