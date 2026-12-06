# Link Stability Plan: quality switches keep the link, smooth USB ⇄ Wi-Fi failover and fail-back

| | |
|---|---|
| Status | ACTIVE (gates G16–G18 approved 2026-12-06; L0.x, L1.1, L1.3, L1.4, L2.2, L2.5 on main) |
| Created | 2026-12-06 |
| Baseline | `main` at `95ba117` (refactor plan done) |
| Owner | repo owner (human). Approves gates, merges branches, runs device checks |
| Executors | AI agents. One sub-task branch per session (section 0) |

This plan answers three owner questions:

1. Why does switching to a lower quality such as 1080p lose the connection?
2. Which bugs cost us the most?
3. How do USB and Wi-Fi fail over (and back) smoothly?

Section 1 holds the answers with code evidence. Sections 4–6 hold the work, split
into sub-tasks small enough that each one changes one thing and proves it.

---

## 0. Rules for the executing agent (read first, every time)

The rules of [`EXECUTION_PLAN.md`](EXECUTION_PLAN.md) section 0 apply unchanged
(one task per session, branch from `main`, the CLAUDE.md **Mandatory workflow**,
`sh scripts/check.sh` at 0 FAIL, CI green on the branch before merge, never push or
merge unless the owner says so). In addition:

1. **One sub-task per commit.** A task (`L1.2`) is one branch. Each sub-task
   (`L1.2.c`) is one commit on that branch, with the message
   `L1.2.c: <summary>`. Its **Done when** must hold at that commit.
2. **Order inside a task is fixed.** Do sub-tasks top to bottom. The first sub-task
   of every code task is the failing test (or the contract assertion) that pins the
   new behavior. Do not write product code before it exists and fails for the
   right reason. If it cannot be made to fail, stop and report.
3. **Gates first.** A task with a **Gate** waits for that gate to be `APPROVED` in
   section 3. A task with **Alt** runs only when that gate is `REJECTED`.
4. **No wire change without G16.** `protocol/stream_protocol.h`,
   `shared/StreamHeader.swift`, the golden vectors and the parity contract change only
   in L1.1, and all together (R-ARCH-2).
5. **Pins that may change** are listed per task under **Contract changes**, each
   with its reason. Any other failing contract means the code is wrong (R-ENG-TEST).
6. Line numbers drift. `grep` for the quoted code.
7. Update this plan's section 8 (status) as the last commit of the branch.

---

## 1. Findings

### 1.1 Why a switch to 1080p loses the connection

There are **two independent causes**. Which one the owner sees depends on the OBS
source in use.

**Cause A: the receiver mistakes a quiet phone for a dead link (all OBS sources).**

1. In its default mode (no `--usb-only`, `--wifi` or `--host`) `receiver.exe`
   treats the link as dead after **2 s without a packet**:
   `kFailoverStallTimeoutMs = 2'000` in `windows/receiver.cpp`, selected because
   `run_receiver` calls `receive_session(fd, …, autoWifiFallback)`.
2. A preset change on the phone (`CameraStreamer.setPreset`) changes the capture
   format inside `beginConfiguration`/`commitConfiguration`, invalidates the
   encoder and resets the sender to wait for a new IDR. Until the first 1080p IDR is
   encoded **nothing is sent**: the wire format has no keepalive
   (`stream_header_is_valid` requires `frame_size > 0` and codec HEVC/H.264).
   A Cinematic switch also swaps the camera, and a camera recovery or thermal
   interruption is silent in the same way.
3. If that silence passes 2 s, the receiver logs `timed out waiting for stream
   header`, ends the session with `stalled = true`, and
   `transport_failover::Policy::OnSessionEnded` **rests USB for 60 s**
   (`if (stalled || frames == 0 || flapping) usb_rested_until_ms_ = …`).
4. Then:
   - Wi-Fi standby ready → the stream moves to Wi-Fi (lower bit rate, more
     latency) and, because a Wi-Fi session is **never moved back to USB**, it can
     stay there for the rest of the show.
   - No Wi-Fi standby → a full reconnect over USB: 2 s detection + 250 ms pause +
     connect + IDR. OBS freezes for about 3 s.

How long the phone is really silent during a switch has never been measured
(L0.1 measures it). The code path is confirmed; the gap length is the only
unknown. `receiver.exe --usb-only` uses the 15 s idle timeout instead and does not
show cause A, which is the workaround until L1 lands.

