#!/usr/bin/env sh
set -eu
# A bare "! grep" never fails under set -e (POSIX); forbid() does.
forbid() { if grep "$@"; then echo "forbidden pattern present: $*" >&2; exit 1; fi; }

receiver="$1"
# The OBS output classes and the log helper live beside receiver.cpp.
obs_output="$(dirname "$receiver")/obs_output.h"
receiver_log="$(dirname "$receiver")/receiver_log.h"

# The receiver must be a durable USB-network bridge, not a console program
# that exits before the user opens the iPhone app.
grep -q 'WSAStartup' "$receiver"
# T1.9: a click in the console must not freeze the relay.
grep -q 'ENABLE_QUICK_EDIT_MODE' "$receiver"
grep -q 'discover_iphone_usb_host' "$receiver"
grep -q 'bind_iphone_usb_interface' "$receiver"
grep -q 'IPHONE_CAMERA_HOST' "$receiver"
grep -q 'connect_tcp' "$receiver"
grep -q 'USB network' "$receiver"
grep -q 'select_d3d11_format' "$receiver"
grep -q 'AV_PIX_FMT_D3D11' "$receiver"
grep -q 'verified GPU decode' "$receiver"
grep -q 'WSAEWOULDBLOCK' "$receiver"
forbid -q 'SO_RCVTIMEO' "$receiver" "$obs_output" "$receiver_log"
grep -q 'select(0' "$receiver"
grep -q 'waiting for first HEVC frame' "$receiver"
grep -q 'first HEVC packet' "$receiver"
grep -q 'sourcePTS' "$receiver"
# Long streams: STAT rates are per window (not session averages), and Windows
# must not sleep while a phone session is active.
grep -q 'windowIntervals / windowSeconds' "$receiver"
grep -q 'SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)' "$receiver"
grep -q 'sourceGapFrames' "$receiver"
# Gaps follow the learned 60/30 fps cadence, not a fixed 60 fps frame.
grep -q 'sourceGapFrames.OnTimestamp(h.timestamp_us)' "$receiver"
grep -q 'sourceGapFrames.GapFrames()' "$receiver"
grep -q 'av_new_packet' "$receiver"
grep -q 'AV_INPUT_BUFFER_PADDING_SIZE' "$receiver"
grep -q 'drain_decoder' "$receiver"
grep -q 'for (;;)' "$receiver"
grep -q 'static SOCKET connect_tcp' "$receiver"
grep -q 'loopbackForward' "$receiver"
grep -q 'FIONBIO' "$receiver"
grep -q 'SO_ERROR' "$receiver"
grep -q 'kConnectTimeoutMs' "$receiver"
grep -q 'static SOCKET connect_to_device' "$receiver"
grep -q 'CONNECTION_TYPE_USB' "$receiver"
grep -q 'usbmuxd_device_list_free' "$receiver"
grep -q 'static bool read_exact(SOCKET fd' "$receiver"
grep -q 'fd = connect_to_device(target.c_str(), overNetwork);' "$receiver"
grep -q -- '--obs-udp' "$receiver"
grep -q -- '--gpu-ring' "$receiver"
grep -q 'bool obsUdpRelay = true' "$receiver"
grep -q 'avformat_alloc_output_context2' "$obs_output"
grep -q 'av_interleaved_write_frame' "$obs_output"
# G5: relay timeline follows PC arrival time
grep -q 'ArrivalTimestampClock' "$obs_output"
grep -q 'arrival_clock_.Stamp(arrivalUs)' "$obs_output"
grep -q 'relay->Write(\*packet, arrivalUs, accessUnit)' "$receiver"
grep -q 'std::max(candidatePts, last_mux_pts_ + 1)' "$obs_output"
forbid -q 'timestampUs - first_timestamp_us_' "$receiver" "$obs_output" "$receiver_log"
grep -q 'muxer_time_base_ = stream_->time_base' "$obs_output"
grep -q 'relayWriteFailures' "$receiver"
forbid -q 'if (obsUdpRelay && !relay.Write' "$receiver" "$obs_output" "$receiver_log"
grep -q 'ReportWriteFailure' "$obs_output"
grep -q 'std::chrono::seconds(5)' "$obs_output"
forbid -q 'return status >= 0 || Report("av_interleaved_write_frame", status)' "$receiver" "$obs_output" "$receiver_log"
grep -q -- '--host' "$receiver"
grep -q 'requireUsbInterface' "$receiver"
grep -q 'direct TCP' "$receiver"
sh "$(dirname "$0")/obs_udp_relay_contract.sh" "$receiver"

