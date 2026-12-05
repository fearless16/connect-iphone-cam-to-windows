# Refactor Plan: dead code, plain language, smaller files, hot-path check

| | |
|---|---|
| Status | DONE (merged into `main` 2026-12-06; `main` CI green, run 47560285099) |
| Created | 2026-12-06 |
| Baseline | `main` at the merge of `fix/usb-wifi-failover` (`b9d5a60`) |
| Owner | repo owner (human). Approves merges and device checks |
| Rule | Behavior, wire format, ports, CLI flags and log strings that contracts pin do not change |

The work is split into four small branches. Each one starts from the branch before it,
so they merge into `main` in order (R1, R2, R3, R4). Every task follows the CLAUDE.md
**Mandatory workflow** and ends with `sh scripts/check.sh` at 0 FAIL.

## Decisions (owner, 2026-12-06)

- Merge `fix/usb-wifi-failover` into `main` first, then branch from `main`.
- Delete the archived virtual-camera prototype and `third_party/VCamSample/`.
  This retires R-ARCH-6 and R-ARCH-7 and fixes debt D1.
- Structural split depth: moderate. Move the Swift enums out of `CameraStreamer.swift`
  (D2) and the OBS output classes out of `receiver.cpp` (D8).

## R1 · `refactor/remove-dead-code`

| Step | Task | Done when |
|---|---|---|
| R1.1 | Move `windows/mf_virtual_camera/gpu_frame_transport.h` to `windows/gpu_frame_transport.h`. Repoint `gpu_frame_publisher.h`, `obs_gpu_source/iphone_gpu_source.cpp` and `tests/gpu_frame_transport_contract_test.cpp` | Nothing includes `mf_virtual_camera/`; D1 marked fixed |
| R1.2 | Delete `windows/virtual_camera.cpp`, `directshow_compat*.h`, `frame_store.h`, `iphonecamera.def`, the rest of `windows/mf_virtual_camera/`, and `third_party/VCamSample/` | The files are gone |
| R1.3 | Delete `tests/virtual_camera_source_contract.sh` and `tests/virtual_camera_contract_test.cpp`; drop the `archived` list from `test_registry_contract.sh` | Registry passes with no archived list |
| R1.4 | Remove the `BUILD_DIRECTSHOW_PROTOTYPE` block from `windows/CMakeLists.txt` | CMake has only supported targets |
| R1.5 | Rewrite the boundary contract: no file may include `mf_virtual_camera/` or `third_party/`; the plugin may include `../gpu_ring_reader.h` and `../gpu_frame_transport.h` | Contract passes and still fails on a bad include |
| R1.6 | Delete the unused file dump in `CameraStreamer.swift` (`saveEncodedStream`, `outputFile`, `openOutputFile`) | No `stream.h265` code path remains |
| R1.7 | Delete the placeholder `scripts/build_windows.sh` and `scripts/build_ios.sh` (D7); point the skill touch-point at `build_receiver_msys2.sh` | No doc names the deleted scripts |
| R1.8 | Update CLAUDE.md module map and invariants, ENGINEERING_RULES (R-ARCH-5/6/7, D1, D7) | Docs match the tree |

## R2 · `refactor/plain-comments`

| Step | Task | Done when |
|---|---|---|
| R2.1 | List every plan ID (`T5.4`, `G14`, `D2`, `R-ENG-…`) in product comments and `MARK`s, and every contract that greps one | Inventory in the branch description |
| R2.2 | Replace each ID in Swift comments with a plain description of what the code does | `grep` for task and gate IDs in `ios/` and `shared/` finds only pinned ones |
| R2.3 | Same for `windows/*.cpp`, `windows/*.h` and the OBS plugin | Same, for `windows/` |
| R2.4 | Comments only: no identifier, log string or behavior changes | `git diff` touches only comment lines |

Rule IDs stay in `docs/` and `tests/`, where they are the index into the rules.

## R3 · `refactor/split-modules`