**Cause B: the OBS GPU source only accepts 3840x2160 at 60 fps.**
`gpu_frame_transport.h` `valid()` requires `width == 3840 && height == 2160 &&
frame_rate_numerator == 60`, and `gpu_ring_publish_gate.h` tears the ring down
for any other size. With `--gpu-ring` and the **iPhone 4K60 (GPU)** source,
1080p, 720p, Portrait and Cinematic all show a black source. This is documented
as a limitation in QUICKSTART, not a crash, but to the owner it looks like a lost
connection.

**Side effect (Media Source): the picture can shrink to a corner.** An OBS scene
item keeps its scale when its source changes size, so a 3840x2160 item that turns
into 1920x1080 fills only the top-left quarter of the canvas unless the item uses
a bounding box. Device check DC-L item 3 confirms it; L0.4 documents the fix.

### 1.2 Bugs ranked by cost

Severity: **H** = drops or blanks live video; **M** = real defect that costs
seconds or causes loops; **L** = minor.

| ID | Sev | Finding | Evidence (at `95ba117`) | Fixed by |
|---|---|---|---|---|
| LS-1 | H | A media gap on the phone (preset, orientation, Cinematic, camera recovery, heat) looks like a dead link: 2 s of silence ends the session in default mode, and the protocol has no keepalive | `receiver.cpp` `kFailoverStallTimeoutMs`, `receive_session(fd, …, autoWifiFallback)`; `CameraStreamer.swift` `setPreset`, `recoverSession`; `stream_protocol.h` `stream_header_is_valid` | L1.1, L1.2 (Alt: L1.A) |
| LS-2 | H | One stall rests USB for 60 s, so a preset switch can push the stream onto Wi-Fi | `transport_failover.h` `OnSessionEnded` | L1.2, L2.4 |
| LS-3 | H | No fail-back: a Wi-Fi session is never moved back to USB, even when the cable is fine again | `run_receiver` loop; QUICKSTART "A running Wi-Fi session is not moved back to USB" | L2.3, L2.4 |
| LS-4 | H | The GPU ring and the OBS GPU source accept only 3840x2160@60: every other preset and Portrait is black | `gpu_frame_transport.h` `valid()`; `gpu_ring_publish_gate.h` `OnFrame`; `obs_gpu_source/iphone_gpu_source.cpp` `kWidth`/`kHeight` | L1.4 (G17) |
| LS-5 | M | The payload deadline is total, not inactivity: in default mode a whole frame must arrive within 2 s. A 1–2 MB 4K IDR over weak Wi-Fi is cut off while bytes still flow, which can loop (Wi-Fi → USB gone → Wi-Fi) | `read_exact` computes `deadline` once before the loop; `payloadTimeoutMs = failover ? kFailoverStallTimeoutMs : …` | L0.3 |
| LS-6 | M | No single-instance guard: two `receiver.exe` processes take the phone from each other in turn (the phone keeps only the newest connection), so both reconnect forever | no mutex in `receiver.cpp`; `StreamSender` `newConnectionHandler` "replaced by new PC connection" | L0.2 |
| LS-7 | M | USB discovery runs on the video loop. `usbmuxd_get_device_list` can block for seconds when Apple's USB service accepts the probe connect but hangs; no transport is tried meanwhile (plausible; the code comments describe a ~10 s hang) | `connect_to_device`, `usbmuxd_answers`; header comment of `transport_failover.h` | L2.1 |
| LS-8 | M | The phone never reads from the PC socket, so a PC close is noticed only at the next send: the disconnect reason says `send error`, and the encoder runs until then | `StreamSender.swift` has no `conn.receive` | L2.2 |
| LS-9 | L | Every session end sleeps 250 ms, also for a deliberate transport switch | `kReconnectDelayMs` in `run_receiver` | L2.3 |
| LS-10 | L | `setPreset` commits the new format before it invalidates the encoder, so the first new-size frame can build an encoder that is thrown away at once (an extra IDR and a few ms) | `CameraStreamer.setPreset` order: `commitConfiguration` → `invalidateEncoder` → `resetForDiscontinuity` | L1.3 |
| LS-11 | L | The Wi-Fi standby refreshes the phone's address every 30 s; a phone with a new DHCP address costs one failed 2 s connect at failover | `WifiStandby::kRefreshMs` | L2.5 |
| LS-12 | L | The MPEG-TS stream always declares 60 fps, also for Cinematic 30 fps | `obs_output.h` `avg_frame_rate = AVRational{60, 1}` | not planned (note) |
| LS-13 | L | Nothing on the phone says that USB has no Wi-Fi standby (Wi-Fi switch off), so a cable fault stops the show without warning | `CameraViewController` status; receiver warns only in its console | L2.6 (optional) |

