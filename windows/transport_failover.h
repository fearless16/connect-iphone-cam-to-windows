#pragma once

// Which way receiver.exe reaches the phone next in its default (automatic)
// mode: USB first, Wi-Fi as the standby. C++ standard headers only (R-ARCH-4);
// tested by tests/transport_failover_test.cpp.
//
// USB that fails outright is the easy case. The one that stops a live stream
// is USB that keeps coming back for a few seconds: each time it is listed
// again it accepts a connection that carries little or no video. A hung Apple
// USB service is as bad: asking it again blocks for about 10 s. So a USB link
// that went silent, delivered nothing, or was lost twice within kFlapWindowMs is
// rested for kUsbRestMs and Wi-Fi is tried first. USB is still tried whenever
// Wi-Fi fails, and a Wi-Fi session that went silent or delivered nothing ends
// the rest, so resting USB can never leave the receiver without a transport.
#include <cstdint>

namespace transport_failover {

enum class Transport { Usb, WiFi };

inline constexpr int64_t kFlapWindowMs = 60'000;
inline constexpr int64_t kUsbRestMs = 60'000;

class Policy final {
public:
    // The transport to try now. Times are milliseconds on one steady clock.
    // Resting USB needs a Wi-Fi address that is already known: searching for one
    // takes seconds that a retry over USB does not.
    Transport Next(int64_t now_ms, bool wifi_ready) const noexcept {
        if (after_failed_attempt_) return next_after_failure_;
        return wifi_ready && now_ms < usb_rested_until_ms_ ? Transport::WiFi : Transport::Usb;
    }

    // Returns true when the caller should wait before the next attempt: both
    // transports have now failed in a row.
    bool OnAttemptFailed(Transport tried) noexcept {
        const bool both_failed = after_failed_attempt_;
        after_failed_attempt_ = !both_failed;
        next_after_failure_ = tried == Transport::Usb ? Transport::WiFi : Transport::Usb;
        return both_failed;
    }

    // `stalled`: the link went silent instead of closing.
    void OnSessionEnded(Transport used, int64_t now_ms, uint64_t frames, bool stalled) noexcept {
        after_failed_attempt_ = false;
        if (used != Transport::Usb) {
            // Wi-Fi is no better: do not hold the video on it, try USB now.
            if (stalled || frames == 0) usb_rested_until_ms_ = INT64_MIN;
            return;
        }
        const bool flapping = lost_before_ && now_ms - last_usb_loss_ms_ <= kFlapWindowMs;
        if (stalled || frames == 0 || flapping) usb_rested_until_ms_ = now_ms + kUsbRestMs;
        lost_before_ = true;
        last_usb_loss_ms_ = now_ms;
    }

private:
    bool after_failed_attempt_ = false;
    Transport next_after_failure_ = Transport::WiFi;
    bool lost_before_ = false;
    int64_t last_usb_loss_ms_ = 0;
    int64_t usb_rested_until_ms_ = INT64_MIN;
};

}  // namespace transport_failover
