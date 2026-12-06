#pragma once

// The deadline of one logical read in receiver.exe. C++ standard headers only;
// tested by tests/read_deadline_test.cpp.
//
// A read ends when no byte has arrived for idle_ms, or when cap_ms has passed
// since it began, whichever comes first. So a large keyframe that keeps
// arriving in pieces (a 4K IDR over a slow Wi-Fi link) is not taken for a
// stalled link, and a link that trickles forever still ends. With
// idle_ms == cap_ms it is the old fixed deadline. Times are milliseconds on
// one steady clock.
#include <algorithm>
#include <cstdint>

namespace read_deadline {

class ReadDeadline final {
public:
    ReadDeadline(int64_t now_ms, int64_t idle_ms, int64_t cap_ms) noexcept
        : start_ms_(now_ms), last_progress_ms_(now_ms), idle_ms_(idle_ms), cap_ms_(cap_ms) {}

    // Bytes arrived at now_ms.
    void OnProgress(int64_t now_ms) noexcept {
        last_progress_ms_ = std::max(last_progress_ms_, now_ms);
    }

    bool Expired(int64_t now_ms) const noexcept { return RemainingMs(now_ms) == 0; }

    // Milliseconds left before the read ends; 0 once it has.
    int64_t RemainingMs(int64_t now_ms) const noexcept {
        const int64_t end_ms = std::min(last_progress_ms_ + idle_ms_, start_ms_ + cap_ms_);
        return std::max<int64_t>(end_ms - now_ms, 0);
    }

private:
    int64_t start_ms_;
    int64_t last_progress_ms_;
    int64_t idle_ms_;
    int64_t cap_ms_;
};

}  // namespace read_deadline