---

## 2. Target behavior ("smooth", measurable)

Each line is checked in DC-L (section 7) and, where it can be, by a test.

| # | Situation | Target |
|---|---|---|
| S1 | Preset, orientation or Cinematic switch, any transport | Same TCP connection, same transport. No `stream ended` line. OBS freeze ≤ phone switch time + 100 ms |
| S2 | USB cable pulled, Wi-Fi standby ready | Video on Wi-Fi within 1.5 s (USB close is seen at once by usbmux) |
| S3 | USB goes silent without closing, Wi-Fi standby ready | Video on Wi-Fi within 3 s |
| S4 | Cable plugged back while on Wi-Fi | Back on USB within 5 s of the phone showing up on USB; OBS freeze ≤ 300 ms; no session-end line |
| S5 | Wi-Fi drops while streaming over USB | No effect on the USB stream |
| S6 | Weak Wi-Fi that still moves data | No session end while bytes keep arriving |
| S7 | Second `receiver.exe` started | It refuses to start and says why; the first one keeps streaming |
| S8 | 30-min soak with a switch every 2 min and 5 cable pulls | Zero 60 s USB rests caused by switches; every pull recovered per S2/S4 |

---

## 3. Gates (owner decisions)

| Gate | Question | Recommendation | Status |
|---|---|---|---|
| G16 | Add a **keepalive packet** to the wire format? Header unchanged (21 bytes, same magic); new codec value `STREAM_CODEC_KEEPALIVE = 0x7F` with `frame_size == 1` and one payload byte (reason: 0 idle, 1 media reconfiguring). Phone and receiver must be updated together; an old receiver rejects the new packet | **Approve.** It is the only fix for LS-1 that keeps fast dead-link detection (2 s) and never confuses a reconfiguring phone with a dead cable | APPROVED 2026-12-06 |
| G17 | Let the GPU ring follow the stream size: shared-memory layout **v2** with a new mapping name, receiver and OBS plugin updated together | **Approve** if the GPU source is used live. Reject if Media Source is enough; then 1080p stays black on the GPU source | APPROVED 2026-12-06 |
| G18 | Move a Wi-Fi session back to USB automatically (**fail-back**) when the cable is good again, on by default, with `--no-failback` to turn it off | **Approve** | APPROVED 2026-12-06 |

If G16 is rejected, L1.A replaces L1.1 and L1.2 (weaker: longer dead-link
detection, see the task).

---

## 4. Phases and branch map

```
Phase 0 (no gate, start now)     Phase 1 (preset switch)          Phase 2 (failover + fail-back)       Phase 3
L0.1 diag/ios-switch-timing ───┐ L1.1 feat/wire-keepalive (G16) ─► L1.2 fix/receiver-link-liveness ─┐
L0.2 fix/receiver-single-instance│ L1.3 fix/ios-preset-switch-order                                    │
L0.3 fix/receiver-payload-progress L1.4 feat/gpu-ring-any-size (G17)                                   ├─► L3.1 docs
L0.4 docs/preset-switch-workarounds                                L2.1 refactor/receiver-usb-watcher ─► L2.3 feat/receiver-session-handoff ─► L2.4 feat/receiver-usb-failback (G18)
L0.5 test/e2e-size-switch                                          L2.2 fix/ios-observe-pc-close            L2.5 fix/receiver-standby-refresh     ├─► DC-L, L3.2 soak
                                                                   L2.6 feat/ios-standby-hint (optional)
```

Independent tasks (no shared files) may run in parallel sessions: L0.1, L0.2,
L0.3, L0.4, L0.5, L1.3, L2.2. Tasks that touch `receiver.cpp`'s session loop
(L0.3, L1.2, L2.3, L2.4) go one at a time in the order shown.

Model size: **H** = small model is enough, **S** = mid model, **O** = largest model.

---

## 5. Phase 0 — measure and quick wins

### L0.1 Phone logs how long a switch is silent · `diag/ios-switch-timing` · H · deps — 

Why: cause A depends on the real gap. Measure it before tuning anything.

Files: `ios/CameraStreamer.swift`, `ios/StreamSender.swift`, `tests/stream_sender_source_contract.sh` (or `tests/camera_feedback_source_contract.sh`).