# T2.1: arrival-timing stats and gate drops counted apart from write failures.
grep -q '#include "stream_timing.h"' "$receiver"
# T3.3: Wi-Fi discovery uses the Windows DNS-SD API; the pure validators gate what we connect to.
grep -q '#include "wifi_discovery.h"' "$receiver"
grep -q 'DnsServiceBrowse(' "$receiver"
grep -q 'DnsServiceResolve(' "$receiver"
grep -q '"--wifi"' "$receiver"
grep -q 'wifi_discovery::IsServiceInstanceName' "$receiver"
grep -q 'wifi_discovery::FormatEndpoint' "$receiver"
grep -q 'if (directHost != nullptr) wifiDiscover = false;' "$receiver"
# Default mode: USB first, Wi-Fi discovery only when no USB iPhone answers.
grep -q '"--usb-only"' "$receiver"
grep -q 'const bool autoWifiFallback = !directTcp && !wifiDiscover && !usbOnly;' "$receiver"
# transport_failover.h decides the next transport; a resolved Wi-Fi address is
# kept ready while USB streams, so the switch does not start with a search.
grep -q '#include "transport_failover.h"' "$receiver"
grep -q 'failover.Next(nowMs(), standby && !standby->Host().empty())' "$receiver"
grep -q 'failover.OnSessionEnded(transport, nowMs(), session.frames, session.stalled);' "$receiver"
grep -q 'if (autoWifiFallback) standby.emplace();' "$receiver"
# The default mode never searches the network on the connect loop: a search
# takes seconds in which USB could be back. --wifi (no standby) still does.
grep -q 'if (fd == INVALID_SOCKET) standby->RefreshNow();' "$receiver"
grep -q '!refreshNow_.exchange(false)' "$receiver"
awk '
  /if \(wifiAttempt && standby\) \{/ { in_auto = 1 }
  in_auto && /\} else \{/ { ended = 1; exit }
  in_auto && /discover_iphone_wifi_host/ { exit }
  END { exit !ended }
' "$receiver"
grep -q '} else if (autoWifiFallback && !failover.OnAttemptFailed(transport)) {' "$receiver"
grep -q '(autoWifiFallback && transport == transport_failover::Transport::WiFi)' "$receiver"
grep -q 'start_crash_report_fetch(target, overNetwork);' "$receiver"
grep -q 'timing.BeginSession()' "$receiver"
grep -q 'timing.OnFrame(h.timestamp_us, arrivalUs)' "$receiver"
grep -q 'timing.ResetWindow()' "$receiver"
grep -q 'relayGateDrop=%llu' "$receiver"
grep -q 'extraDelayMs=%.1f maxExtraMs=%.1f maxGapMs=%.1f burst=%u skewMs=%.1f' "$receiver"
grep -q 'enum class RelayWriteResult' "$obs_output"
grep -q 'RelayWriteResult::GateDrop' "$receiver"

# Review fixes (fix/review-findings).
# No disk I/O on the video path (R-ENG-PERF): the dead stream dump is gone. The
# only file the receiver writes is the T6.1 crash report, once per session on
# its own thread: exactly one open, inside fetch_crash_report, nowhere else.
forbid -q 'kSaveReceivedStream' "$receiver" "$obs_output" "$receiver_log"
forbid -q 'received.h265' "$receiver" "$obs_output" "$receiver_log"
outside_crash_fetch=$(awk '/^static void fetch_crash_report\(/{skip=1} !skip{print} skip && /^}/{skip=0}' "$receiver")
if printf '%s\n' "$outside_crash_fetch" | grep -q 'fopen\|CreateFile\|ofstream'; then
  echo "receiver.cpp opens a file outside fetch_crash_report (R-ENG-PERF)" >&2
  exit 1
fi
[ "$(grep -c 'fopen(' "$receiver")" -eq 1 ] || {
  echo "receiver.cpp must open exactly one file (the crash report)" >&2
  exit 1
}
# The extracted receiver headers open no files at all.
forbid -q 'fopen\|CreateFile\|ofstream' "$obs_output" "$receiver_log"
# An idle phone must not be mistaken for a dead one: the wait for the next
# header has its own, longer limit than the wait for the rest of a packet.
grep -q 'kHeaderIdleTimeoutMs = 15' "$receiver"
grep -q 'kPayloadTimeoutMs = 5' "$receiver"
# With a standby transport (default mode only) a silent link ends sooner, so a
# dead USB link cannot hold the video for 15 s.
grep -q 'kFailoverFirstFrameTimeoutMs = 4' "$receiver"
grep -q 'kFailoverStallTimeoutMs = 2' "$receiver"
grep -q 'const long headerTimeoutMs = !failover ? kHeaderIdleTimeoutMs' "$receiver"
grep -q 'const long payloadTimeoutMs = failover ? kFailoverStallTimeoutMs : kPayloadTimeoutMs;' "$receiver"
# L0.3: a read ends after its timeout without a byte, not after that much time
# in all, so a large keyframe that keeps arriving is not a stalled link. The
# header wait keeps a fixed limit (idle == cap); a payload is capped at 10 s.
grep -q '#include "read_deadline.h"' "$receiver"
grep -q 'read_deadline::ReadDeadline deadline, bool\* timedOut = nullptr' "$receiver"
grep -q 'deadline.OnProgress(steady_now_ms());' "$receiver"
grep -q 'kPayloadCapMs = 10' "$receiver"
grep -q 'read_exact(fd, hdr.data(), STREAM_HEADER_SIZE, "stream header",' "$receiver"
grep -q 'read_deadline_ms(headerTimeoutMs, headerTimeoutMs), &result.stalled)' "$receiver"
grep -q 'read_exact(fd, packet->data, h.frame_size, "video frame",' "$receiver"
grep -q 'read_deadline_ms(payloadTimeoutMs, kPayloadCapMs), &result.stalled)' "$receiver"
# The GPU ring must come back after a reconnect while OBS holds the mapping.
publisher="$(dirname "$receiver")/gpu_frame_publisher.cpp"
grep -q 'OpenOrCreateControlMapping' "$publisher"
forbid -q 'CreateFileMappingW' "$publisher"
# LS-1: the GPU ring follows the stream size; a size change sets it up again.
grep -q 'case gpu_ring::PublishGate::Step::Recreate:' "$publisher"
grep -q 'gpu_ring::IsRingSize(frame->width, frame->height)' "$publisher"
forbid -q 'frame->width != 3840' "$publisher"
# The wire accepts H264 in the header, but this receiver only relays HEVC.
grep -q 'h.codec != STREAM_CODEC_HEVC' "$receiver"
grep -q 'unsupported stream codec' "$receiver"
# A keepalive (L1.1) is not a frame: its one reason byte is read into a stack
# byte before any packet is allocated, and it is counted, never relayed,
# decoded, timed or offered to the join gate.
grep -q 'if (stream_header_is_keepalive(&h)) {' "$receiver"
grep -q 'read_exact(fd, &keepaliveReason, STREAM_KEEPALIVE_SIZE, "keepalive",' "$receiver"
grep -q 'read_deadline_ms(payloadTimeoutMs, payloadTimeoutMs), &result.stalled)) break;' "$receiver"
grep -q 'keepalive=%llu' "$receiver"
awk '/if \(stream_header_is_keepalive\(&h\)\) \{/ { seen = 1 } /av_new_packet\(packet,/ { exit !seen }' "$receiver"
awk '/if \(stream_header_is_keepalive\(&h\)\) \{/ { seen = 1 } /h.codec != STREAM_CODEC_HEVC/ { exit !seen }' "$receiver"
# Ctrl+C / console close request a clean stop so the relay writes its trailer
# and closes before WSACleanup. Waits are sliced so a stop is noticed quickly.
grep -q '#include <atomic>' "$receiver"
grep -q 'std::atomic<bool> g_stopRequested' "$receiver"
grep -q 'SetConsoleCtrlHandler' "$receiver"
grep -q 'g_stopRequested.load()' "$receiver"
grep -q 'kWaitSliceMs' "$receiver"
grep -q 'while (!g_stopRequested.load())' "$receiver"
# T5.5: the relay announces the size from the SPS, not a fixed 4K.
grep -q 'HevcAccessUnitDimensions' "$obs_output"
if grep -q 'codecpar->width = 3840' "$receiver" "$obs_output"; then echo "relay must use the SPS size" >&2; exit 1; fi
# A dead Apple USB service must not hold the switch to Wi-Fi for about 5 s.
grep -q 'usbmuxd_answers() ? usbmuxd_get_device_list' "$receiver"
# L0.2: one receiver per PC. A second receiver.exe exits before it opens any
# socket, instead of competing with the first for the phone and the OBS port.
grep -q 'CreateMutexW(nullptr, FALSE, L"Local\\\\IPhoneCameraStream\.Receiver")' "$receiver"
grep -q 'another receiver.exe is already running; close it first' "$receiver"
awk '/ERROR_ALREADY_EXISTS/ { seen = 1 } /WSAStartup\(MAKEWORD/ { exit !seen }' "$receiver"
# A receiver started as administrator makes a mutex a normal-user process may
# not open: CreateMutexW then returns NULL with ERROR_ACCESS_DENIED, which also
# means another receiver is running.
grep -q 'singleInstance == nullptr && mutexError == ERROR_ACCESS_DENIED' "$receiver"
# L2.5 (LS-11): the Wi-Fi standby looks the phone up every 10 s (one mDNS
# query, no connect), so a new DHCP address is known before a failover.
grep -q 'static constexpr int kRefreshMs = 10'"'"'000;' "$receiver"
# L2.5.b: when the standby address did not answer, the lookup runs again and,
# as soon as it returns a different address, Wi-Fi gets one extra try (bounded:
# the extra try never arms another).
grep -q 'std::string staleStandbyHost;' "$receiver"
grep -q 'const bool retryFreshStandby = !staleStandbyHost.empty() && !standbyHost.empty() && standbyHost != staleStandbyHost;' "$receiver"
grep -q 'if (fd == INVALID_SOCKET && !retryFreshStandby && !target.empty()) staleStandbyHost = target;' "$receiver"
