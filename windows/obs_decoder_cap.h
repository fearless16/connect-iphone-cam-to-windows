#pragma once

#include <cstdint>

// OBS decoder thread cap (--obs-tcp). OBS Media Source opens its FFmpeg
// decoder with thread_count 0 (auto) and without AV_CODEC_FLAG_LOW_DELAY.
// FFmpeg then runs one frame thread per CPU plus one (at most 16), and frame
// threading holds threads - 1 frames before the first one comes out. On a
// 16-thread PC that is 15 frames: 250 ms at 60 fps, measured glass to glass
// (0.41 s in OBS against 0.24 s with one decoder thread).
//
// FFmpeg counts the CPUs in the process affinity mask at the moment the decoder
// opens, and keeps that thread count. So the receiver narrows OBS's affinity
// mask while OBS probes the stream and opens its decoder, then restores it.
// Two CPUs give three decoder threads: 2 frames (33 ms) of delay, with room to
// decode 4K60 HEVC in software.

// The lowest `cpus` CPUs of `processMask`, or `processMask` itself when it has
// no more than `cpus` CPUs (nothing to narrow).
constexpr uint64_t NarrowAffinityMask(uint64_t processMask, unsigned cpus) {
    uint64_t narrowed = 0;
    unsigned taken = 0;
    for (uint64_t rest = processMask; rest != 0 && taken < cpus; ++taken) {
        const uint64_t lowest = rest & (~rest + 1);
        narrowed |= lowest;
        rest &= rest - 1;
    }
    return narrowed;
}

// When to narrow and restore, for one OBS client at a time. The caller owns
// the process handle and the masks; this only keeps the timing.
class ObsDecoderThreadCap final {
public:
    static constexpr unsigned kCpus = 2;
    // OBS opens its decoder right after probing the stream, which took about
    // 0.4 s after the first frame (measured on the live relay). Restoring 3 s
    // after the first frame leaves a wide margin and keeps OBS narrowed briefly.
    static constexpr uint64_t kHoldUs = 3'000'000;

    // A new OBS client connected. It waits for its first frame: OBS cannot open
    // a decoder before data arrives, so an idle OBS is never narrowed.
    void Arm() {
        state_ = State::Armed;
        deadline_us_ = 0;
    }

    // A frame reached this client. Returns true exactly once per Arm(): the
    // caller narrows OBS now.
    bool OnFrameSent(uint64_t nowUs) {
        if (state_ != State::Armed) return false;
        state_ = State::Holding;
        deadline_us_ = nowUs + kHoldUs;
        return true;
    }

    // True once the hold has run out: the caller restores OBS now.
    bool RestoreDue(uint64_t nowUs) const {
        return state_ == State::Holding && nowUs >= deadline_us_;
    }

    // Narrowing failed or was not needed, or the caller restored OBS.
    void Release() {
        state_ = State::Idle;
        deadline_us_ = 0;
    }

    // Armed or holding: the caller still has work for this client.
    bool Active() const { return state_ != State::Idle; }
    bool Holding() const { return state_ == State::Holding; }

private:
    enum class State { Idle, Armed, Holding };
    State state_ = State::Idle;
    uint64_t deadline_us_ = 0;
};