| Sub | Step | Done when |
|---|---|---|
| a | Add a contract assertion for the new status text `Switch live after %d ms` (format below). It fails | `sh tests/<contract>.sh` fails on that line |
| b | `StreamSender`: record `discontinuityStartUptime` in `resetForDiscontinuity`; when the first keyframe after it completes its send (`pumpSend` completion with the current `sendGeneration`), call a new `onDiscontinuityEnded: ((TimeInterval) -> Void)?` with the elapsed seconds, then clear the start | One call per discontinuity, none without one |
| c | `CameraStreamer`: report `Switch live after <ms> ms (<reason>)`, where reason is the text passed to `resetForDiscontinuity` (stored with the start) | Contract from (a) passes |
| d | No per-frame cost: the check in the send completion is one optional compare | Review notes it |

Contract changes: the new assertion only.
Device check: DC-L item 1 records the numbers for 4K→1080p, 1080p→720p, 4K→Cine 4K.

### L0.2 Single receiver instance · `fix/receiver-single-instance` · H · deps —

Files: `windows/receiver.cpp`, `tests/receiver_source_contract.sh`, `docs/QUICKSTART.md`.

| Sub | Step | Done when |
|---|---|---|
| a | Contract: `receiver.cpp` creates `Local\\IPhoneCameraStream.Receiver` with `CreateMutexW` and checks `ERROR_ALREADY_EXISTS` before `WSAStartup` | Contract fails |
| b | In `main`, before any socket: create the named mutex; if it already exists, log `ERROR: another receiver.exe is already running; close it first` and return 2. Keep the handle for the process lifetime | Contract passes; a second start exits with that line (manual run, note in report) |
| c | QUICKSTART troubleshooting row: "Receiver says another receiver.exe is running" | Doc row present |

Not a stream failure, so R-ENG-ERR (never exit on stream failure) is not touched.
Contract changes: new assertion only.

### L0.3 Payload timeout counts inactivity, not total time · `fix/receiver-payload-progress` · S · deps —

Files: new `windows/read_deadline.h`, `tests/read_deadline_test.cpp`, `windows/receiver.cpp`,
`tests/receiver_source_contract.sh`, `scripts/check.sh`, `.github/workflows/build.yml`,
`tests/test_registry_contract.sh` (if it lists tests), `tests/e2e/ipcam_e2e.py`.

| Sub | Step | Done when |
|---|---|---|
| a | Pure unit `read_deadline.h` (C++ std only): `ReadDeadline(now, idleMs, capMs)`, `OnProgress(now)`, `Expired(now)`. Expired when `now - lastProgress >= idleMs` or `now - start >= capMs`. Runtime test first: progress extends, cap still ends, zero progress ends at idleMs | Test written, compiles, fails before the header exists |
| b | Implement the header | `read_deadline_test` passes |
| c | Wire the test into `scripts/check.sh` and `build.yml` (both, same build line style as `transport_failover_test`) | Registry contract passes |
| d | `read_exact` takes a `ReadDeadline` instead of a fixed deadline; every `recv` that returns bytes calls `OnProgress`. Header reads: idle = the existing timeout, cap = idle (no change). Payload reads: idle = the existing payload timeout, cap = 10 s | `receiver_source_contract.sh` updated (see below) and passing |
| e | e2e scenario `slow_idr`: fake phone sends a 2 MB join AU in 64 KiB pieces over 3 s, then normal frames. Check: no `timed out` line, the session continues | `sh tests/receiver_e2e_test.sh <exe> slow_idr` passes in CI (Windows job) |

Contract changes: the `read_exact` signature lines in `receiver_source_contract.sh`
(reason: the deadline is now an object). `kFailoverStallTimeoutMs = 2` stays pinned.

### L0.4 Docs: preset-switch workarounds now · `docs/preset-switch-workarounds` · H · deps —

Done in this planning change (see section 9). Nothing left unless DC-L item 3
disproves the OBS bounding-box advice.

### L0.5 e2e: the relay follows a size switch · `test/e2e-size-switch` · S · deps —

Why: T5.5 left AC3 (e2e 1080p→720p) open; L1 needs a regression test for the
relay side of a switch.

