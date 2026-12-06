#include <cassert>
#include <cstdint>

#include "gpu_ring_publish_gate.h"

namespace {

using gpu_ring::PublishGate;
using Step = PublishGate::Step;

void FourKTests() {
    PublishGate gate;
    // First 4K frame: set the ring up and publish.
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    assert(!gate.ReportUnsupported());
    // Steady state.
    for (int i = 0; i < 1000; ++i) assert(gate.OnFrame(3840, 2160, true) == Step::Publish);
}

void RingSizeTests() {
    // Every preset size, both orientations, is a ring size.
    const int sizes[][2] = {{3840, 2160}, {1920, 1080}, {1280, 720}};
    for (const auto& s : sizes) {
        assert(gpu_ring::IsRingSize(s[0], s[1]));
        assert(gpu_ring::IsRingSize(s[1], s[0]));
    }
    assert(!gpu_ring::IsRingSize(0, 0));
    assert(!gpu_ring::IsRingSize(-3840, 2160));
    assert(!gpu_ring::IsRingSize(3840, 2176));  // coded size, not visible size
    assert(!gpu_ring::IsRingSize(1920, 1088));
    assert(!gpu_ring::IsRingSize(640, 480));
    assert(!gpu_ring::IsRingSize(7680, 4320));
}

void SizeChangeTests() {
    PublishGate gate;
    assert(gate.OnFrame(3840, 2160, true) == Step::Publish);
    // The phone switched to Portrait while the ring is live: set the ring up
    // again at the new size, once, and publish.
    assert(gate.OnFrame(2160, 3840, true) == Step::Recreate);
    assert(!gate.ReportUnsupported());
    for (int i = 0; i < 600; ++i) assert(gate.OnFrame(2160, 3840, true) == Step::Publish);
    // A switch to 1080p and to 720p: the same.
    assert(gate.OnFrame(1920, 1080, true) == Step::Recreate);
    assert(gate.OnFrame(1920, 1080, true) == Step::Publish);
    assert(gate.OnFrame(720, 1280, true) == Step::Recreate);
    assert(gate.OnFrame(720, 1280, true) == Step::Publish);
    // Back to 4K landscape.
    assert(gate.OnFrame(3840, 2160, true) == Step::Recreate);
    assert(gate.OnFrame(3840, 2160, true) == Step::Publish);
}

void UnsupportedSizeTests() {
    PublishGate gate;
    assert(gate.OnFrame(1920, 1080, true) == Step::Publish);
    // A size outside the list while the ring is live: take it down once and
    // log once.
    assert(gate.OnFrame(1920, 1088, true) == Step::TearDownAndSkip);
    assert(gate.ReportUnsupported());
    // Ring is down now: keep dropping, and do not log again.
    for (int i = 0; i < 600; ++i) {
        assert(gate.OnFrame(1920, 1088, false) == Step::Skip);
        assert(!gate.ReportUnsupported());
    }
    // A listed size again: set the ring up right away (no failure backoff).
    assert(gate.OnFrame(1280, 720, false) == Step::Publish);
    assert(!gate.ReportUnsupported());
    // A later unsupported size is a new run: log it again.
    assert(gate.OnFrame(640, 480, true) == Step::TearDownAndSkip);
    assert(gate.ReportUnsupported());
}

void SessionStartsSmallTests() {
    PublishGate gate;
    // A session that starts at 1080p sets the ring up at 1080p.
    assert(gate.OnFrame(1920, 1080, false) == Step::Publish);
    assert(!gate.ReportUnsupported());
    assert(gate.OnFrame(1920, 1080, true) == Step::Publish);
    // Bad sizes never publish, and log once per run.
    PublishGate bad;
    assert(bad.OnFrame(0, 0, false) == Step::Skip);
    assert(bad.ReportUnsupported());
    assert(bad.OnFrame(-3840, 2160, false) == Step::Skip);
    assert(!bad.ReportUnsupported());
    assert(bad.OnFrame(3840, 2176, false) == Step::Skip);
}

void FailureBackoffTests() {
    PublishGate gate;
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    // Setting the ring up failed: the next kRetryFrames listed-size frames are
    // dropped without another attempt.
    gate.OnFailure();
    for (uint32_t i = 0; i < PublishGate::kRetryFrames; ++i) {
        assert(gate.OnFrame(3840, 2160, false) == Step::Skip);
        assert(!gate.ReportUnsupported());
    }
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    // It failed again: wait again.
    gate.OnFailure();
    assert(gate.OnFrame(3840, 2160, false) == Step::Skip);

    // A failed Recreate backs off the same way, and the next attempt is a
    // fresh set-up, not another Recreate.
    PublishGate re;
    assert(re.OnFrame(3840, 2160, true) == Step::Publish);
    assert(re.OnFrame(1920, 1080, true) == Step::Recreate);
    re.OnFailure();
    for (uint32_t i = 0; i < PublishGate::kRetryFrames; ++i) {
        assert(re.OnFrame(1920, 1080, false) == Step::Skip);
    }
    assert(re.OnFrame(1920, 1080, false) == Step::Publish);

    // Frames of an unlisted size do not count toward the wait.
    PublishGate other;
    other.OnFailure();
    for (int i = 0; i < 1000; ++i) assert(other.OnFrame(1920, 1088, false) == Step::Skip);
    for (uint32_t i = 0; i < PublishGate::kRetryFrames; ++i) {
        assert(other.OnFrame(3840, 2160, false) == Step::Skip);
    }
    assert(other.OnFrame(3840, 2160, false) == Step::Publish);
}

}  // namespace

int main() {
    FourKTests();
    RingSizeTests();
    SizeChangeTests();
    UnsupportedSizeTests();
    SessionStartsSmallTests();
    FailureBackoffTests();
    return 0;
}
