#!/usr/bin/env sh
# T6.1: the crash-report side channel stays small, off the video path, and gated
# like the stream. Usage: crash_report_source_contract.sh SERVICE STREAMER RECEIVER
set -eu

service="$1"
streamer="$2"
receiver="$3"
# The OBS output classes and the log helper live beside receiver.cpp.
obs_output="$(dirname "$receiver")/obs_output.h"
receiver_log="$(dirname "$receiver")/receiver_log.h"

# Capture: Apple's MetricKit crash diagnostics, delivered on the next launch.
grep -q 'MXMetricManagerSubscriber' "$service"
grep -q 'MXMetricManager.shared.add(self)' "$service"
grep -q 'crashDiagnostics' "$service"

# D4: same USB-only default as the stream, and the port is distinct from 12345.
grep -Fq 'if !wifiEnabled { params.prohibitedInterfaceTypes = [.wifi, .cellular] }' "$service"
grep -Fq 'CrashReportFraming.port' "$service"
if grep -q '12345' "$service"; then echo "crash report service must not use the stream port" >&2; exit 1; fi

# The listener exists only while a report is waiting, and the phone deletes its
# copy only after the PC acknowledges, and only if it is still the delivered
# report (a newer one saved during delivery must survive the older ack).
grep -Fq 'store.pending != nil' "$service"
grep -Fq 'data?.first == CrashReportFraming.ack' "$service"
grep -Fq 'self.store.clear(matching: payload)' "$service"
if grep -Fq 'self.store.clear()' "$service"; then
  echo "crash report service must clear only the delivered report" >&2
  exit 1
fi

# Never part of the video path: no frame, encoder or packet-framing code.
for forbidden in StreamHeader AVCapture VTCompressionSession sampleBuffer; do
  if grep -q "$forbidden" "$service"; then
    echo "crash report service must not reference $forbidden" >&2
    exit 1
  fi
done

# Status goes to CameraStreamer (os.Logger + status line); print() never reaches
# a release build's log.
if grep -qE '(^|[^.A-Za-z_])print\(' "$service"; then
  echo "crash report service must report through onStatus, not print()" >&2
  exit 1
fi

# CameraStreamer owns it and passes the Wi-Fi choice on, before and after start.
grep -Fq 'private let crashReports = CrashReportService()' "$streamer"
grep -Fq 'crashReports.onStatus = {' "$streamer"
grep -Fq 'crashReports.setWiFiEnabled(Self.isWiFiEnabledStored)' "$streamer"
grep -Fq 'crashReports.start()' "$streamer"
grep -Fq 'crashReports.setWiFiEnabled(enabled)' "$streamer"
grep -Fq 'self.crashReports.stop()' "$streamer"

# Receiver: validate the header before allocating, ack only after the file is
# saved, and fetch on its own thread so streaming is never delayed.
grep -q '#include "crash_report.h"' "$receiver"
grep -q 'crash_report::ParseHeader' "$receiver"
grep -q 'std::vector<uint8_t> payload(\*length)' "$receiver"
grep -q 'crash_report::kAck' "$receiver"
grep -q 'std::thread(fetch_crash_report' "$receiver"
grep -q 'start_crash_report_fetch(target' "$receiver"

# The report folder sits next to receiver.exe, whose path may hold non-ASCII
# characters: wide-character file APIs only, never their ANSI forms.
grep -Fq 'GetModuleFileNameW(' "$receiver"
grep -Fq 'CreateDirectoryW(' "$receiver"
grep -Fq '_wfopen(' "$receiver"
if grep -qE 'GetModuleFileNameA\(|CreateDirectoryA\(|std::fopen\(' "$receiver" "$obs_output" "$receiver_log"; then
  echo "receiver.cpp must save crash reports through wide-character paths" >&2
  exit 1
fi

# The fetch thread logs while the main thread does: every line must be one write
# (log_line), or redirected logs interleave byte by byte and garble both lines.
grep -Fq '_write(_fileno(stream), line' "$receiver_log"
if grep -qE '(^|[^a-z_:])f?printf\(' "$receiver" "$obs_output" "$receiver_log"; then
  echo "receiver.cpp must log through log_line, not printf/fprintf" >&2
  exit 1
fi
