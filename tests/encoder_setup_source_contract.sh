#!/usr/bin/env sh
set -eu
# A bare "! grep" never fails under set -e (POSIX); forbid() does.
forbid() { if grep "$@"; then echo "forbidden pattern present: $*" >&2; exit 1; fi; }

source="$1"
# The quality presets live beside the streamer.
presets="$(dirname "$source")/StreamPreset.swift"

grep -q 'CVPixelBufferGetWidth' "$source"
grep -q 'VTCompressionSessionPrepareToEncodeFrames' "$source"
grep -q 'kVTInvalidSessionErr' "$source"
grep -q 'resumeAfterForeground' "$source"
grep -q 'AVCaptureSessionRuntimeError' "$source"
grep -q 'AVCaptureSessionDidStopRunning' "$source"
grep -q 'mediaServicesWereReset' "$source"
grep -q 'SENSOR %.1f' "$source"
grep -q 'HEVC %.1f' "$source"
grep -q 'USB %.1f fps' "$source"
grep -q 'didDrop sampleBuffer' "$source"
grep -q 'alwaysDiscardsLateVideoFrames = true' "$source"
grep -q 'session.sessionPreset = .inputPriority' "$source"
grep -q 'refreshActiveFormatTelemetry(device)' "$source"
grep -q 'private let sessionQueue' "$source"
# T5.4: the format helper is generic over the preset.
grep -q 'private func applyFormat' "$source"
grep -q 'private func recoverSession' "$source"
grep -q 'private func scheduleRecovery' "$source"
grep -q 'private func scheduleRecoveryOnSessionQueue' "$source"
grep -q 'recoveryScheduled' "$source"
grep -q 'recoveryAttempt' "$source"
grep -q 'appIsActive' "$source"
grep -q 'handleSessionStopped' "$source"
# Review fix (replaces "grep sender.restartListening"): since T5.5 the receiver
# follows a new SPS size, so an orientation change is a media discontinuity
# like a preset change (P1). It keeps the PC connection and waits for an IDR.
set_orientation_body=$(tr -d '\r' < "$source" | awk '
  /func setOutputOrientation\(/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
printf '%s\n' "$set_orientation_body" | grep -q 'invalidateEncoder(reason: nil)'
printf '%s\n' "$set_orientation_body" | grep -q 'resetForDiscontinuity'
if printf '%s\n' "$set_orientation_body" | grep -q 'restartListening'; then
  echo "setOutputOrientation must not restart the listener" >&2
  exit 1
fi
# T1.5: a healthy session is not rebuilt on foreground resume.
grep -q 'session.isInterrupted' "$source"
# T1.3: camera recovery keeps the PC connection.
recover_body=$(awk '
  /private func recoverSession\(reason:/ { in_r = 1 }
  /private func scheduleRecovery\(reason:/ { in_r = 0 }
  in_r { print }
' "$source")
printf '%s
' "$recover_body" | grep -q 'resetForDiscontinuity'
if printf '%s
' "$recover_body" | grep -q 'restartListening'; then
  echo "recoverSession must not restartListening" >&2
  exit 1
fi
grep -q 'Encoder recovery' "$source"
grep -q 'HEVC encoder setup recovery' "$source"
# VideoToolbox may report an asynchronous output failure after EncodeFrame
# itself succeeded. That callback must not fail silently or invalidate the
# session from VideoToolbox's callback thread.
forbid -q 'guard let sb = sampleBuffer, status == noErr else { return }' "$source"
grep -q 'handleEncoderOutputFailure' "$source"
grep -q 'CAMERA encoder error • recovering' "$source"
grep -q 'Encoder callback recovery' "$source"
# A nil sample carrying VideoToolbox's documented frameDropped flag is normal
# pressure telemetry, not proof that the encoder session is broken.
grep -q 'if status == noErr,' "$source"
grep -q 'guard status == noErr, let sb = sampleBuffer else' "$source"
grep -q 'infoFlags.contains(.frameDropped)' "$source"
grep -q 'recordEncoderDrop' "$source"
grep -q 'encoderDropCount' "$source"
grep -q 'HEVC %llu' "$source"
awk '
  /outputCallback:/ { in_callback = 1 }
  in_callback && /infoFlags\.contains\(\.frameDropped\)/ { dropped_line = NR }
  in_callback && /handleEncoderOutputFailure/ { failure_line = NR }
  in_callback && /refcon: refcon/ {
    exit !(dropped_line && failure_line && dropped_line < failure_line)
  }
' "$source"
# The callback synchronously claims and quarantines one failed generation. A
# burst of delayed callbacks can therefore neither emit frames nor enqueue
# duplicate recoveries while VideoToolbox invalidation stays off its thread.
grep -q 'claimEncoderOutputFailure' "$source"
awk '
  /private func claimEncoderOutputFailure/ { in_claim = 1 }
  in_claim && /encoderStateLock\.lock\(\)/ { lock_line = NR }
  in_claim && /encoderGeneration == generation/ { generation_line = NR }
  in_claim && /encoder = nil/ { quarantine_line = NR }
  in_claim && /encoderGeneration &\+= 1/ { advance_line = NR }
  in_claim && /encoderSetupFailed = true/ { failed_line = NR }
  /private func handleEncoderOutputFailure/ {
    exit !(lock_line && generation_line && quarantine_line && advance_line && failed_line &&
           lock_line < generation_line && generation_line < quarantine_line &&
           quarantine_line < advance_line && advance_line < failed_line)
  }
' "$source"
awk '
  /private func handleEncoderOutputFailure/ { in_handler = 1 }
  in_handler && /claimEncoderOutputFailure\(generation:/ { claim_line = NR }
  in_handler && /sessionQueue\.async/ { async_line = NR }
  in_handler && /VTCompressionSessionInvalidate\(failedEncoder\)/ { invalidate_line = NR }
  in_handler && /scheduleRecoveryOnSessionQueue/ { recovery_line = NR }
  /private func isEncoderSetupFailed/ {
    exit !(claim_line && async_line && invalidate_line && recovery_line &&
           claim_line < async_line && async_line < invalidate_line &&
           invalidate_line < recovery_line)
  }
' "$source"
# Backoff resets only after the first successful output of a generation. It
# must not reset merely because recoverSession restarted capture, and the
# per-generation marker prevents dispatching one reset block per 60fps frame.
grep -q 'markEncoderOutputSuccessful' "$source"
grep -q 'recoveryBackoffResetGeneration' "$source"
awk '
  /private func recoverSession\(reason:/ { in_recover = 1 }
  in_recover && /recoveryAttempt = 0/ { premature_reset = 1 }
  /private func scheduleRecovery\(reason:/ { exit premature_reset ? 1 : 0 }
' "$source"
awk '
  /private func markEncoderOutputSuccessful/ { in_success = 1 }
  in_success && /encoderStateLock\.lock\(\)/ { lock_line = NR }
  in_success && /recoveryBackoffResetGeneration != generation/ { once_line = NR }
  in_success && /guard shouldResetBackoff else/ { guard_line = NR }
  in_success && /sessionQueue\.async/ { async_line = NR }
  in_success && /isCurrentEncoderGeneration\(generation\)/ { current_line = NR }
  in_success && /recoveryAttempt = 0/ { reset_line = NR }
  /private func claimEncoderOutputFailure/ {
    exit !(lock_line && once_line && guard_line && async_line && current_line && reset_line &&
           lock_line < once_line && once_line < guard_line && guard_line < async_line &&
           async_line < current_line && current_line < reset_line)
  }
' "$source"
grep -q 'automaticallyAdjustsVideoHDREnabled = false' "$source"
grep -q 'isVideoHDREnabled = false' "$source"
# T5.4: renamed from matching4K60Formats.
grep -q 'let matchingFormats = device.formats.filter' "$source"
grep -q 'matchingFormats.first(where:' "$source"
grep -q 'kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange' "$source"
auto_hdr_line=$(grep -n 'automaticallyAdjustsVideoHDREnabled = false' "$source" | head -n1 | cut -d: -f1)
format_line=$(grep -n 'device.activeFormat = format' "$source" | head -n1 | cut -d: -f1)
hdr_line=$(grep -n 'device.isVideoHDREnabled = false' "$source" | head -n1 | cut -d: -f1)
[ "$auto_hdr_line" -lt "$format_line" ]
[ "$format_line" -lt "$hdr_line" ]
# T5.4: the rate comes from the preset and transport; 4K over USB keeps the
# previous 40 Mbps average and 10 MB/s limit.
grep -q 'AverageBitRate, value: NSNumber(value: target)' "$source"
grep -q 'case .p2160: return (usb: 40_000_000, wifi: 25_000_000)' "$presets"
grep -q '\[NSNumber(value: target / 4), NSNumber(value: 1)\] as CFArray' "$source"
# T5.4: the other G8 prime rates and the 60 fps presets.
grep -q 'case .p720: return (usb: 10_000_000, wifi: 8_000_000)' "$presets"
grep -q 'case .p1080: return (usb: 20_000_000, wifi: 15_000_000)' "$presets"
# G11: every preset is 60 fps except Cinematic, which is 30 fps (Apple's limit).
grep -q 'var frameRate: Int { isCinematic ? 30 : 60 }' "$presets"
grep -q 'var isCinematic: Bool { self == .cinematic1080 || self == .cinematic2160 }' "$presets"
# T5.9: Cinematic is applied on the camera input, on the Dual Wide camera only,
# and the quality advisor never steps into or out of a Cinematic preset.
grep -q 'isCinematicVideoCaptureEnabled' "$source"
grep -q 'preset.isCinematic ? .builtInDualWideCamera : .builtInWideAngleCamera' "$source"
grep -q 'static let ladder: \[StreamPreset\] = \[.p720, .p1080, .p2160\]' "$presets"
grep -q 'StreamPreset.ladder.firstIndex(of: preset)' "$source"
# T5.4: switching presets keeps the PC connection: setPreset never rebinds
# the listener and always asks for a new join point.
set_preset_body=$(tr -d '\r' < "$source" | awk '
  /func setPreset\(/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
printf '%s\n' "$set_preset_body" | grep -q 'applyFormat(preset, to: device)'
printf '%s\n' "$set_preset_body" | grep -q 'resetForDiscontinuity'
if printf '%s\n' "$set_preset_body" | grep -q 'restartListening'; then
  echo "setPreset must not restart the listener" >&2
  exit 1
fi
# L1.3 (LS-10): one encoder per switch. On the success path the encoder is
# invalidated and the sender waits for a join point before the new format is
# committed, so no frame of the new size meets the old encoder. The failure
# path (after the commit, inside "guard applied") keeps its order.
switch_order_ok() {
  printf '%s\n' "$1" | awk -v first="$2" '
    index($0, first) && !seen_first { seen_first = 1 }
    seen_first && /invalidateEncoder\(reason: nil\)/ && !commit { inval = 1 }
    seen_first && /resetForDiscontinuity\(/ && !commit { reset = 1 }
    seen_first && /self\.session\.commitConfiguration\(\)/ { commit = 1 }
    /guard applied else/ { in_guard = 1 }
    in_guard && /^            }$/ { in_guard = 0; next }
    commit && !in_guard && /invalidateEncoder\(|resetForDiscontinuity\(/ { late = 1 }
    END { exit !(inval && reset && commit && !late) }
  '
}
switch_order_ok "$set_preset_body" 'if applied {' || {
  echo "setPreset must invalidate the encoder and reset the sender before commitConfiguration" >&2
  exit 1
}
set_orientation_body=$(tr -d '\r' < "$source" | awk '
  /func setOutputOrientation\(/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
switch_order_ok "$set_orientation_body" 'let applied = self.applyOutputOrientation' || {
  echo "setOutputOrientation must invalidate the encoder and reset the sender before commitConfiguration" >&2
  exit 1
}
# T5.4: the bit rate follows the transport the PC connected over.
grep -q 'sender.onClientTransport' "$source"
grep -q 'DataRateLimits, value: rateLimit' "$source"
# G3: 1 s keyframe interval halves recovery/OBS join time
grep -q 'MaxKeyFrameInterval, value: NSNumber(value: 60)' "$source"
grep -q 'MaxKeyFrameIntervalDuration, value: NSNumber(value: 1)' "$source"
grep -q 'PrioritizeEncodingSpeedOverQuality' "$source"
# Low latency: the encoder may hold at most one frame (default is unlimited).
grep -q 'kVTCompressionPropertyKey_MaxFrameDelayCount' "$source"
grep -A1 'kVTCompressionPropertyKey_MaxFrameDelayCount' "$source" | grep -q 'NSNumber(value: 1)'
grep -q 'setIdleTimerDisabled(true)' "$source"
# G4: encode only while a PC receiver is connected; the preview stays live,
# and resuming forces an IDR.
grep -q 'private var receiverWantsVideo = false' "$source"
grep -q 'guard receiverWantsVideoNow() else { return }' "$source"
grep -q 'setReceiverWantsVideo(state == .connected || state == .sending)' "$source"
grep -q 'if changed && wanted { forceNextKeyFrame = true }' "$source"
grep -q 'setIdleTimerDisabled(false)' "$source"
grep -q 'isIdleTimerDisabled' "$source"
grep -q 'thermalStateDidChangeNotification' "$source"
grep -q 'systemPressureState' "$source"
grep -q 'thermalTelemetry' "$source"
grep -q 'pressureTelemetry' "$source"

# T5.12: the encoder gets the background frame, a skipped frame keeps a pending
# forced keyframe, and choosing a background never touches quality or the link.
grep -q 'imageBuffer: frame,' "$source"
awk '
  /func captureOutput\(/ { in_f = 1 }
  in_f && /background\.process\(px/ { process_line = NR }
  in_f && /consumeForcedKeyFrame\(\)/ { key_line = NR; exit }
  END { exit !(process_line && key_line && process_line < key_line) }
' "$source"
# The background is drawn off the capture queue, in order and bounded. A frame
# that waited for it is never encoded by a newer encoder, and a broken
# compositor hides the picture instead of showing the room.
effect="$(dirname "$source")/BackgroundEffect.swift"
grep -q 'guard background.isActive else {' "$source"
grep -q 'isCurrentEncoderGeneration(activeEncoder.generation) else { return }' "$source"
grep -q 'pendingFrames < Self.maxPendingFrames' "$effect"
grep -q 'renderQueue.async' "$effect"
grep -q 'return broken ? blankFrame(like: frame) : nil' "$effect"
forbid -q 'gate.setMode(.off)' "$effect"
# Frames without a ready background are not HEVC drops.
grep -q 'background %llu' "$source"
# After a pause with no PC the encoder starts fresh.
grep -q 'encoder != nil && (encoderIsStale ||' "$source"
set_background_body=$(tr -d '\r' < "$source" | awk '
  /func setBackground\(/ { in_f = 1 }
  in_f { print }
  in_f && /^    }$/ { exit }
')
printf '%s\n' "$set_background_body" | grep -q 'background.setMode(mode)'
if printf '%s\n' "$set_background_body" |
    grep -Eq 'setPreset|applyFormat|[bB]itRate|invalidateEncoder|resetForDiscontinuity|restartListening'; then
  echo "setBackground must not change quality or the PC connection" >&2
  exit 1
fi

# T2.2: phone latency telemetry (encode and queue latency).
grep -q 'LATENCY encode' "$source"
grep -q 'synchronizationClock' "$source"
grep -q 'CMClockGetHostTimeClock' "$source"
grep -q 'onQueueLatency' "$source"
