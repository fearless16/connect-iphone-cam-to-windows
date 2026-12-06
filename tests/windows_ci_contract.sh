#!/usr/bin/env sh
set -eu
# A bare "! grep" never fails under set -e (POSIX); forbid() does.
forbid() { if grep "$@"; then echo "forbidden pattern present: $*" >&2; exit 1; fi; }

workflow="$1"

for test_name in protocol_selftest relay_timestamp_clock_test relay_recovery_gate_test hevc_access_unit_test stream_timing_test wifi_discovery_test crash_report_test obs_tcp_flow_test obs_decoder_cap_test gpu_ring_reader_test gpu_ring_publish_gate_test transport_failover_test read_deadline_test gpu_control_mapping_test gpu_frame_transport_contract_test; do
  grep -q "tests/${test_name}.cpp" "$workflow"
  grep -q -- "-o ${test_name}.exe" "$workflow"
  grep -q "./${test_name}.exe" "$workflow"
done

# CMake test targets keep assert() on in Release builds (NDEBUG would make
# every runtime test pass without checking anything).
cmake_lists="$(dirname "$0")/../windows/CMakeLists.txt"
tr -d '' < "$cmake_lists" | grep -q 'target_compile_options(${test_target} PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)'

for source_contract in \
  length_prefixed_hevc_source_contract.sh \
  cmblockbuffer_hevc_source_contract.sh \
  ios_preview_source_contract.sh \
  stream_sender_source_contract.sh \
  encoder_setup_source_contract.sh \
  hevc_join_source_contract.sh \
  camera_orientation_timestamp_contract.sh \
  camera_feedback_source_contract.sh \
  crash_report_source_contract.sh \
  receiver_source_contract.sh; do
  grep -q "tests/${source_contract}" "$workflow"
done

for runtime_test in length_prefixed_hevc_test cmblockbuffer_hevc_test stream_sender_test crash_report_store_test; do
  grep -q "tests/${runtime_test}.swift" "$workflow"
  grep -q "/tmp/${runtime_test}" "$workflow"
done

grep -q 'tests/app_icon_contract.ps1' "$workflow"
grep -q 'name: iPhoneCameraStream-ipa' "$workflow"
grep -q 'name: windows-binaries' "$workflow"
# The OBS GPU source is built and shipped by the same script users run.
grep -q 'sh scripts/build_obs_gpu_source_msys2.sh' "$workflow"
grep -q 'name: obs-gpu-source' "$workflow"
# Review fix: the artifact once shipped receiver.exe alone (45 KB) because the
# DLL filter looked in /mingw64/bin while the toolchain is UCRT64. Copy from the
# active MSYS2 prefix and fail the job if no DLL was copied.
forbid -q 'mingw64' "$workflow"
grep -q 'MSYSTEM_PREFIX' "$workflow"
grep -q 'no runtime DLLs were copied next to receiver.exe' "$workflow"
# The receiver never scales frames; libswscale was used only by the removed
# virtual-camera prototype.
forbid -q 'libswscale' "$workflow"

# The supported Windows path is receiver.exe relaying to OBS. The removed
# DirectShow and Media Foundation virtual camera must not come back into CI or
# imply that a virtual-camera artifact is supported.
forbid -q 'tests/virtual_camera_source_contract.sh' "$workflow"
forbid -q 'tests/virtual_camera_contract_test.cpp' "$workflow"
forbid -q '^  windows-virtual-camera:' "$workflow"
forbid -q 'name: windows-virtual-camera' "$workflow"
