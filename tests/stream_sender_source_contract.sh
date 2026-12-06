#!/usr/bin/env sh
set -eu

sender="$1"

grep -q 'connectionReady' "$sender"
# Sender diagnostics go through report() -> onStatus, which CameraStreamer logs
# with os.Logger: print() never reaches Console.app or `log stream` on a
# release build, and StreamSender imports only Foundation and Network (R-ARCH-3).
grep -q 'self?.onStatus?(message)' "$sender"
if grep -qE '(^|[^.A-Za-z_])print\(' "$sender"; then
  echo "StreamSender must report through onStatus, not print()" >&2
  exit 1
fi
grep -q 'stateUpdateHandler' "$sender"
grep -q 'PC connected' "$sender"
grep -q 'First video frame sent' "$sender"
grep -q 'guard listener == nil' "$sender"
# A newly accepted connection must replace and close the previous one.  The
# implementation deliberately calls through the stored connection so it never
# accidentally cancels the new `conn` passed by Network.framework.
grep -q 'connection?.cancel()' "$sender"
grep -q 'maxQueuedPackets = 8' "$sender"
grep -q 'pumpSend' "$sender"
grep -q 'onFrameRate' "$sender"
grep -q 'func stop()' "$sender"
grep -q 'desiredRunning' "$sender"
grep -q 'scheduleRestart' "$sender"
grep -q 'listenerRetryAttempt' "$sender"
grep -q 'NWPathMonitor' "$sender"
grep -q 'func restartListening' "$sender"
grep -q 'USB network path changed' "$sender"
# T1.3: media-only discontinuity keeps the PC connection.
grep -q 'func resetForDiscontinuity' "$sender"
reset_body=$(awk '
  /func resetForDiscontinuity/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
' "$sender")
printf '%s
' "$reset_body" | grep -q 'waitingForKeyFrame = true'
printf '%s
' "$reset_body" | grep -q 'pendingPackets.removeAll'
if printf '%s
' "$reset_body" | grep -q 'cancel()'; then
  echo "resetForDiscontinuity must not cancel the connection" >&2
  exit 1
fi
# T1.6: queue overflow drops to the next keyframe instead of streaming corrupt deltas.
grep -q 'onKeyFrameNeeded' "$sender"
overflow=$(awk '
  /guard self.pendingPackets.count < self.maxQueuedPackets else/ { in_g = 1 }
  in_g { print }
  in_g && /return/ { exit }
' "$sender")
printf '%s
' "$overflow" | grep -q 'waitingForKeyFrame = true'
# T1.4: a working listener is never rebuilt on a path change.
grep -q 'guard !listenerReady else' "$sender"
# T1.2: rebind must not wait on TIME_WAIT; retry fast and forever.
grep -q 'allowLocalEndpointReuse = true' "$sender"
grep -q 'noDelay = true' "$sender"
grep -q 'min(2.0, 0.25 \* pow(2.0' "$sender"

# A transient Network.framework wait is a transport discontinuity: stop frame
# admission, discard queued delta frames, and require a fresh random-access
# frame when the same connection becomes ready again.
waiting_handler=$(awk '
  /private func pauseForConnectionWaiting\(\)/ { in_handler = 1 }
  in_handler { print }
  in_handler && /^    }$/ { exit }
' "$sender")
printf '%s\n' "$waiting_handler" | grep -q 'connectionReady = false'
printf '%s\n' "$waiting_handler" | grep -q 'pendingPackets.removeAll'
printf '%s\n' "$waiting_handler" | grep -q 'waitingForKeyFrame = true'
printf '%s\n' "$waiting_handler" | grep -q 'sendGeneration &+= 1'
printf '%s\n' "$waiting_handler" | grep -q 'publishConnectionState(.waiting)'
grep -q 'case .waiting(let error):' "$sender"

# L1.1: an idle connected sender sends a keepalive after 250 ms of quiet. It
# is not a frame: it never enters the packet queue (so never counts against
# maxQueuedPackets), never opens the key-frame gate, and never counts as sent.
grep -q 'keepaliveIdleInterval: TimeInterval = 0.25' "$sender"
grep -q 'codec: StreamCodec.keepalive.rawValue' "$sender"
grep -q 'waitingForKeyFrame ? .reconfiguring : .idle' "$sender"
keepalive_body=$(awk '
  /private func sendKeepaliveIfQuiet\(\)/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
' "$sender")
printf '%s\n' "$keepalive_body" | grep -q 'guard let conn = connection, connectionReady, !sendInFlight, !keepaliveInFlight,'
printf '%s\n' "$keepalive_body" | grep -q 'pendingPackets.isEmpty else { return }'
if printf '%s\n' "$keepalive_body" | grep -qE 'pendingPackets.append|sentFrameCount|waitingForKeyFrame = '; then
  echo "a keepalive must not be queued, counted as a frame, or touch the key-frame gate" >&2
  exit 1
fi
grep -q 'self?.stopKeepaliveTimer()' "$sender"
grep -q 'self.pauseForConnectionWaiting()' "$sender"

# A completion submitted before the wait must not publish sending health or
# advance counters after recovery. The generation check fences it out while
# allowing the one physical Network.framework send to finish in order.
grep -q 'let generation = sendGeneration' "$sender"
grep -q 'guard generation == self.sendGeneration else' "$sender"
grep -q 'guard connectionReady, !sendInFlight' "$sender"

# Once `.waiting` invalidates a send generation, its delayed completion is
# stale even if Network.framework attaches an error. Fence it before the
# current-generation failure path, otherwise recovery can cancel a healthy
# connection instead of draining the queued fresh IDR.
awk '
  /private func pumpSend\(connection: NWConnection\)/ { in_pump = 1 }
  in_pump && /self\.sendInFlight = false/ && !reset_line { reset_line = NR }
  in_pump && /guard generation == self\.sendGeneration else/ && !generation_line { generation_line = NR }
  in_pump && /if let error/ && !error_line { error_line = NR }
  END {
    exit !(reset_line && generation_line && error_line &&
           reset_line < generation_line && generation_line < error_line)
  }
' "$sender"

# T2.2: queue latency is measured from enqueue time to send completion.
grep -q 'enqueuedAt' "$sender"
grep -q 'var onQueueLatency' "$sender"
grep -q 'windowMaxQueueLatencyMs' "$sender"

# Review fix: the queue-latency window belongs to one connection. Every place
# that restarts the per-connection frame counters must also clear it.
awk '
  /self\.sentFrameCount = 0/ { pending = 4; need++; next }
  pending > 0 && /windowMaxQueueLatencyMs = 0/ { pending = 0; ok++; next }
  pending > 0 { pending-- }
  END { exit !(need >= 2 && ok == need) }
' "$sender"
# T5.0: NWError causes are reported with their POSIX code.
grep -q 'private static func describe(_ error: NWError)' "$sender"
if grep -q 'error.localizedDescription' "$sender"; then
  echo "StreamSender must report NWError via describe(_:)" >&2
  exit 1
fi
# T5.0: a connection that reaches .failed is cancelled so it is never leaked.
failed_case=$(awk '/case \.failed\(let error\):/ { n++ } n == 2 { print } n == 2 && /case \.cancelled:/ { exit }' "$sender")
printf '%s\n' "$failed_case" | grep -q 'conn\.cancel()'

# T3.1 (G7 option A): Wi-Fi streaming is opt-in and off by default. Unless the
# switch is on, the listener refuses Wi-Fi and cellular; USB still reaches it.
grep -q 'func setWiFiEnabled' "$sender"
# T3.3: Bonjour advertisement only while Wi-Fi mode is on; the plist declares the type.
grep -Fq 'static let bonjourType = "_ipcamstream._tcp"' "$sender"
# Review fix (was name: nil): the default instance name is the device name, which
# usually holds a curly apostrophe that the receiver's ASCII validator rejects.
grep -Fq 'static let bonjourName = "iPhoneCameraStream"' "$sender"
grep -Fq 'newListener.service = NWListener.Service(name: StreamSender.bonjourName, type: StreamSender.bonjourType)' "$sender"
awk '/if wifiEnabled \{/ { armed = 1; next } armed && /NWListener\.Service/ { found = 1 } armed && /\}/ { exit } END { exit !found }' "$sender"
grep -Fq '<string>_ipcamstream._tcp</string>' "$(dirname "$sender")/Info.plist"
grep -Fq 'private var wifiEnabled = false' "$sender"
grep -Fq 'if !wifiEnabled { params.prohibitedInterfaceTypes = [.wifi, .cellular] }' "$sender"
grep -Fq 'params.serviceClass = .interactiveVideo' "$sender"
grep -q 'var onWiFiAddress' "$sender"
# Review fix: the Wi-Fi switch rebuilds only the listener, so a USB connection
# keeps streaming (behavior covered by C10 in stream_sender_test.swift).
wifi_body=$(tr -d '\r' < "$sender" | awk '
  /func setWiFiEnabled\(/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
printf '%s\n' "$wifi_body" | grep -q 'rebuildListener'
if printf '%s\n' "$wifi_body" | grep -q 'restartListening'; then
  echo "setWiFiEnabled must not drop a USB connection through restartListening" >&2
  exit 1
fi
# Review fix: the Wi-Fi address comes from the path monitor's Wi-Fi interface.
if grep -q '"en0"' "$sender"; then
  echo "StreamSender must not hardcode the Wi-Fi interface name" >&2
  exit 1
fi
# Review fix: link windows carry their own drops and queue wait (C11), and
# drop-triggered IDR requests are throttled.
grep -q 'var drops: UInt64' "$sender"
grep -q 'var maxQueueMs: Double' "$sender"
grep -q 'keyFrameRequestInterval: TimeInterval = 0.5' "$sender"
# T5.4: the sender reports whether the PC connected over Wi-Fi.
grep -q 'onClientTransport' "$sender"
# T5.8: link stats come from the transport counters, once per 2 s, from one
# timer that stop() cancels. Names are the real NWConnection.DataTransferReport
# properties (the plan had retransmittedTransportByteCount spelled differently).
grep -q 'startDataTransferReport' "$sender"
grep -q 'retransmittedTransportByteCount' "$sender"
grep -q 'var onLinkStats' "$sender"
grep -q 'DispatchSource.makeTimerSource' "$sender"
grep -Fq 'linkStatsInterval: TimeInterval = 2' "$sender"
stop_body=$(tr -d '\r' < "$sender" | awk '
  /func stop\(\)/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
printf '%s\n' "$stop_body" | grep -q 'stopLinkTimer'
# L2.2 (LS-8): a receive loop on the PC socket notices a PC close at once.
grep -q 'self.watchForPeerClose(conn)' "$sender"
grep -q 'conn.receive(minimumIncompleteLength: 1, maximumLength: 64)' "$sender"
grep -q 'noteDisconnect("PC closed the connection")' "$sender"
# Completions of a replaced connection are ignored (L2.2.c).
awk '/private func receiveUntilClosed\(/ { f = 1 } f && /self\.connection === conn/ { ok = 1; exit } END { exit !ok }' "$sender"
