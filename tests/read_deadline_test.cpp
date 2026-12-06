#include <cassert>
#include <cstdint>

#include "read_deadline.h"

using read_deadline::ReadDeadline;

int main() {
    {   // No progress at all: the read ends after the idle time.
        const ReadDeadline d(1'000, 2'000, 10'000);
        assert(!d.Expired(1'000));
        assert(!d.Expired(2'999));
        assert(d.Expired(3'000));
        assert(d.RemainingMs(1'500) == 1'500);
        assert(d.RemainingMs(3'500) == 0);
    }
    {   // Progress extends the read: a large keyframe that keeps arriving in
        // pieces is not a stalled link, even past the idle time in total.
        ReadDeadline d(0, 2'000, 10'000);
        d.OnProgress(1'500);
        assert(!d.Expired(3'000));
        d.OnProgress(3'000);
        assert(!d.Expired(4'999));
        assert(d.RemainingMs(4'000) == 1'000);
        assert(d.Expired(5'000));
    }
    {   // The cap still ends a read that trickles forever.
        ReadDeadline d(0, 2'000, 10'000);
        for (int64_t t = 1'000; t < 10'000; t += 1'000) {
            d.OnProgress(t);
            assert(!d.Expired(t));
        }
        d.OnProgress(9'900);
        assert(d.RemainingMs(9'950) == 50);
        assert(d.Expired(10'000));
    }
    {   // idle == cap is the old fixed deadline: progress changes nothing.
        ReadDeadline d(0, 5'000, 5'000);
        d.OnProgress(4'000);
        assert(!d.Expired(4'999));
        assert(d.Expired(5'000));
    }
    {   // A clock reading older than the last progress never moves it back.
        ReadDeadline d(0, 2'000, 10'000);
        d.OnProgress(1'800);
        d.OnProgress(1'000);
        assert(!d.Expired(3'700));
        assert(d.Expired(3'800));
    }
    return 0;
}
