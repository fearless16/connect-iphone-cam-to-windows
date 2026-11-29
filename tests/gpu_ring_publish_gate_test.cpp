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

void SizeChangeTests() {
    PublishGate gate;
    assert(gate.OnFrame(3840, 2160, true) == Step::Publish);
    // The phone switched to Portrait while the ring is live: take it down once
    // and log once.
    assert(gate.OnFrame(2160, 3840, true) == Step::TearDownAndSkip);
    assert(gate.ReportUnsupported());
    // Ring is down now: keep dropping, and do not log again.
    for (int i = 0; i < 600; ++i) {
        assert(gate.OnFrame(2160, 3840, false) == Step::Skip);
        assert(!gate.ReportUnsupported());
    }
    // Back to 4K landscape: set the ring up again right away (no failure backoff).
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    assert(!gate.ReportUnsupported());
    // A later switch to 1080p is a new run: log it again.
    assert(gate.OnFrame(1920, 1080, true) == Step::TearDownAndSkip);
    assert(gate.ReportUnsupported());
    assert(gate.OnFrame(1280, 720, false) == Step::Skip);
    assert(!gate.ReportUnsupported());
}

void SessionStartsSmallTests() {
    PublishGate gate;
    // A session that starts at 1080p never sets the ring up, and logs once.
    assert(gate.OnFrame(1920, 1080, false) == Step::Skip);
    assert(gate.ReportUnsupported());
    assert(gate.OnFrame(1920, 1080, false) == Step::Skip);
    assert(!gate.ReportUnsupported());
    // Bad sizes never publish.
    assert(gate.OnFrame(0, 0, false) == Step::Skip);
    assert(gate.OnFrame(-3840, 2160, false) == Step::Skip);
    assert(gate.OnFrame(3840, 2176, false) == Step::Skip);  // coded size, not visible size
}

void FailureBackoffTests() {
    PublishGate gate;
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    // Setting the ring up failed: the next kRetryFrames 4K frames are dropped
    // without another attempt.
    gate.OnFailure();
    for (uint32_t i = 0; i < PublishGate::kRetryFrames; ++i) {
        assert(gate.OnFrame(3840, 2160, false) == Step::Skip);
        assert(!gate.ReportUnsupported());
    }
    assert(gate.OnFrame(3840, 2160, false) == Step::Publish);
    // It failed again: wait again.
    gate.OnFailure();
    assert(gate.OnFrame(3840, 2160, false) == Step::Skip);

    // Frames of another size do not count toward the wait.
    PublishGate other;
    other.OnFailure();
    for (int i = 0; i < 1000; ++i) assert(other.OnFrame(1920, 1080, false) == Step::Skip);
    for (uint32_t i = 0; i < PublishGate::kRetryFrames; ++i) {
        assert(other.OnFrame(3840, 2160, false) == Step::Skip);
    }
    assert(other.OnFrame(3840, 2160, false) == Step::Publish);
}

}  // namespace

int main() {
    FourKTests();
    SizeChangeTests();
    SessionStartsSmallTests();
    FailureBackoffTests();
    return 0;
}