| Sub | Step | Done when |
|---|---|---|
| a | Add fixture `tests/e2e/fixtures/testsrc_180p60_k60.h265` made with the README command at `size=320x180`; document it in `tests/e2e/README.md` | File and doc line present |
| b | Scenario `size_switch`: 2 s of the 360p fixture, a 1.0 s gap (no packets), then 3 s of the 180p fixture, on one connection (`--host`, so the 15 s idle timeout applies) | Scenario runs |
| c | Checks: receiver logs `stream size 320x180`; no `stream ended`; the UDP sink sees a fresh PAT/PMT after the switch and no continuity errors inside each muxer run; `ffprobe` on the captured TS shows both sizes | `receiver_e2e_test.sh <exe> size_switch` passes in CI |
| d | Add `size_switch` to the scenario list in `scripts/check.sh` and `build.yml` | Both lists match |

---

## 6. Phases 1 and 2 — tasks

### L1.1 Keepalive packet on the wire · `feat/wire-keepalive` · O · Gate G16 · deps L0.1

One change, all parts together (R-ARCH-2, CLAUDE.md "A wire-format field or constant").

| Sub | Step | Done when |
|---|---|---|
| a | Golden vector first: add a keepalive header (`codec 0x7F`, `frame_size 1`) to `tests/protocol_selftest.cpp` and `tests/stream_header_test.swift`; assert `stream_header_is_valid` accepts it and rejects `codec 0x7F` with `frame_size 0` or `2` | Both tests fail |
| b | `protocol/stream_protocol.h`: `STREAM_CODEC_KEEPALIVE = 0x7F`, `STREAM_KEEPALIVE_SIZE 1`, reason values `STREAM_KEEPALIVE_IDLE 0`, `STREAM_KEEPALIVE_RECONFIGURING 1`; validity: keepalive only with `frame_size == 1` | C++ selftest passes |
| c | `shared/StreamHeader.swift` mirror (`StreamCodec.keepalive = 0x7F`, the size and reasons) | Swift test passes in CI; `protocol_parity_contract.sh` updated and passing |
| d | Receiver: in `receive_session`, a keepalive header reads its 1 byte into a stack byte (no `av_new_packet`), never reaches the relay, decoder, join gate or timing stats, and counts `keepalive=` in the STAT line | `receiver_source_contract.sh` assertion added and passing |
| e | Phone sender: a 250 ms repeating timer on `queue` (reuse the pattern of `startLinkTimer`). When `connectionReady`, nothing is in flight or queued, and the last send started ≥ 250 ms ago, send a keepalive packet; reason = `waitingForKeyFrame ? reconfiguring : idle`. It bypasses the keyframe gate and the 8-packet queue cap; it never counts as a sent frame | `stream_sender_test.swift` socket case: an idle connected sender emits a keepalive within 400 ms; a streaming sender emits none |
| f | e2e: the fake phone (`ipcam_e2e.py`) can send keepalives; scenario `keepalive_gap`: frames, 5 s of keepalives only, frames again; check the session survives and the relay sees no gap-induced reopen | Scenario passes in CI |
| g | Docs: `CLAUDE.md` purpose line ("21-byte header plus one Annex-B access unit **or a 1-byte keepalive**"), `docs/architecture.md` wire section, `ENGINEERING_RULES.md` if it lists codec IDs | Docs match the header |

Contract changes: `protocol_parity_contract.sh` (new constants, reason: G16);
`receiver_source_contract.sh` codec check lines (reason: keepalive is accepted).

### L1.2 Receiver link liveness (keepalive-aware) · `fix/receiver-link-liveness` · S · Gate G16 · deps L1.1, L0.3

| Sub | Step | Done when |
|---|---|---|
| a | Pure unit `windows/link_liveness.h` + `tests/link_liveness_test.cpp` (wired into `check.sh` and `build.yml`). API: `OnPacket(nowMs, isFrame)`, `LinkDeadlineMs()` (first packet: 4 s; then 2 s since the last packet of any kind), `MediaSilentFor(nowMs)` (time since the last frame). Test first: keepalives keep the link alive with no frames; silence of 2 s ends it; no packet at all ends it at 4 s | Test fails, then passes |
| b | `receive_session` asks `link_liveness` for the header timeout instead of the `frames == 0 ? … : …` expression | Source contract updated and passing |
| c | Log once per gap when frames stop but keepalives continue for ≥ 5 s: `INFO: phone is reconfiguring the camera; link alive (keepalive)`; log once when frames resume. Never end the session for media silence alone | e2e `keepalive_gap` checks the two lines |
| d | `SessionResult.stalled` now means "the link went silent". Document it at the struct | Comment present |

Contract changes: lines 137–140 of `receiver_source_contract.sh` that pin the
timeout expression (reason: replaced by `link_liveness`). `kFailoverStallTimeoutMs`
may move into the header; its value (2 s) stays pinned there.

