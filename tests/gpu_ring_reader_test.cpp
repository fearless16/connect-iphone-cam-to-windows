#include <cassert>
#include <cstdint>

#include "gpu_ring_reader.h"

namespace {

using gpu_ring::PlanDrain;

void NothingReadyTests() {
    // A freshly created ring: every slot still has sequence 0.
    const uint64_t fresh[4] = {0, 0, 0, 0};
    const uint64_t none[4] = {0, 0, 0, 0};
    auto plan = PlanDrain(fresh, none, 4, 0);
    assert(plan.ready_mask == 0);
    assert(plan.newest_slot == -1);

    // Everything already taken.
    const uint64_t seq[4] = {5, 6, 3, 4};
    plan = PlanDrain(seq, seq, 4, 6);
    assert(plan.ready_mask == 0);
    assert(plan.newest_slot == -1);

    // Bad input never reports a slot.
    assert(PlanDrain(nullptr, none, 4, 0).newest_slot == -1);
    assert(PlanDrain(fresh, nullptr, 4, 0).newest_slot == -1);
    assert(PlanDrain(fresh, none, 0, 0).newest_slot == -1);
    assert(PlanDrain(fresh, none, 33, 0).newest_slot == -1);
}

void OneFramePerTickTests() {
    // Steady state: one new frame since the last OBS frame.
    const uint64_t seq[4] = {9, 6, 7, 8};
    const uint64_t taken[4] = {5, 6, 7, 8};
    const auto plan = PlanDrain(seq, taken, 4, 8);
    assert(plan.ready_mask == 0b0001);
    assert(plan.newest_slot == 0);
    assert(plan.newest_sequence == 9);
}

void BacklogTests() {
    // Two frames arrived between OBS frames: both must be handed back, only
    // the newest is shown.
    const uint64_t two[4] = {9, 10, 7, 8};
    const uint64_t taken[4] = {5, 6, 7, 8};
    auto plan = PlanDrain(two, taken, 4, 8);
    assert(plan.ready_mask == 0b0011);
    assert(plan.newest_slot == 1);
    assert(plan.newest_sequence == 10);

    // Attaching mid-session (nothing taken): every published slot is pending
    // and must be drained, or the producer stays stuck on them.
    const uint64_t full[4] = {13, 14, 11, 12};
    const uint64_t none[4] = {0, 0, 0, 0};
    plan = PlanDrain(full, none, 4, 0);
    assert(plan.ready_mask == 0b1111);
    assert(plan.newest_slot == 1);
    assert(plan.newest_sequence == 14);

    // Only two slots ever written so far.
    const uint64_t partial[4] = {1, 2, 0, 0};
    plan = PlanDrain(partial, none, 4, 0);
    assert(plan.ready_mask == 0b0011);
    assert(plan.newest_slot == 1);
}

void MissedSlotTests() {
    // Slot 0 (sequence 9) could not be acquired while slot 1 (sequence 10)
    // was taken and shown. Slot 0 stays ready and is retried, but is handed
    // back unshown: it is older than the frame on screen.
    const uint64_t seq[4] = {9, 10, 7, 8};
    const uint64_t taken[4] = {5, 10, 7, 8};
    auto plan = PlanDrain(seq, taken, 4, 10);
    assert(plan.ready_mask == 0b0001);
    assert(plan.newest_slot == -1);

    // A newer frame arrived meanwhile in slot 2: both drain, slot 2 shows.
    const uint64_t later[4] = {9, 10, 11, 8};
    plan = PlanDrain(later, taken, 4, 10);
    assert(plan.ready_mask == 0b0101);
    assert(plan.newest_slot == 2);
    assert(plan.newest_sequence == 11);
}

void LateAttachTests() {
    using gpu_ring::NewestSequence;
    // OBS attaches to a ring that has frames from long ago: all of them drain,
    // none shows, and the first frame published after attaching shows.
    const uint64_t old[4] = {13, 14, 11, 12};
    const uint64_t none[4] = {0, 0, 0, 0};
    const uint64_t shown = NewestSequence(old, 4);
    assert(shown == 14);
    auto plan = PlanDrain(old, none, 4, shown);
    assert(plan.ready_mask == 0b1111);
    assert(plan.newest_slot == -1);

    const uint64_t fresh[4] = {15, 14, 11, 12};
    plan = PlanDrain(fresh, old, 4, shown);
    assert(plan.ready_mask == 0b0001);
    assert(plan.newest_slot == 0);

    assert(NewestSequence(none, 4) == 0);
    assert(NewestSequence(nullptr, 4) == 0);
    assert(NewestSequence(old, 33) == 0);
}

void SessionTests() {
    using gpu_ring::ProducerSession;
    using gpu_ring::SameSession;
    const ProducerSession attached{1234, 2};
    assert(SameSession(attached, ProducerSession{1234, 2}));
    // The receiver re-created its ring (new decoder device).
    assert(!SameSession(attached, ProducerSession{1234, 3}));
    // A new receiver process that happens to reuse the generation number.
    assert(!SameSession(attached, ProducerSession{5678, 2}));
    // Never attached.
    assert(!SameSession(ProducerSession{}, ProducerSession{1234, 1}));
}

}  // namespace

int main() {
    NothingReadyTests();
    OneFramePerTickTests();
    BacklogTests();
    MissedSlotTests();
    LateAttachTests();
    SessionTests();
    return 0;
}
