// VH1 (LR275): g++ -std=c++17 -Isrc tests/vector_hold_test.cpp
#include "vector_hold.hpp"
#include <cstdio>
using namespace mgpu::vector_hold;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
int main()
{
    unsigned q = 0;
    const auto ev = [&](unsigned w = 2560, unsigned h = 1440, unsigned f = 34) { return pack(w, h, f, ++q); };
    {   // 007 in play: a new texture each frame, one shape
        counter c; for (unsigned i = 1; i < NEED; ++i) { c.frame(ev(), true); CHECK(!c.ready()); CHECK(c.early() == (i >= EARLY)); }
        c.frame(ev(), true); CHECK(c.ready());
        // ready, but the ring is still being made: a frame without an evaluate must not arm (the texture may be gone)
        const auto w = c.last; c.frame(w, true); CHECK(!c.ready() && !c.early()); c.frame(ev(), true); CHECK(c.ready());
    }
    {   // DLSS stops (menu, loading): the last word stays; nothing is counted from it, and the count ends
        counter c; for (int i = 0; i < 200; ++i) c.frame(ev(), true);
        const auto w = c.last; for (int i = 0; i < 1000; ++i) { c.frame(w, true); CHECK(!c.ready()); } CHECK(c.same == 0);
        c.frame(ev(), true); CHECK(c.same == 1);
    }
    {   // a few frames without one are not a stop
        counter c; for (unsigned i = 0; i < NEED; ++i) { c.frame(ev(), true); const auto w = c.last; c.frame(w, true); } c.frame(ev(), true); CHECK(c.ready());
    }
    {   // dynamic resolution, and two features in turn: never one shape for long enough
        counter c; for (int i = 0; i < 5000; ++i) { c.frame(ev(2560, i % 100 < 50 ? 1440u : 1080u), true); CHECK(!c.ready()); }
        counter d; for (int i = 0; i < 5000; ++i) { d.frame(ev(2560, 1440, i % 2 ? 34 : 10), true); CHECK(!d.early()); }
    }
    {   // the arm would size from another texture, or the format cannot be motion
        counter c; for (int i = 0; i < 1000; ++i) { c.frame(ev(), false); CHECK(!c.early()); }
        counter d; for (int i = 0; i < 1000; ++i) { d.frame(ev(2560, 1440, 41), true); CHECK(!d.early()); }
    }
    {   // nothing yet, nonsense, and the running number's wrap
        counter c; for (int i = 0; i < 1000; ++i) c.frame(0, true); CHECK(!c.ready() && !c.early());
        CHECK(pack(0, 1, 34, 1) == 0 && pack(70000, 1, 34, 1) == 0 && pack(1, 1, 0, 1) == 0 && pack(1, 1, 300, 1) == 0);
        q = 0xFFFFFFu - 100u; counter d; for (unsigned i = 0; i < NEED; ++i) d.frame(ev(), true); CHECK(d.ready());
        const auto s = shape_of(pack(3840, 2160, 116, 7)); CHECK(s.w == 3840 && s.h == 2160 && s.fmt == 116);
    }
    std::printf(bad ? "%d FAILED\n" : "vector_hold: all passed\n", bad); return bad != 0;
}