### L1.A Fallback if G16 is rejected · `fix/receiver-stall-tolerance` · S · Alt G16 · deps L0.1

Weaker: detection of a really dead link gets slower.

| Sub | Step | Done when |
|---|---|---|
| a | `transport_failover_test.cpp` first: a single stalled USB session with frames > 0 retries USB once (no rest); a second stall within `kFlapWindowMs` rests it | Test fails, then passes |
| b | `Policy::OnSessionEnded`: `stalled` alone no longer rests USB; `frames == 0` or flapping still does | Test passes |
| c | `kFailoverStallTimeoutMs` = the L0.1 worst switch gap + 1 s (at most 4 s) | Contract pin updated with the measured number as the reason |

### L1.3 Phone: one encoder per switch · `fix/ios-preset-switch-order` · H · deps —

| Sub | Step | Done when |
|---|---|---|
| a | Contract first (`camera_feedback_source_contract.sh` or the preset contract): inside `setPreset`, `invalidateEncoder(reason: nil)` and `sender.resetForDiscontinuity` come before `self.session.commitConfiguration()` on the success path | Contract fails |
| b | Move them. Keep `setActivePreset` before the commit (frames of the new size must not look wrong). The failure path keeps today's order | Contract passes; Swift builds in CI |
| c | Same review for `setOutputOrientation` (it already invalidates after commit: move it the same way) | Contract covers both |

Measured effect is in DC-L item 1 (L0.1 numbers before and after).

### L1.4 GPU ring follows the stream size · `feat/gpu-ring-any-size` · O · Gate G17 · deps —

| Sub | Step | Done when |
|---|---|---|
| a | Tests first: `gpu_ring_publish_gate_test.cpp` — a size change while live returns `Recreate` (new step) instead of `TearDownAndSkip`; unsupported sizes (not in the allowlist) still skip. `gpu_frame_transport_contract_test.cpp` — `valid()` accepts 1280x720, 1920x1080, 3840x2160, their portrait swaps, at 30 or 60 fps, and rejects others | Tests fail |
| b | `gpu_frame_transport.h`: `kVersion = 2`, mapping name `…GpuFrames.v2` (an old plugin never opens a v2 ring), `valid()` uses the allowlist | Contract test passes |
| c | `gpu_ring_publish_gate.h`: allowlist instead of 3840x2160; `Recreate` on size change | Gate test passes |
| d | `gpu_frame_publisher.cpp`: on `Recreate`, release the slots, create textures at the frame size, write width/height/fps, bump `generation` | Receiver links in CI |
| e | `obs_gpu_source/iphone_gpu_source.cpp`: drop `kWidth`/`kHeight`; `GetWidth`/`GetHeight` return the attached ring's size; re-attach on a generation bump already exists — keep it | Plugin builds in CI |
| f | Docs: QUICKSTART GPU troubleshooting row and `OBS-SETUP` notes lose the "4K60 Landscape only" rule | Docs match |

Contract changes: the 3840x2160 pins in `gpu_frame_transport_contract_test.cpp`,
`architecture_boundary_contract.sh` (if it pins the mapping name) — reason: G17.

### L2.1 USB discovery off the video loop · `refactor/receiver-usb-watcher` · S · deps L0.2

| Sub | Step | Done when |
|---|---|---|
| a | Pure part first: `transport_failover.h` gains `UsbPresence` (`OnPoll(nowMs, present)`, `PresentSinceMs()`, `Present()`), debounced: present only after 2 polls in a row. Test in `transport_failover_test.cpp` | Test fails, then passes |
| b | `UsbWatcher` class in `receiver.cpp` (beside `WifiStandby`, same thread pattern): every 1 s runs `usbmuxd_answers()` and `usbmuxd_get_device_list`, honors `IPHONE_CAMERA_UDID`, stores the chosen device handle and feeds `UsbPresence`. Never connects | Source contract: the main loop no longer calls `usbmuxd_get_device_list` directly |
| c | `connect_to_device` for USB uses the watcher's handle: no list call on the video loop; with no handle it goes straight to the Personal Hotspot fallback | Receiver links in CI; e2e unaffected |
| d | `--usb-only` and `--wifi` keep their behavior (the watcher runs only when USB can be used) | Report lists the manual checks |

### L2.2 Phone notices a PC close at once · `fix/ios-observe-pc-close` · S · deps —

