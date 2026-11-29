#include <cassert>
#include <cstdint>

#include "obs_decoder_cap.h"

namespace {

void NarrowMaskTests() {
    // 16 CPUs: the lowest two.
    static_assert(NarrowAffinityMask(0xFFFF, 2) == 0x3);
    // Gaps in the mask: the lowest two CPUs that are present.
    static_assert(NarrowAffinityMask(0b1010'0100, 2) == 0b0010'0100);
    // Already narrow enough: unchanged, so the caller does nothing.
    static_assert(NarrowAffinityMask(0x3, 2) == 0x3);
    static_assert(NarrowAffinityMask(0x8, 2) == 0x8);
    static_assert(NarrowAffinityMask(0, 2) == 0);
    // The top CPU of a 64-CPU group.
    static_assert(NarrowAffinityMask(0x8000'0000'0000'0000ull, 2) == 0x8000'0000'0000'0000ull);
    static_assert(NarrowAffinityMask(~0ull, 2) == 0x3);
    static_assert(NarrowAffinityMask(~0ull, 1) == 0x1);
    assert(NarrowAffinityMask(0xF0, ObsDecoderThreadCap::kCpus) == 0x30);
}

void TimingTests() {
    ObsDecoderThreadCap cap;
    // No client: nothing to do, frames change nothing.
    assert(!cap.Active());
    assert(!cap.OnFrameSent(1'000));
    assert(!cap.RestoreDue(100'000'000));

    // A client connects: narrowing waits for its first frame.
    cap.Arm();
    assert(cap.Active());
    assert(!cap.Holding());
    assert(!cap.RestoreDue(100'000'000));
    assert(cap.OnFrameSent(5'000'000));
    assert(cap.Holding());
    // Only the first frame narrows.
    assert(!cap.OnFrameSent(5'016'667));

    // Restore exactly when the hold runs out, not before.
    assert(!cap.RestoreDue(5'000'000 + ObsDecoderThreadCap::kHoldUs - 1));
    assert(cap.RestoreDue(5'000'000 + ObsDecoderThreadCap::kHoldUs));
    cap.Release();
    assert(!cap.Active());
    assert(!cap.RestoreDue(100'000'000));
    assert(!cap.OnFrameSent(100'000'000));

    // A replaced client re-arms; the new hold starts at its own first frame.
    cap.Arm();
    assert(cap.OnFrameSent(7'000'000));
    cap.Arm();
    assert(!cap.Holding());
    assert(!cap.RestoreDue(7'000'000 + ObsDecoderThreadCap::kHoldUs));
    assert(cap.OnFrameSent(8'000'000));
    assert(!cap.RestoreDue(8'000'000 + ObsDecoderThreadCap::kHoldUs - 1));
    assert(cap.RestoreDue(8'000'000 + ObsDecoderThreadCap::kHoldUs));

    // Narrowing not needed or failed: released before any hold.
    cap.Arm();
    cap.Release();
    assert(!cap.OnFrameSent(9'000'000));
}

}  // namespace

int main() {
    NarrowMaskTests();
    TimingTests();
    return 0;
}
