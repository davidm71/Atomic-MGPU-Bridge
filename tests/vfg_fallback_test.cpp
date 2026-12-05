// LR138 (VF2): when VFG stands in for the chosen frame generator.
#include "vfg_fallback.hpp"
#include <cstdio>

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using mgpu::vfg::fallback;

int main()
{
    const double dt = 1.0 / 40.0;   // 40 game frames a second
    // 1. Vectors all the time: never active.
    {
        fallback f;
        double t = 0.0;
        for (int i = 0; i < 400; ++i, t += dt) CHECK(!f.note(true, t));
        CHECK(!f.active && f.switches_on == 0);
    }
    // 2. No vectors: active after 2 s, not before.
    {
        fallback f;
        double t = 0.0;
        int first = -1;
        for (int i = 0; i < 200; ++i, t += dt)
            if (f.note(false, t) && first < 0) first = i;
        CHECK(f.active && (first == 80 || first == 81) && f.switches_on == 1);   // 80 frames = 2.0 s (float rounding: 81)
        // Vectors back: VFG stays for 5 s, then hands back.
        int back = -1;
        for (int i = 0; i < 400; ++i, t += dt)
            if (f.note(true, t) && back < 0) back = i;
        CHECK(!f.active && (back == 200 || back == 201) && f.switches_off == 1);   // 200 frames = 5.0 s
    }
    // 3. Short gaps either way change nothing: a 1 s gap in vectors, a 3 s return.
    {
        fallback f;
        double t = 0.0;
        for (int i = 0; i < 40; ++i, t += dt) f.note(false, t);    // 1 s without
        for (int i = 0; i < 40; ++i, t += dt) f.note(true, t);
        CHECK(!f.active);
        for (int i = 0; i < 100; ++i, t += dt) f.note(false, t);   // 2.5 s without: on
        CHECK(f.active);
        for (int i = 0; i < 120; ++i, t += dt) f.note(true, t);    // 3 s with
        for (int i = 0; i < 2; ++i, t += dt) f.note(false, t);     // one flicker
        for (int i = 0; i < 120; ++i, t += dt) f.note(true, t);    // 3 s with: the run started over
        CHECK(f.active && f.switches_off == 0);
        for (int i = 0; i < 100; ++i, t += dt) f.note(true, t);    // 5.5 s now
        CHECK(!f.active && f.switches_off == 1);
    }
    // 4. A pause restarts the runs, keeps the state.
    {
        fallback f;
        double t = 0.0;
        for (int i = 0; i < 70; ++i, t += dt) f.note(false, t);    // 1.75 s
        f.pause();
        t += 30.0;
        for (int i = 0; i < 70; ++i, t += dt) f.note(false, t);    // 1.75 s again: not 2 in a row
        CHECK(!f.active);
        for (int i = 0; i < 20; ++i, t += dt) f.note(false, t);
        CHECK(f.active);
        f.pause();
        CHECK(f.active);
    }
    std::printf("vfg_fallback_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