| Sub | Step | Done when |
|---|---|---|
| a | Socket test first (`stream_sender_test.swift`): the test client closes its socket while the sender is idle; the sender reports `onDisconnect("PC closed the connection")` within 500 ms without sending | Test fails |
| b | On `.ready`, start a receive loop: `conn.receive(minimumIncompleteLength: 1, maximumLength: 64)`; bytes are ignored and the loop re-arms; `isComplete` or an error → `noteDisconnect("PC closed the connection")`, `dropConnection()`, publish `.disconnected` | Test passes in CI |
| c | The loop ignores completions from a replaced connection (`self.connection === conn`) | Covered by the existing replace test |

### L2.3 Session handoff without a gap · `feat/receiver-session-handoff` · O · deps L1.2 (or L1.A), L2.1

Why: the phone keeps only its newest connection, so the receiver can open the new
transport first and let the phone switch; the old socket dies by itself.

| Sub | Step | Done when |
|---|---|---|
| a | Pure first: `Policy::OnSwitched(Transport to)` — a deliberate switch is not a loss: no rest, no flap count. Test | Test fails, then passes |
| b | `SessionSwitch` (in `receiver.cpp`): an atomic slot that a worker thread fills with an already-connected socket and its transport. `receive_session` checks it once per packet (one atomic load) and returns `{switched = true}` when it is set | Source contract pins the check and that it is outside any per-byte loop |
| c | `run_receiver`: on `switched`, close the old socket, take the new one, call `OnSwitched`, **skip** the 250 ms sleep, keep the relay (it already survives reconnects) | Contract passes |
| d | e2e `handoff`: two fake phones (`--host` A streams; a test-only env `IPCAM_TEST_HANDOFF_HOST=B` makes the worker connect to B after 2 s). Checks: no `stream ended` line, join wait on B, OBS-side TS continuous apart from one discontinuity flag | Passes in CI. The env var is read only when set, and is documented as test-only in `tests/e2e/README.md` |

### L2.4 Fail-back to USB · `feat/receiver-usb-failback` · S · Gate G18 · deps L2.3

| Sub | Step | Done when |
|---|---|---|
| a | Pure first: `Policy::ShouldFailBack(nowMs, onWiFi, usbPresentSinceMs)` — true when on Wi-Fi, USB is not resting, USB has been present ≥ 3 s, and the last fail-back attempt is ≥ 10 s ago. A fail-back whose USB session delivers no frame within 4 s counts as a USB failure (rest applies). Tests for each clause | Tests pass |
| b | While a Wi-Fi session runs, `UsbWatcher` asks the policy each poll; when due it calls `usbmuxd_connect` on its own thread and fills `SessionSwitch` | Contract: connect happens on the watcher thread |
| c | `--no-failback` turns it off; usage line updated in both places it is printed | Contract pins the flag |
| d | Log `INFO: USB is back; moving the stream from Wi-Fi to USB` once per fail-back | Contract pins the string |
| e | The phone needs no change: a new connection already replaces the old one and starts on an IDR at the USB bit rate (`setLinkIsWiFi(false)`). Confirm by reading, note in the report | Report |

### L2.5 Fresher Wi-Fi standby address · `fix/receiver-standby-refresh` · H · deps —

| Sub | Step | Done when |
|---|---|---|
| a | `WifiStandby::kRefreshMs` 30 s → 10 s (one mDNS query, no connect) | Contract pin updated (reason: LS-11) |
| b | When a failover connect to the standby address fails, the existing `RefreshNow()` runs, and the loop tries Wi-Fi again once as soon as a **different** address arrives (bounded: one extra try) | Source contract |

### L2.6 Phone hint when there is no Wi-Fi standby · `feat/ios-standby-hint` · H · OPTIONAL · deps —

| Sub | Step | Done when |
|---|---|---|
| a | While connected over USB with the Wi-Fi switch off, the status panel shows `USB only • no Wi-Fi failover` | Contract pins the text |

---

## 7. Phase 3 — docs, device check, soak

### L3.1 Docs after the code · `docs/link-stability` · H · deps every merged L task

| Sub | Step | Done when |
|---|---|---|
| a | QUICKSTART Wi-Fi section: replace "A running Wi-Fi session is not moved back to USB" with the fail-back behavior (if G18 merged); add `--no-failback` | Matches the code |
| b | QUICKSTART: remove the `--usb-only` workaround row added by L0.4 once L1.2 (or L1.A) is merged | Row gone |
| c | `docs/architecture.md`: transport section (USB watcher, handoff, fail-back, keepalive) | Matches the code |
| d | `CLAUDE.md` module map: new units (`read_deadline.h`, `link_liveness.h`) in the pure-relay-logic row; wire format line if G16 merged | `architecture_boundary_contract.sh` passes |
| e | `EXECUTION_PLAN.md` findings F-rows that this plan closes get a "fixed by LINK_STABILITY_PLAN L…" note in section 11 | Change-log row present |

