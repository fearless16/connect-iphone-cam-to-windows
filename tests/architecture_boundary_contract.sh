#!/usr/bin/env sh
# Architecture boundary contract. Every check names the rule it enforces in
# docs/ENGINEERING_RULES.md, so a failure says which boundary was crossed.
# Usage: sh tests/architecture_boundary_contract.sh [repo-root]
set -eu

cd "${1:-.}"

fail() {
  echo "BOUNDARY VIOLATION [$1]: $2" >&2
  exit 1
}

# Windows checkouts use CRLF; strip CR before parsing.
includes() {
  tr -d '\r' < "$1" | sed -n 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*\([<"][^>"]*[>"]\).*/\1/p'
}
imports() {
  tr -d '\r' < "$1" | sed -n 's/^[[:space:]]*import[[:space:]][[:space:]]*\([A-Za-z_][A-Za-z0-9_]*\).*/\1/p'
}

# only_imports RULE FILE ALLOWED_MODULE...
only_imports() {
  rule="$1"; file="$2"; shift 2
  for module in $(imports "$file"); do
    allowed=false
    for ok in "$@"; do
      if [ "$module" = "$ok" ]; then allowed=true; fi
    done
    $allowed || fail "$rule" "$file imports $module; allowed: $*"
  done
}

# R-ARCH-1: the wire protocol header is dependency-free C shared by every side.
for inc in $(includes protocol/stream_protocol.h); do
  [ "$inc" = "<stdint.h>" ] ||
    fail R-ARCH-1 "protocol/stream_protocol.h includes $inc; it may include only <stdint.h>"
done
grep -q 'extern "C"' protocol/stream_protocol.h ||
  fail R-ARCH-1 "protocol/stream_protocol.h must stay C-compatible (extern \"C\")"

# R-ARCH-2: the Swift protocol mirror stays Foundation-only.
only_imports R-ARCH-2 shared/StreamHeader.swift Foundation

# R-ARCH-3: iOS layering. UI never reaches the transport; only StreamSender
# frames wire packets; the transport has no UI or capture dependencies.
only_imports R-ARCH-3 ios/StreamSender.swift Foundation Network
for ui in ios/AppDelegate.swift ios/SceneDelegate.swift ios/CameraViewController.swift ios/CapabilityReport.swift; do
  if tr -d '\r' < "$ui" | grep -Eq 'StreamSender|NWConnection|NWListener|StreamHeader'; then
    fail R-ARCH-3 "$ui references the transport layer; route through CameraStreamer"
  fi
done
for swift in ios/*.swift; do
  [ "$swift" = ios/StreamSender.swift ] && continue
  if grep -q 'StreamHeader(' "$swift"; then
    fail R-ARCH-3 "$swift constructs StreamHeader; only ios/StreamSender.swift frames packets"
  fi
done

# R-ARCH-4: pure logic units compile standalone in tests.
only_imports R-ARCH-4 ios/LengthPrefixedHEVC.swift Foundation CoreMedia
only_imports R-ARCH-4 ios/QualityAdvisor.swift Foundation
only_imports R-ARCH-4 ios/StreamPreset.swift Foundation CoreGraphics
only_imports R-ARCH-4 ios/CrashReportStore.swift Foundation
only_imports R-ARCH-4 ios/BackgroundOptions.swift Foundation
only_imports R-ARCH-4 ios/CaptureStallPolicy.swift Foundation
# T5.12: the background effect draws pictures only. No camera, encoder, UI or network.
only_imports R-ARCH-3 ios/BackgroundEffect.swift CoreImage CoreVideo Foundation Vision os
if grep -Eq 'StreamPreset|CameraStreamer|bitRate|activeFormat' ios/BackgroundEffect.swift ios/BackgroundOptions.swift; then
  fail R-ARCH-3 "the background effect must stay independent of camera quality (T5.12)"
fi
# T6.1: the crash-report service owns MetricKit and its own side-channel listener.
only_imports R-ARCH-3 ios/CrashReportService.swift Foundation MetricKit Network
for header in windows/relay_timestamp.h windows/relay_recovery.h windows/hevc_access_unit.h windows/hevc_sps.h windows/stream_timing.h windows/wifi_discovery.h windows/crash_report.h windows/obs_tcp_flow.h windows/obs_decoder_cap.h windows/gpu_ring_reader.h windows/gpu_ring_publish_gate.h windows/transport_failover.h windows/read_deadline.h; do
  for inc in $(includes "$header"); do
    case "$inc" in
      \<*.h\>|\"*) fail R-ARCH-4 "$header includes $inc; portable relay logic may include only C++ standard headers" ;;
      \<*\>) ;;
      *) fail R-ARCH-4 "$header has an unrecognized include $inc" ;;
    esac
  done
done

# R-ARCH-5: the supported receiver depends only on supported code. The GPU ring
# layout is windows/gpu_frame_transport.h; no header of the removed
# virtual-camera prototype may come back as a dependency.
for source in windows/receiver.cpp windows/obs_output.h windows/receiver_log.h windows/gpu_frame_publisher.cpp windows/gpu_frame_publisher.h; do
  for inc in $(includes "$source"); do
    case "$inc" in
      *directshow_compat*|*frame_store.h*|*streams.h*|*camera_contract.h*|*gpu_frame_consumer.h*|*mf_virtual_camera/*)
        fail R-ARCH-5 "$source includes removed prototype header $inc" ;;
    esac
  done
done
# The OBS GPU source (windows/obs_gpu_source/) only reads the receiver's GPU
# ring: from this repo it may include the pure ring rules and the ring layout
# header, and it never decodes, opens usbmux, or links receiver code.
for source in windows/obs_gpu_source/*.cpp; do
  for inc in $(includes "$source"); do
    case "$inc" in
      \"../gpu_ring_reader.h\"|\"../gpu_frame_transport.h\") ;;
      \"*) fail R-ARCH-5 "$source includes $inc; the OBS GPU source may include only ../gpu_ring_reader.h and ../gpu_frame_transport.h from this repo" ;;
      \<libav*|\<usbmuxd*|\<winsock*|\<ws2*)
        fail R-ARCH-5 "$source includes $inc; the OBS GPU source reads the ring only" ;;
    esac
  done
done
for source in windows/receiver.cpp windows/obs_output.h windows/receiver_log.h windows/gpu_frame_publisher.cpp windows/gpu_frame_publisher.h; do
  if includes "$source" | grep -Eq 'obs-module|obs_gpu_source|graphics/graphics.h'; then
    fail R-ARCH-5 "$source includes OBS plugin code; receiver.exe never depends on libobs"
  fi
done

# R-ARCH-6: the virtual-camera prototype was removed. It stays removed: none of
# its files exist, and no build file or CI step names it.
for legacy in windows/virtual_camera.cpp windows/directshow_compat.h \
              windows/directshow_compat_cleanup.h windows/frame_store.h \
              windows/iphonecamera.def windows/mf_virtual_camera; do
  [ ! -e "$legacy" ] || fail R-ARCH-6 "removed prototype $legacy is back; reviving it needs approval"
done
for build_file in windows/CMakeLists.txt .github/workflows/build.yml scripts/check.sh \
                  scripts/build_receiver_msys2.sh; do
  if grep -Eq 'BUILD_DIRECTSHOW_PROTOTYPE|virtual_camera|iphonecamera\.def' "$build_file"; then
    fail R-ARCH-6 "$build_file references the removed virtual-camera prototype"
  fi
done

# R-ARCH-7: the repo vendors no third-party source. Vendoring code again is a
# human decision, so third_party/ does not exist and nothing refers to it.
[ ! -e third_party ] || fail R-ARCH-7 "third_party/ is back; vendored code needs approval"
referrers=$(grep -rIl 'third_party' ios windows protocol shared scripts tests .github 2>/dev/null |
  grep -v 'tests/architecture_boundary_contract.sh' || true)
[ -z "$referrers" ] ||
  fail R-ARCH-7 "third_party/ is referenced by: $referrers"

# Product code never includes test code.
if grep -rIlq '#include ".*tests/' windows protocol 2>/dev/null; then
  fail R-ARCH-1 "product code under windows/ or protocol/ includes a file from tests/"
fi

echo "architecture boundaries: OK"
