# Engineering Rules

Single source of truth for repository rules. `CLAUDE.md` is the map, the
`.claude/skills/` files are workflows, and this file holds the rules. Cite rules
by ID (`R-ARCH-3`) instead of restating them.

Rules marked **(observed)** codify what the code already does. Rules marked
**(proposed)** are new standards introduced with the AI-native tooling. Follow
both kinds.

## Enforcement categories

| Category | Mechanism | Covers |
|---|---|---|
| Automatic | `sh scripts/check.sh` locally; `.github/workflows/build.yml` in CI | Boundaries R-ARCH-1..7, protocol parity, test registry, source contracts, unit tests, receiver link, iOS build |
| Architecture review | `architecture-alignment` skill, before and after the change | Module ownership, dependency direction, contracts, coupling, recovery semantics |
| Human judgment | Stop and ask the user (see the list at the end) | Product trade-offs, wire-format changes, new dependencies, network exposure |

A check that could not run, such as a missing compiler, is **unverified**, not
passed. Report it.

## Architecture rules (R-ARCH)

| ID | Rule | Enforced by |
|---|---|---|
| R-ARCH-1 | `protocol/stream_protocol.h` owns the wire format. It stays dependency-free C (`<stdint.h>` only, `extern "C"`). Product code never includes `tests/`. **(observed)** | `architecture_boundary_contract.sh`, `protocol_selftest.cpp` |
| R-ARCH-2 | `shared/StreamHeader.swift` is the only Swift mirror of the protocol. It is Foundation-only and must match the C header in magic, size, codec IDs, and byte layout. The TCP port (12345) must match between `StreamSender.port` and `DEVICE_PORT`. **(observed; enforcement proposed)** | `protocol_parity_contract.sh`, golden vector in `protocol_selftest.cpp` + `stream_header_test.swift` |
| R-ARCH-3 | iOS layering: `AppDelegate` → `SceneDelegate` → `CameraViewController` → `CameraStreamer` → `StreamSender` → `StreamHeader`. The UI never references the transport. Only `StreamSender` frames packets. `StreamSender` imports only Foundation and Network. **(observed)** | `architecture_boundary_contract.sh` |
| R-ARCH-4 | Pure logic lives in standalone units that compile without the app or SDKs: `ios/LengthPrefixedHEVC.swift` (Foundation/CoreMedia), `ios/QualityAdvisor.swift`, `ios/CrashReportStore.swift`, `ios/BackgroundOptions.swift` and `ios/CaptureStallPolicy.swift` (Foundation only), and `windows/relay_timestamp.h`, `relay_recovery.h`, `hevc_access_unit.h`, `hevc_sps.h`, `stream_timing.h`, `wifi_discovery.h`, `crash_report.h`, `obs_tcp_flow.h`, `obs_decoder_cap.h`, `gpu_ring_reader.h`, `gpu_ring_publish_gate.h`, `transport_failover.h`, `read_deadline.h` (C++ standard headers only). New pure logic goes into a unit like these, with a runtime test. **(observed)** | `architecture_boundary_contract.sh`, runtime tests |
| R-ARCH-5 | The supported Windows product is `receiver.exe` (`receiver.cpp` + `gpu_frame_publisher.*`) plus the optional OBS source plugin `windows/obs_gpu_source/` ("iPhone 4K60 (GPU)"). Both share the ring layout in `windows/gpu_frame_transport.h`. The plugin only reads the `--gpu-ring` ring: from this repo it includes only `gpu_ring_reader.h` and `gpu_frame_transport.h`, never FFmpeg, usbmux, or receiver code, and `receiver.exe` never includes libobs. **(observed)** | `architecture_boundary_contract.sh` |
| R-ARCH-6 | The DirectShow / Media Foundation virtual-camera prototype was removed on 2026-12-06 (`windows/virtual_camera.cpp`, `directshow_compat*.h`, `frame_store.h`, `iphonecamera.def`, `windows/mf_virtual_camera/`). It stays removed: none of those files exist and no build file names them. Reviving it is a human decision. **(observed)** | `architecture_boundary_contract.sh`, `windows_ci_contract.sh` |
| R-ARCH-7 | The repo vendors no third-party source. `third_party/VCamSample/` was removed with the prototype; vendoring code again is a human decision, and nothing references `third_party/`. **(observed)** | `architecture_boundary_contract.sh` |

## Engineering rules (R-ENG)