### DC-L Owner device check (manual)

| # | Check | Record |
|---|---|---|
| 1 | Switch 4K→1080p, 1080p→720p, 720p→4K, 4K→Cine 4K, 5 times each, default `receiver.exe`. Note the phone's `Switch live after … ms` lines | Worst and median per switch, before and after L1.3 |
| 2 | Same with the GPU source (after L1.4) | Source shows every size |
| 3 | Media Source item with and without the bounding box from L0.4 | Picture fills the canvas after a switch |
| 4 | Pull the cable 5 times while streaming, Wi-Fi standby ready | Time to video on Wi-Fi (S2) |
| 5 | Plug it back each time | Time to USB, freeze length (S4) |
| 6 | Turn the router's Wi-Fi off for 30 s while on USB | No effect (S5) |
| 7 | Start a second `receiver.exe` | Refused, first keeps streaming (S7) |

### L3.2 Soak sign-off · `docs/link-stability-soak` · H · deps DC-L

30 minutes, one preset switch every 2 minutes, 5 cable pulls. Record in section 10
of `EXECUTION_PLAN.md`: reconnect count, USB rests (expected 0 from switches),
worst freeze, thermal state (S8).

---

## 8. Status tracker

Status values: `TODO`, `IN-PROGRESS`, `DONE-PENDING-MERGE`, `DONE`, `BLOCKED`, `SKIPPED`.

| Task | Branch | Model | Depends on | Gate | Status | Date | Notes |
|---|---|---|---|---|---|---|---|
| L0.1 | diag/ios-switch-timing | H | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L0.2 | fix/receiver-single-instance | H | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L0.3 | fix/receiver-payload-progress | S | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L0.4 | docs/preset-switch-workarounds | H | — | — | DONE | 2026-12-06 | In the planning change (section 9), on main |
| L0.5 | test/e2e-size-switch | S | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L1.1 | feat/wire-keepalive | O | L0.1 | G16 | DONE | 2026-12-06 | On main (0c15e02) |
| L1.2 | fix/receiver-link-liveness | S | L1.1, L0.3 | G16 | TODO | | |
| L1.A | fix/receiver-stall-tolerance | S | L0.1 | Alt G16 | SKIPPED | 2026-12-06 | G16 approved |
| L1.3 | fix/ios-preset-switch-order | H | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L1.4 | feat/gpu-ring-any-size | O | — | G17 | DONE | 2026-12-06 | On main (b41bd93) |
| L2.1 | refactor/receiver-usb-watcher | S | L0.2 | — | TODO | | |
| L2.2 | fix/ios-observe-pc-close | S | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L2.3 | feat/receiver-session-handoff | O | L1.2 or L1.A, L2.1 | — | TODO | | |
| L2.4 | feat/receiver-usb-failback | S | L2.3 | G18 | TODO | | |
| L2.5 | fix/receiver-standby-refresh | H | — | — | DONE | 2026-12-06 | On main (b41bd93) |
| L2.6 | feat/ios-standby-hint | H | — | — | TODO | | optional |
| L3.1 | docs/link-stability | H | merged L tasks | — | TODO | | |
| DC-L | (owner) | — | L1.x, L2.x | — | TODO | | |
| L3.2 | docs/link-stability-soak | H | DC-L | — | TODO | | |

---

## 9. Plan change log

| Date | Change | By |
|---|---|---|
| 2026-12-06 | Plan created from a code review of `95ba117`: two causes for the 1080p drop (2 s stall in default mode + 60 s USB rest; 4K-only GPU ring), 13 ranked findings, gates G16–G18. L0.4 docs written in the same change (QUICKSTART known issue and workarounds) | Claude (Opus), at the owner's request |
| 2026-12-06 | Owner approved G16 (keepalive packet), G17 (GPU ring any size) and G18 (fail-back to USB, on by default). L1.A SKIPPED | Claude (Opus), owner decision |
| 2026-12-06 | Tracker: L0.1–L0.5, L1.1, L1.3, L1.4, L2.2 and L2.5 merged to main and marked DONE. LS-1 stays open until L1.2 | Claude (Opus) |