| Step | Task | Done when |
|---|---|---|
| R3.1 | Move `OutputOrientation` and `StreamPreset` from `CameraStreamer.swift` into `ios/StreamPreset.swift`; add it to `project.pbxproj` in all four sections | Xcode build in CI is green |
| R3.2 | Repoint the source contracts that read those enums from `CameraStreamer.swift` | Contracts check the new file, same assertions |
| R3.3 | Move `ObsTcpEndpoint` and `ObsUdpRelay` from `receiver.cpp` into `windows/obs_output.h` (header-only, so the build lines stay the same) | Receiver link in CI is green |
| R3.4 | Repoint `obs_udp_relay_contract.sh`, `receiver_source_contract.sh` and the boundary contract to the new file | Contracts pass, same assertions |
| R3.5 | Update the CLAUDE.md module map and debts D2 and D8 | Docs match the tree |

## R4 · `refactor/optimize`

| Step | Task | Done when |
|---|---|---|
| R4.1 | Review the per-frame paths: `CameraStreamer.writeAnnexB`, `LengthPrefixedHEVC`, `StreamSender.send`, the receiver read, relay and STAT loop | Findings listed below |
| R4.2 | Apply only changes that cut a copy or an allocation per frame without changing output bytes | Golden and runtime tests pass unchanged |
| R4.3 | Record what was checked and left alone, and why | Section below filled in |

### R4 findings

Per-frame cost at 4K60 (about 83 KB per access unit at 40 Mbps, one IDR per second):

| Path | Finding | Action |
|---|---|---|
| `LengthPrefixedHEVC.convert` | Reserves the output once and appends each NAL straight from the source buffer; the contiguous-block case parses in place with no copy | None needed |
| `LengthPrefixedHEVC.containsIDR` | Stops at the first slice NAL; never walks the slice payload | None needed |
| `CameraStreamer.writeAnnexB`, IDR only | Each parameter set went through a temporary `Data` before being appended (3 extra allocations per IDR), and appending the IDR to a small buffer could reallocate it | Fixed: append straight from the format-description pointer, and reserve room for the IDR plus its parameter sets before the loop. Output bytes are unchanged |
| `CameraStreamer.writeAnnexB`, IDR only | Prepending VPS/SPS/PPS copies the IDR once (about once per second) | Left alone: removing it means changing the converter's API for well under 1 ms per second |
| `StreamSender.send` | Header + frame are joined into one `Data`: one copy of every frame (about 5 MB/s) | Left alone: one packet per send keeps framing and the send queue's byte accounting simple; the copy costs well under 1 ms per second |
| Receiver `read_exact` | Reads straight into the FFmpeg packet buffer | None needed |
| Receiver `av_new_packet` | One heap allocation per frame | Left alone: frame sizes vary up to the protocol limit, so a fixed-size pool would hold far more memory than it saves |
| `ObsUdpRelay::Write` | Reuses one output packet and takes a reference, not a copy; the SPS size is parsed only at join points | None needed |
| Receiver STAT and logging | One STAT line every 120 frames (2 s); no per-frame log lines | None needed |

## Validation for every branch

1. `sh scripts/check.sh` with MSYS2 `g++` on `PATH`: 0 FAIL, SKIPs listed.
2. `change-review` on the diff and `architecture-alignment` (after).
3. CI on the branch (`gh workflow run build.yml --ref <branch>`) before merging, because
   Swift, `xcodebuild` and the `receiver.exe` link run only there.

## Status tracker

| Step | Branch | Status |
|---|---|---|
| R1 | `refactor/remove-dead-code` | DONE locally: check.sh 33 pass / 0 fail / 10 skip; boundary contract fails on 5 seeded violations. CI green (run 47559443596). Merged `8250e6e` |
| R2 | `refactor/plain-comments` | DONE locally: 19 files, comment lines only; check.sh 33 pass / 0 fail / 10 skip. CI green (run 47559446301). Merged `9abc6e6` |
| R3 | `refactor/split-modules` | DONE locally: enums in `ios/StreamPreset.swift`; OBS output in `windows/obs_output.h`, `log_line` in `windows/receiver_log.h`; contracts repointed and fail on 8 seeded violations; `receiver.exe` links locally and e2e passes 15/15 scenarios (incl. 45 s soak); check.sh 33 pass / 0 fail / 10 skip. CI green incl. Swift and xcodebuild (run 47559449186). Merged `412c9b0` |
| R4 | `refactor/optimize` | DONE locally: one change (IDR parameter sets appended without temporary `Data`, buffer reserved once), output bytes unchanged; findings above; check.sh 33 pass / 0 fail / 10 skip. CI green incl. Swift and xcodebuild (run 47559452295). Merged `41ae5a2`. Open: stream from a real iPhone to confirm OBS recovers after a reconnect |