**R-ENG-ERR: Error handling** (observed)
- C++: no exceptions. Return `bool`, `SOCKET`, or an FFmpeg status. Log with the prefixes
  `ERROR:`, `WARN:`, `INFO:`, `STAT:` via `printf`/`fprintf(stderr, …)`.
- A broken session ends `receive_session`, and `run_receiver` reconnects. The receiver
  never exits on a phone, USB, or OBS failure.
- Recoverable relay failures are counted (`relayWriteFailures` → `relayDrop`), not fatal.
- Swift: report through `report(_:)`, which logs and hops to the main queue for `onStatus`. Failures
  schedule recovery (`scheduleRecovery`, `scheduleRestart`) with backoff. They never crash.

**R-ENG-CONC: Concurrency, iOS** (observed)
- Each piece of mutable state is confined to one `DispatchQueue` (assert with
  `dispatchPrecondition`) or guarded by a dedicated `NSLock`.
- Async callbacks capture `[weak self]`. Stale completions are discarded with generation
  counters (`sendGeneration`, `encoderGeneration`, `healthRevision`).
- UI updates happen on the main queue only.

**R-ENG-RECOVER: Discontinuity handling** (observed)
After any discontinuity (connect, reconnect, transport wait, send-queue overflow, encoder rebuild, relay reopen),
delta frames are dropped until a decoder join point arrives: an HEVC AU containing VPS+SPS+PPS+IDR.
- Sender: `waitingForKeyFrame`; `resetForDiscontinuity` for media-only discontinuities. Encoder: forced keyframe on `onClientConnected`.
- Receiver: `waitingForRandomAccess`. Relay: `RelayRecoveryGate`.

Never weaken one side without the other.

**R-ENG-INPUT: Untrusted input** (observed)
Treat every byte from the network as untrusted.
- Decode headers with `stream_header_read` and check `stream_header_is_valid` before any allocation.
- Never cast network buffers to the packed struct.
- `STREAM_MAX_FRAME_SIZE` (16 MiB) bounds allocation.
- Use `av_new_packet` (padding) for FFmpeg input.

**R-ENG-TIME: Timestamps** (observed)
Never subtract unsigned source timestamps directly. The relay timeline follows PC
arrival time through `ArrivalTimestampClock` (G5), never the phone clock, and is
never reset between phone sessions; an idle gap advances it by at most 2 s
(`kMaxGapUs`), so PTS grows with streamed time only. Mux PTS stays strictly increasing. The phone
timestamp is diagnostics only (`StreamTimingStats` skew).

**R-ENG-PERF: 4K60 hot path** (observed)
Applies to per-frame paths:
- No per-frame disk writes. The receiver writes none, and the app writes only the one-file crash report.
- No per-frame logging: statistics are rate-limited (`frames % 120`).
- No unbounded queues: the sender is capped at `maxQueuedPackets = 8` and drops when full.
- No CPU pixel copies on the GPU path.

**R-ENG-STYLE: Conventions** (observed; no formatter is configured)
- C++20 with 4-space indent.
- Free functions are `static snake_case` in `receiver.cpp`. Classes are `final PascalCase` with `PascalCase()` methods.
- Members take a trailing underscore (`last_mux_pts_`), constants `kName`, and protocol macros `STREAM_*`.
- Swift 5 with 4-space indent. Use `final class`, `private` by default, and Swift API naming.
- Match the surrounding code. Don't reformat untouched lines.

**R-ENG-TEST: Tests** (observed pattern; registry proposed)
- A behavior change in a pure unit (R-ARCH-4) needs a runtime test in `tests/*_test.{cpp,swift}`.
- A behavior change in platform-bound code needs an assertion in a source contract,
  `tests/*_contract.sh`. This covers AVFoundation, VideoToolbox, Network.framework, FFmpeg I/O, and Winsock.
- Source contracts pin identifiers. If a change renames a pinned identifier, update the
  contract in the same change and say why.
- Delete an assertion only when the behavior it guards is intentionally removed.
- Every test file must run in CI **and** in `scripts/check.sh`, unless it is nested, that is run by another contract (`test_registry_contract.sh`).
- Shell tests start with `#!/usr/bin/env sh` and `set -eu`, take file paths as arguments with
  defaults, and strip `\r` before parsing, because Windows checkouts are CRLF.
- Never compile tests with `NDEBUG`.
- End-to-end: `tests/receiver_e2e_test.sh` drives `tests/e2e/` (Python 3 stdlib
  + ffmpeg CLI only; approved gate G1). It runs the real `receiver.exe` against a
  fake iPhone, including fault scenarios and a memory/handle soak.

