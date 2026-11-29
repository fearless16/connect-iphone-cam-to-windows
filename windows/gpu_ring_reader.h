#pragma once

// Pure consumer-side rules for the receiver's 4K60 GPU ring (--gpu-ring).
// The OBS source (windows/obs_gpu_source/) uses these to decide which ring
// slots to take each OBS frame and when to re-attach to a new producer.
// C++ standard headers only (R-ARCH-4); tested by tests/gpu_ring_reader_test.cpp.
//
// The producer hands a slot to the consumer by releasing its keyed mutex with
// the consumer key and only then writing the slot's sequence number. A slot
// whose sequence is newer than the last one this consumer took is therefore
// ready to acquire. The producer never waits: a slot the consumer has not
// handed back is skipped (the receiver counts it as ringDrop). So the consumer
// must hand back every ready slot, not only the one it shows; otherwise the
// ring fills and the picture freezes.
#include <cstdint>

namespace gpu_ring {

struct DrainPlan {
    // Bit i set: slot i is ready and must be acquired and handed back.
    uint32_t ready_mask = 0;
    // The ready slot holding the newest frame not shown yet, or -1 when none.
    int newest_slot = -1;
    uint64_t newest_sequence = 0;
};

// slot_sequences[i] is slot i's sequence number as read from the control
// block. taken[i] is the sequence this consumer last handed back from slot i
// (0 after attaching). Tracking each slot apart matters: a slot the consumer
// failed to acquire stays ready and is retried next OBS frame, even when a
// newer slot was taken meanwhile; otherwise the producer would skip it forever
// and the ring would fill. last_shown is the newest sequence already shown.
// Only the newest ready frame newer than that is worth showing: older ready
// frames are handed back without a copy, so OBS never shows a frame later than
// it has to, and never shows an older frame after a newer one.
inline DrainPlan PlanDrain(const uint64_t* slot_sequences, const uint64_t* taken,
                           uint32_t slot_count, uint64_t last_shown) noexcept {
    DrainPlan plan;
    if (!slot_sequences || !taken || slot_count == 0 || slot_count > 32) return plan;
    for (uint32_t i = 0; i < slot_count; ++i) {
        const uint64_t sequence = slot_sequences[i];
        if (sequence <= taken[i]) continue;
        plan.ready_mask |= 1u << i;
        if (sequence > last_shown && sequence > plan.newest_sequence) {
            plan.newest_sequence = sequence;
            plan.newest_slot = static_cast<int>(i);
        }
    }
    return plan;
}

// What a consumer that has just attached may show: only frames published after
// this moment. Frames already in the ring can be minutes old (the receiver
// keeps its ring while the phone is away), so they are handed back unshown.
inline uint64_t NewestSequence(const uint64_t* slot_sequences, uint32_t slot_count) noexcept {
    uint64_t newest = 0;
    if (!slot_sequences || slot_count > 32) return newest;
    for (uint32_t i = 0; i < slot_count; ++i) {
        if (slot_sequences[i] > newest) newest = slot_sequences[i];
    }
    return newest;
}

// Identifies one producer session. The receiver bumps `generation` every time
// it re-creates the ring (new decoder device, new shared handles), and a new
// receiver process has a new pid; either way the consumer's opened textures
// belong to the old ring and must be dropped.
struct ProducerSession {
    uint32_t pid = 0;
    uint32_t generation = 0;
};

inline bool SameSession(const ProducerSession& attached, const ProducerSession& published) noexcept {
    return attached.pid == published.pid && attached.generation == published.generation;
}

} // namespace gpu_ring
