#pragma once

// Producer-side rules for receiver.exe --gpu-ring: which decoded frames go into
// the shared GPU ring, when to set it up again at a new size, when to take it
// down, and when to try again after a failure. C++ standard headers only;
// tested by tests/gpu_ring_publish_gate_test.cpp. GpuFramePublisher does the
// D3D11 work.
//
// The ring textures are the size of the stream. The phone can switch preset
// (720p, 1080p, 4K) or orientation in the middle of a connection, so when a
// live ring sees a frame of another listed size it is set up again at that
// size, and the OBS GPU source follows it. A frame of any other size never
// goes in a slot: copying it would put a small picture in the corner or be an
// invalid out-of-bounds copy. The ring is taken down instead, and comes back
// on the first frame of a listed size.
#include <cstdint>

namespace gpu_ring {

// The stream preset sizes, landscape or portrait. Kept equal to
// gpu_transport::is_ring_size (tests/gpu_frame_transport_contract_test.cpp).
inline bool IsRingSize(int width, int height) noexcept {
    const int long_side = width > height ? width : height;
    const int short_side = width > height ? height : width;
    return (long_side == 3840 && short_side == 2160) ||
        (long_side == 1920 && short_side == 1080) ||
        (long_side == 1280 && short_side == 720);
}

class PublishGate final {
public:
    // About 5 s at 60 fps between attempts to set the ring up again after a
    // failure, so a GPU that keeps refusing never logs once per frame.
    static constexpr uint32_t kRetryFrames = 300;

    enum class Step {
        Publish,           // set the ring up if needed, then publish the frame
        Recreate,          // take the live ring down, set it up at this size, publish
        Skip,              // drop the frame; the ring stays as it is
        TearDownAndSkip,   // take the live ring down, then drop the frame
    };

    // One decoded frame. `ring_live` is true while the ring is set up.
    Step OnFrame(int width, int height, bool ring_live) noexcept {
        report_unsupported_ = false;
        if (!IsRingSize(width, height)) {
            report_unsupported_ = !unsupported_;
            unsupported_ = true;
            return ring_live ? Step::TearDownAndSkip : Step::Skip;
        }
        unsupported_ = false;
        if (!ring_live && retry_countdown_ > 0) {
            --retry_countdown_;
            return Step::Skip;
        }
        // A ring this gate never let a frame into has a size it cannot know.
        const bool resized = ring_live && ring_width_ != 0 &&
            (width != ring_width_ || height != ring_height_);
        ring_width_ = width;
        ring_height_ = height;
        return resized ? Step::Recreate : Step::Publish;
    }

    // True for the first frame of a run of frames of an unlisted size: the
    // caller logs it once, not once per frame.
    bool ReportUnsupported() const noexcept { return report_unsupported_; }

    // Setting up or using the ring failed and the caller took it down: wait
    // kRetryFrames listed-size frames before the next attempt.
    void OnFailure() noexcept { retry_countdown_ = kRetryFrames; }

private:
    uint32_t retry_countdown_ = 0;
    int ring_width_ = 0;   // size of the last frame let through
    int ring_height_ = 0;
    bool unsupported_ = false;
    bool report_unsupported_ = false;
};

}  // namespace gpu_ring
