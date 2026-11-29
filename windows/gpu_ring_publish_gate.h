#pragma once

// Producer-side rules for receiver.exe --gpu-ring: which decoded frames go into
// the shared GPU ring, when to take the ring down, and when to try setting it
// up again after a failure. C++ standard headers only (R-ARCH-4); tested by
// tests/gpu_ring_publish_gate_test.cpp. GpuFramePublisher does the D3D11 work.
//
// The ring textures are 3840x2160 NV12, and the OBS GPU source accepts nothing
// else. The phone can switch to Portrait (2160x3840) or a lower preset in the
// middle of a connection. Copying such a frame into a 4K slot puts a small
// picture in the corner (lower presets) or is an invalid out-of-bounds copy
// (Portrait). So while frames are not 3840x2160 the ring is taken down, and the
// OBS source shows nothing instead of a broken picture. It comes back on the
// first 3840x2160 frame.
#include <cstdint>

namespace gpu_ring {

inline constexpr int kRingWidth = 3840;
inline constexpr int kRingHeight = 2160;

class PublishGate final {
public:
    // About 5 s at 60 fps between attempts to set the ring up again after a
    // failure, so a GPU that keeps refusing never logs once per frame.
    static constexpr uint32_t kRetryFrames = 300;

    enum class Step {
        Publish,           // set the ring up if needed, then publish the frame
        Skip,              // drop the frame; the ring stays as it is
        TearDownAndSkip,   // take the live ring down, then drop the frame
    };

    // One decoded frame. `ring_live` is true while the ring is set up.
    Step OnFrame(int width, int height, bool ring_live) noexcept {
        report_unsupported_ = false;
        if (width != kRingWidth || height != kRingHeight) {
            report_unsupported_ = !unsupported_;
            unsupported_ = true;
            return ring_live ? Step::TearDownAndSkip : Step::Skip;
        }
        unsupported_ = false;
        if (!ring_live && retry_countdown_ > 0) {
            --retry_countdown_;
            return Step::Skip;
        }
        return Step::Publish;
    }

    // True for the first frame of a run of frames that are not 3840x2160: the
    // caller logs it once, not once per frame.
    bool ReportUnsupported() const noexcept { return report_unsupported_; }

    // Setting up or using the ring failed and the caller took it down: wait
    // kRetryFrames 3840x2160 frames before the next attempt.
    void OnFailure() noexcept { retry_countdown_ = kRetryFrames; }

private:
    uint32_t retry_countdown_ = 0;
    bool unsupported_ = false;
    bool report_unsupported_ = false;
};

}  // namespace gpu_ring
