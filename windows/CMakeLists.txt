cmake_minimum_required(VERSION 3.20)
project(iPhoneCameraStream CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(CTest)
if(BUILD_TESTING)
    add_executable(protocol_selftest ../tests/protocol_selftest.cpp)
    target_include_directories(protocol_selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../protocol)
    add_test(NAME protocol_selftest COMMAND protocol_selftest)

    add_executable(relay_timestamp_clock_test ../tests/relay_timestamp_clock_test.cpp)
    target_include_directories(relay_timestamp_clock_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME relay_timestamp_clock_test COMMAND relay_timestamp_clock_test)

    add_executable(relay_recovery_gate_test ../tests/relay_recovery_gate_test.cpp)
    target_include_directories(relay_recovery_gate_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME relay_recovery_gate_test COMMAND relay_recovery_gate_test)

    add_executable(stream_timing_test ../tests/stream_timing_test.cpp)
    target_include_directories(stream_timing_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME stream_timing_test COMMAND stream_timing_test)

    add_executable(wifi_discovery_test ../tests/wifi_discovery_test.cpp)
    target_include_directories(wifi_discovery_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME wifi_discovery_test COMMAND wifi_discovery_test)

    add_executable(crash_report_test ../tests/crash_report_test.cpp)
    target_include_directories(crash_report_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME crash_report_test COMMAND crash_report_test)

    add_executable(obs_tcp_flow_test ../tests/obs_tcp_flow_test.cpp)
    target_include_directories(obs_tcp_flow_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME obs_tcp_flow_test COMMAND obs_tcp_flow_test)

    add_executable(obs_decoder_cap_test ../tests/obs_decoder_cap_test.cpp)
    target_include_directories(obs_decoder_cap_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME obs_decoder_cap_test COMMAND obs_decoder_cap_test)

    add_executable(gpu_ring_reader_test ../tests/gpu_ring_reader_test.cpp)
    target_include_directories(gpu_ring_reader_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME gpu_ring_reader_test COMMAND gpu_ring_reader_test)

    add_executable(gpu_ring_publish_gate_test ../tests/gpu_ring_publish_gate_test.cpp)
    target_include_directories(gpu_ring_publish_gate_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME gpu_ring_publish_gate_test COMMAND gpu_ring_publish_gate_test)

    add_executable(transport_failover_test ../tests/transport_failover_test.cpp)
    target_include_directories(transport_failover_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME transport_failover_test COMMAND transport_failover_test)

    add_executable(gpu_control_mapping_test ../tests/gpu_control_mapping_test.cpp)
    target_include_directories(gpu_control_mapping_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(gpu_control_mapping_test PRIVATE advapi32)
    add_test(NAME gpu_control_mapping_test COMMAND gpu_control_mapping_test)

    add_executable(gpu_frame_transport_contract_test ../tests/gpu_frame_transport_contract_test.cpp)
    add_test(NAME gpu_frame_transport_contract_test COMMAND gpu_frame_transport_contract_test)

    add_executable(hevc_access_unit_test ../tests/hevc_access_unit_test.cpp)
    target_include_directories(hevc_access_unit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME hevc_access_unit_test COMMAND hevc_access_unit_test)

    add_executable(hevc_sps_test ../tests/hevc_sps_test.cpp)
    target_include_directories(hevc_sps_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME hevc_sps_test COMMAND hevc_sps_test)

    # The tests check with assert(). A Release build defines NDEBUG, which
    # would turn every check off and let the tests pass without testing.
    foreach(test_target protocol_selftest relay_timestamp_clock_test relay_recovery_gate_test
            stream_timing_test wifi_discovery_test crash_report_test obs_tcp_flow_test
            obs_decoder_cap_test gpu_ring_reader_test gpu_ring_publish_gate_test
            transport_failover_test gpu_control_mapping_test
            gpu_frame_transport_contract_test hevc_access_unit_test hevc_sps_test)
        target_compile_options(${test_target} PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
    endforeach()
endif()

# ---- FFmpeg (install via vcpkg: `vcpkg install ffmpeg`) ----
find_package(FFMPEG REQUIRED)
# Fallback if find_package above is unavailable:
#   set(FFMPEG_DIR "C:/libs/ffmpeg" CACHE PATH "FFmpeg install prefix")
#   find_library(AVCODEC_LIB avcodec HINTS ${FFMPEG_DIR}/lib)
#   ...

# ---- libusbmuxd (build from https://github.com/libimobiledevice/libusbmuxd) ----
set(USBMUXD_INCLUDE_DIR "" CACHE PATH "libusbmuxd include dir")
set(USBMUXD_LIBRARY "" CACHE FILEPATH "path to usbmuxd.lib")
if(NOT USBMUXD_LIBRARY)
    find_library(USBMUXD_LIBRARY NAMES usbmuxd HINTS ${USBMUXD_INCLUDE_DIR}/../lib)
endif()

set(PROTO_INC ${CMAKE_CURRENT_SOURCE_DIR}/../protocol)

# ============ Receiver (supported OBS relay) ============
# CI builds with MSYS2 g++ (.github/workflows/build.yml); this target is an
# alternative and must link the same system libraries.
add_executable(receiver receiver.cpp gpu_frame_publisher.cpp)
target_include_directories(receiver PRIVATE
    ${FFMPEG_INCLUDE_DIRS}
    ${USBMUXD_INCLUDE_DIR}
    ${PROTO_INC})
target_link_libraries(receiver PRIVATE
    ${FFMPEG_LIBRARIES}
    ${USBMUXD_LIBRARY}
    d3d11
    dxgi
    mfplat
    advapi32
    iphlpapi
    dnsapi
    ws2_32)

# The old DirectShow source is retained for research only. It requires the
# documented MSVC/Strmbase build chain and is deliberately not a default target.
option(BUILD_DIRECTSHOW_PROTOTYPE "Build unsupported legacy DirectShow prototype" OFF)
if(BUILD_DIRECTSHOW_PROTOTYPE)
    set(BASECLASSES_DIR "" CACHE PATH "Directory containing streams.h (BaseClasses)")
    if(NOT BASECLASSES_DIR)
        message(FATAL_ERROR "BASECLASSES_DIR is required for the DirectShow prototype")
    endif()
    add_library(iphonecamera MODULE virtual_camera.cpp)
    set_target_properties(iphonecamera PROPERTIES PREFIX "" SUFFIX ".ax")
    target_link_options(iphonecamera PRIVATE "/DEF:${CMAKE_CURRENT_SOURCE_DIR}/iphonecamera.def")
    target_include_directories(iphonecamera PRIVATE
        ${FFMPEG_INCLUDE_DIRS}
        ${USBMUXD_INCLUDE_DIR}
        ${BASECLASSES_DIR}
        ${PROTO_INC})
    target_link_libraries(iphonecamera PRIVATE
        ${FFMPEG_LIBRARIES}
        ${USBMUXD_LIBRARY}
        strmiids
        strmbase
        d3d11
        ws2_32)
endif()
