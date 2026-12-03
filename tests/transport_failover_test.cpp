#include <cassert>
#include <cstdint>

#include "transport_failover.h"

using transport_failover::Policy;
using transport_failover::Transport;
using transport_failover::kFlapWindowMs;
using transport_failover::kUsbRestMs;

int main() {
    {   // USB first. A failed attempt goes straight to Wi-Fi, then USB again
        // after a wait, so a phone that is plugged in is picked up.
        Policy p;
        assert(p.Next(0, true) == Transport::Usb);
        assert(!p.OnAttemptFailed(Transport::Usb));
        assert(p.Next(0, true) == Transport::WiFi);
        assert(p.OnAttemptFailed(Transport::WiFi));
        assert(p.Next(1'000, true) == Transport::Usb);
    }
    {   // One USB loss after good video: try USB once more (app relaunch, replug).
        Policy p;
        p.OnSessionEnded(Transport::Usb, 10'000, 5'000, false);
        assert(p.Next(10'250, true) == Transport::Usb);
        // The cable is really out: Wi-Fi at once, no wait.
        assert(!p.OnAttemptFailed(Transport::Usb));
        assert(p.Next(10'300, true) == Transport::WiFi);
    }
    {   // 2 December: USB is lost, comes back, and is lost again 17 s later.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 0, 96'343, false);
        assert(p.Next(250, true) == Transport::Usb);
        p.OnSessionEnded(Transport::Usb, 17'000, 300, false);
        assert(p.Next(17'250, true) == Transport::WiFi);
        // A Wi-Fi session that ends during the rest stays on Wi-Fi.
        p.OnSessionEnded(Transport::WiFi, 30'000, 800, false);
        assert(p.Next(30'250, true) == Transport::WiFi);
        // USB is the fallback even while it rests.
        assert(!p.OnAttemptFailed(Transport::WiFi));
        assert(p.Next(30'300, true) == Transport::Usb);
        assert(p.OnAttemptFailed(Transport::Usb));
        assert(p.Next(31'300, true) == Transport::WiFi);
        // After the rest, USB first again.
        Policy q;
        q.OnSessionEnded(Transport::Usb, 0, 0, false);
        assert(q.Next(kUsbRestMs - 1, true) == Transport::WiFi);
        assert(q.Next(kUsbRestMs, true) == Transport::Usb);
    }
    {   // USB accepted the connection but carried no video: Wi-Fi at once.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 4'000, 0, false);
        assert(p.Next(4'250, true) == Transport::WiFi);
    }
    {   // The link went silent mid-stream (hung Apple USB service): Wi-Fi at once,
        // and USB still backs it up.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 8'000, 5'000, true);
        assert(p.Next(8'250, true) == Transport::WiFi);
        assert(!p.OnAttemptFailed(Transport::WiFi));
        assert(p.Next(8'300, true) == Transport::Usb);
    }
    {   // A stalled Wi-Fi session says nothing about USB.
        Policy p;
        p.OnSessionEnded(Transport::WiFi, 8'000, 5'000, true);
        assert(p.Next(8'250, true) == Transport::Usb);
    }
    {   // USB rests, but Wi-Fi connects and carries nothing: USB at once, not
        // 15 dead Wi-Fi sessions in a row. If USB is dead too, they alternate.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 4'000, 0, false);
        assert(p.Next(4'250, true) == Transport::WiFi);
        p.OnSessionEnded(Transport::WiFi, 8'250, 0, false);
        assert(p.Next(8'500, true) == Transport::Usb);
        p.OnSessionEnded(Transport::Usb, 12'500, 0, true);
        assert(p.Next(12'750, true) == Transport::WiFi);
    }
    {   // Wi-Fi goes silent mid-stream while USB rests: USB at once.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 0, 5'000, true);
        assert(p.Next(250, true) == Transport::WiFi);
        p.OnSessionEnded(Transport::WiFi, 20'000, 900, true);
        assert(p.Next(20'250, true) == Transport::Usb);
    }
    {   // No Wi-Fi standby: never rest USB, only search Wi-Fi after USB failed.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 0, 0, true);
        assert(p.Next(250, false) == Transport::Usb);
        assert(p.Next(250, true) == Transport::WiFi);
        assert(!p.OnAttemptFailed(Transport::Usb));
        assert(p.Next(300, false) == Transport::WiFi);
    }
    {   // Two losses far apart are not flapping.
        Policy p;
        p.OnSessionEnded(Transport::Usb, 0, 100, false);
        p.OnSessionEnded(Transport::Usb, kFlapWindowMs + 1, 100, false);
        assert(p.Next(kFlapWindowMs + 2, true) == Transport::Usb);
    }
    {   // A session in between resets the failed-attempt state.
        Policy p;
        assert(!p.OnAttemptFailed(Transport::Usb));
        p.OnSessionEnded(Transport::WiFi, 500, 60, false);
        assert(p.Next(600, true) == Transport::Usb);
        assert(!p.OnAttemptFailed(Transport::Usb));
    }
    return 0;
}