**R-ENG-DOCS: User-facing docs** (observed)
Update the user-facing docs in the same change when you change any of these:
- CLI flags, ports, or OBS settings
- setup steps
- whether a component is supported

The user-facing docs are `README.md`, `docs/QUICKSTART.md`, `OBS-SETUP.md`, `docs/BACKDOOR.md`, and `docs/architecture.md`.

**R-ENG-DEPS: Dependencies** (observed)
Runtime dependencies are system frameworks, FFmpeg, and libusbmuxd only. Adding any other
dependency is a human-judgment decision.
Test-only tooling: Python 3 stdlib and the ffmpeg/ffprobe CLIs (G1).

**R-ENG-SEC: Network exposure** (proposed)
Do not widen network exposure:
- The receiver binds to the iPhone USB interface (`bind_iphone_usb_interface`).
- The OBS relay targets `127.0.0.1` only.

New listeners or non-loopback outputs need human approval. Debt D4 is the existing exception.

Approved exception (G7, option A): the phone streams over Wi-Fi only while the
user turns on the Wi-Fi switch. It is off by default, and while it is off the
listener sets `prohibitedInterfaceTypes = [.wifi, .cellular]`. There is no
authentication. Do not weaken this default (`stream_sender_source_contract.sh`).

## Human-judgment decisions (stop and ask)

- Any wire-format change: header fields, magic, size, codecs, or port. Old app builds break silently (D3).
- Reviving the removed virtual-camera prototype (R-ARCH-6), or vendoring third-party code (R-ARCH-7).
- New dependencies, toolchains, CI platforms, or formatters/linters that reformat existing code.
- Changing the 4K60/HEVC target, bitrate, or default receiver mode. Roadmap item 6 (background) was
  opened by the owner on 2026-12-03 (T5.12): Apple's own Vision/Core Image only, off by default, and
  independent of camera quality. Custom segmentation models or shaders, and item 7, still need approval.
- Anything that changes network exposure (R-ENG-SEC) or fixes D4.

## Known technical debt

Do not copy these patterns. Fix them only when that is the task.

| ID | Debt | Smallest correction |
|---|---|---|
| D1 | ~~`windows/gpu_frame_publisher.h` included `mf_virtual_camera/gpu_frame_transport.h`, so supported code depended on the archived directory~~ | Fixed 2026-12-06: the header moved to `windows/gpu_frame_transport.h` and the prototype was removed |
| D2 | `ios/CameraStreamer.swift` (~1,940 lines) owns capture, encode, recovery, telemetry, health, the watchdog and bit rate adaptation | Add no new responsibilities. Extract pure logic into R-ARCH-4 units when touched. Moved out so far: the capability report (`ios/CapabilityReport.swift`) and, on 2026-12-06, `StreamPreset`/`OutputOrientation` (`ios/StreamPreset.swift`) |
| D3 | The wire header has no version field | Human decision. A version needs a coordinated app + receiver release |
| D4 | USB-only by default; Wi-Fi is opt-in (G7-A) and unauthenticated while on. The newest connection replaces the current one | Human decision. A pairing PIN (G7 option B) needs a protocol change |
| D5 | ~~The sender accepted frames up to `UInt32.max`, but the receiver rejects anything over 16 MiB~~ | Fixed by T1.7: `StreamSender.send` guards `StreamHeader.maxFrameSize` and requests a keyframe |
| D6 | Source contracts are grep-based: they pin names and strings, not behavior | Prefer runtime tests for logic you can extract |
| D7 | ~~`scripts/build_windows.sh` and `build_ios.sh` held placeholder paths and were not used by CI~~ | Fixed 2026-12-06: deleted. `scripts/build_receiver_msys2.sh` mirrors CI |
| D8 | `receiver.cpp` mixes discovery, transport, and decode | Partly fixed 2026-12-06: the OBS relay output (`ObsUdpRelay`, `ObsTcpEndpoint`, the decoder thread cap) moved to `windows/obs_output.h` and `log_line` to `windows/receiver_log.h`. Extract further only when changing that code |
| D9 | No clang-format, SwiftLint, or `-Wall` in CI. Style is review-enforced | Human decision (reformat churn) |
| D10 | ~~`gpu_frame_transport_contract_test.cpp` is archived, but `--gpu-ring` writes that layout~~ | Fixed: the OBS GPU source made `--gpu-ring` supported, so the test runs in CI and `scripts/check.sh` |
