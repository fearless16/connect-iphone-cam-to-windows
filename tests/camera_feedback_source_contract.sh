#!/usr/bin/env sh
set -eu

streamer="$1"
sender="$2"
view_controller="$3"

# The app must expose persistent user-facing camera/USB state rather than
# replacing the label with whichever low-level event happened most recently.
grep -q 'var onStreamHealth' "$streamer"
# T5.4: the first-frame text no longer names a resolution.
grep -q 'CAMERA active • first frame received' "$streamer"
grep -q 'CAMERA interrupted • recovering' "$streamer"
grep -q 'USB waiting for Windows receiver' "$streamer"
grep -q 'PC receiver connected • waiting for first video frame' "$streamer"
grep -q 'USB connected • PC receiver receiving video' "$streamer"
grep -q 'PC receiver disconnected • waiting for receiver' "$streamer"
grep -q 'USB connection error' "$streamer"
grep -q 'healthRevision' "$streamer"
grep -q 'isCurrentHealthRevision' "$streamer"
grep -q 'healthRevision &+= 1' "$streamer"
grep -q 'startLivenessWatchdog' "$streamer"
grep -q 'evaluateLiveness' "$streamer"
grep -q 'lastCaptureUptime' "$streamer"
grep -q 'lastSuccessfulSendUptime' "$streamer"
grep -q 'diagnosticsRevision' "$streamer"
grep -q 'isCurrentDiagnosticsRevision' "$streamer"

# Transport state is structured at the sender boundary, so camera and USB
# feedback cannot be inferred from incidental log wording.
grep -q 'enum StreamSenderConnectionState' "$sender"
grep -q 'var onConnectionState' "$sender"
grep -q 'publishConnectionState(.connected)' "$sender"
grep -q 'publishConnectionState(.sending)' "$sender"
grep -q 'publishConnectionState(.waiting)' "$sender"
grep -q 'publishConnectionState(.disconnected)' "$sender"
grep -q 'publishConnectionState(.failed)' "$sender"
grep -q 'var onFrameSent' "$sender"
grep -q 'var onDisconnect' "$sender"
grep -q 'noteDisconnect' "$sender"
grep -q 'LINK reconnects' "$streamer"

# Receiving a socket connection is not proof that OBS is receiving video. The
# sending state must be emitted only from the successful send completion path.
first_send_line=$(grep -n 'if self.sentFrameCount == 1' "$sender" | head -n1 | cut -d: -f1)
sending_line=$(grep -n 'self.publishConnectionState(.sending)' "$sender" | head -n1 | cut -d: -f1)
[ "$first_send_line" -lt "$sending_line" ]

# Every health mutation advances its revision before taking the UI snapshot.
awk '
  /private func updateStreamHealth\(/ { in_update = 1 }
  in_update && /healthRevision &\+= 1/ { revision_line = NR }
  in_update && /let revision = healthRevision/ { snapshot_line = NR }
  in_update && /^    }$/ { exit !(revision_line && snapshot_line && revision_line < snapshot_line) }
' "$streamer"

# UIKit is fed only from the health snapshot callback; CameraStreamer gates
# stale callbacks before each main-thread update.
grep -q 'streamer.onStreamHealth' "$view_controller"
grep -q 'DispatchQueue.main.async' "$streamer"

# T5.2: the capability report is a read-only, button-triggered probe. The
# view controller asks CameraStreamer for it and never touches StreamSender.
grep -q 'func capabilityReport(completion:' "$streamer"
grep -q 'streamer.capabilityReport' "$view_controller"

# T3.1: the Wi-Fi switch is stored (default off) and reaches the sender before
# the listener starts. The view controller never touches StreamSender.
grep -Fq 'static let wifiPreferenceKey = "stream.wifiEnabled"' "$streamer"
grep -q 'func setWiFiEnabled' "$streamer"
awk '
  /sender\.setWiFiEnabled\(Self\.isWiFiEnabledStored\)/ { set_line = NR }
  /sender\.start\(\)/ && !start_line { start_line = NR }
  END { exit !(set_line && start_line && set_line < start_line) }
' "$streamer"
grep -q 'streamer.setWiFiEnabled' "$view_controller"

# A camera that runs without delivering frames is restarted (CaptureStallPolicy),
# never called healthy on resume, and iOS holding it because of heat is said so.
grep -q 'stallPolicy.action(captureAge: captureAge, interrupted: session.isInterrupted, now: now) == .restart' "$streamer"
grep -q 'stallPolicy.sessionStarted(now:' "$streamer"
grep -q 'self.captureIsLive(), !self.isEncoderSetupFailed()' "$streamer"
grep -q 'AVCaptureSessionInterruptionReasonKey' "$streamer"
grep -q 'videoDeviceNotAvailableDueToSystemPressure' "$streamer"
grep -q 'phone too hot' "$streamer"
awk '
  /stallPolicy\.action\(/ { in_stall = 1 }
  in_stall && /session\.stopRunning\(\)/ { stop_line = NR }
  in_stall && /recoverSession\(/ { recover_line = NR; exit }
  END { exit !(stop_line && recover_line && stop_line < recover_line) }
' "$streamer"
if grep -q 'reason) recovered"' "$streamer"; then
  echo "recovery must not claim success before a camera frame arrived" >&2
  exit 1
fi

# T5.4: the preset control talks to CameraStreamer only.
grep -q 'streamer.setPreset' "$view_controller"
# T5.9: the Cinematic aperture and focus go through CameraStreamer only.
grep -q 'streamer.setCinematicAperture' "$view_controller"
grep -q 'streamer.focusCinematic' "$view_controller"

# T5.8: the live rate is clamped by BitrateController and shown on the phone;
# a new preset, connection or recovery goes back to the full preset rate.
grep -q 'sender.onLinkStats' "$streamer"
grep -q 'bitrateController.nextBitrate' "$streamer"
grep -Fq 'BITRATE %.1f/%.0f Mbps' "$streamer"
grep -q 'liveBitRate ?? presetTargetBitRateLocked()' "$streamer"
reset_calls=$(grep -c 'resetAdaptiveBitRate()' "$streamer")
[ "$reset_calls" -ge 4 ]

# T5.7: the advisor only recommends. The resolution changes only when the user
# taps Switch, so the one place that applies a preset is setPreset itself and
# nothing else in CameraStreamer calls it.
grep -q 'presetAdvisor.advice' "$streamer"
# A new connection keeps the pause between two recommendations.
grep -q 'presetAdvisor.reset()' "$streamer"
[ "$(grep -c 'PresetAdvisor()' "$streamer")" -eq 1 ]
grep -q 'streamer.onAdvice' "$view_controller"
set_preset_uses=$(grep -c 'setPreset(' "$streamer")
[ "$set_preset_uses" -eq 1 ]
grep -q 'streamer.onPresetAvailability' "$view_controller"
# L0.1: the phone reports how long a media switch kept the PC without video,
# from resetForDiscontinuity to the send of the first keyframe after it.
grep -q 'var onDiscontinuityEnded' "$sender"
grep -q 'discontinuityStart' "$sender"
grep -q 'sender.onDiscontinuityEnded' "$streamer"
grep -q 'Switch live after' "$streamer"
# The PC's silence starts at the last frame sent before the switch, not at the
# reset, which runs only after the camera has been reconfigured.
grep -q 'lastSendCompletedAt' "$sender"
grep -q 'self.lastSendCompletedAt ?? ProcessInfo.processInfo.systemUptime' "$sender"
