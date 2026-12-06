#pragma once

// GPU-only hand-off between receiver.exe (--gpu-ring) and the OBS GPU source
// (windows/obs_gpu_source/). No pixels belong in this mapping:
// 4K NV12 at 60 fps is roughly 746 MB/s before any extra copies.
//
// Version 2: the ring follows the stream size (720p, 1080p or 4K, either
// orientation). A new mapping name keeps a v1 reader from attaching to it.
#include <cstdint>
#include <windows.h>

namespace iphone_camera::gpu_transport {

inline constexpr wchar_t kControlMappingName[] =
    L"Local\\IPhoneCameraStream.GpuFrames.v2";
inline constexpr uint32_t kMagic = 0x46435049; // "IPCF", little-endian
inline constexpr uint16_t kVersion = 2;
inline constexpr uint32_t kSlotCount = 4;

// Producer and consumer must use a device created on this adapter LUID. The
// source rejects a mismatch instead of silently downloading frames to RAM.
struct AdapterIdentity {
    int32_t low_part;
    int32_t high_part;
};

struct FrameSlot {
    // Duplicated into the OBS process with DuplicateHandle. It names
    // an NV12 D3D11 texture created with SHARED_KEYEDMUTEX.
    uint64_t shared_texture_handle;
    uint64_t producer_key;
    uint64_t consumer_key;
    int64_t timestamp_100ns;
    int64_t duration_100ns;
    uint64_t sequence;
};

struct ControlBlock {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    AdapterIdentity adapter;
    uint32_t width;
    uint32_t height;
    uint32_t frame_rate_numerator;
    uint32_t frame_rate_denominator;
    volatile uint64_t latest_sequence;
    volatile uint32_t producer_pid;
    volatile uint32_t generation;
    FrameSlot slots[kSlotCount];
};

static_assert(sizeof(FrameSlot) == 48, "wire layout must stay stable");

// The stream preset sizes, landscape or portrait. Kept equal to
// gpu_ring::IsRingSize (tests/gpu_frame_transport_contract_test.cpp checks it).
inline bool is_ring_size(uint32_t width, uint32_t height) noexcept {
    const uint32_t long_side = width > height ? width : height;
    const uint32_t short_side = width > height ? height : width;
    return (long_side == 3840 && short_side == 2160) ||
        (long_side == 1920 && short_side == 1080) ||
        (long_side == 1280 && short_side == 720);
}

inline bool valid(const ControlBlock& block) noexcept {
    return block.magic == kMagic && block.version == kVersion &&
        block.size == sizeof(ControlBlock) &&
        is_ring_size(block.width, block.height) &&
        (block.frame_rate_numerator == 30 || block.frame_rate_numerator == 60) &&
        block.frame_rate_denominator == 1;
}

} // namespace iphone_camera::gpu_transport
