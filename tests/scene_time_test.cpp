// LR252 (FW6): the scene time of every shown frame.
#include "scene_time.hpp"
#include "fsr_chain.hpp"
#include <cstdio>
using namespace mgpu::scene_time;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main()
{
    const unsigned long long L = 2000000ull;   // 200 ms at 10 MHz
    unsigned long long prev = 0, own = 5000000000ull, last = 0;
    for (int i = 0; i < 500; ++i)
    {
        const unsigned long long gap = 180000ull + (unsigned long long)(i * 7919 % 90000);   // 18-27 ms, uneven
        own += gap;
        const unsigned long long way = span(own, prev, L);
        CHECK(way == (i == 0 ? 0ull : gap));
        for (unsigned ng = 1; ng <= 5; ++ng)
        {
            unsigned long long t = prev;
            for (unsigned g = 1; g <= ng; ++g)
            {
                const unsigned long long s = at(own, way, (double)g / (ng + 1));
                if (i == 0) { CHECK(s == own); continue; }
                CHECK(s > t && s < own); t = s;                                   // in order, between the two real frames
                const double want = (double)prev + (double)gap * g / (ng + 1); CHECK((double)s - want < 2.0 && want - (double)s < 2.0);
            }
        }
        CHECK(at(own, way, 1.0) == own); CHECK(own > last); last = own; prev = own;
    }
    CHECK(span(own, 0, L) == 0); CHECK(span(0, own, L) == 0); CHECK(span(own, own, L) == 0); CHECK(span(own, own + 5, L) == 0);
    CHECK(span(own, own - L, L) == 0); CHECK(span(own, own - L + 1, L) == L - 1);   // a pause
    CHECK(at(0, 100, 0.5) == 0); CHECK(at(own, 0, 0.25) == own); CHECK(at(own, 1000, -1.0) == own - 1000); CHECK(at(own, 1000, 0.0) == own - 1000);
    {   // LR253 (FT1): AMD gets the interval it fills. Frames recorded in order; the seal of f is read after f's work.
        stamp_log log; unsigned long long cap[400] = {}, t = 90000000ull, last_read = 0; float good = 16.6667f, was = 16.6667f;
        unsigned long long prev = 0, prev_was = 0; int wrong_was = 0;
        for (unsigned f = 1; f < 400; ++f)
        {
            t += f % 50 == 0 ? 400000ull : 180000ull + (f * 7919ull) % 90000ull; cap[f] = t; log.note(f, t);
            if (f > 1 && f % 11 == 0) { last_read = cap[f]; continue; }       // a frame overtaken: sealed, never generated for
            bool v = false;
            const float dt = mgpu::fsr_chain::frame_dt_ms(prev, log.of(f), 10000000ull, good, &v);
            if (prev != 0) { CHECK(v); const float want = (float)((double)(cap[f] - prev) / 10000.0); CHECK(dt - want < 0.001f && want - dt < 0.001f); }
            const float old = mgpu::fsr_chain::frame_dt_ms(prev_was, last_read, 10000000ull, was, &v);   // LR252
            if (prev != 0 && (old - dt > 0.5f || dt - old > 0.5f)) ++wrong_was;
            good = dt; prev = log.of(f); was = old; prev_was = last_read; last_read = cap[f];
        }
        CHECK(wrong_was > 300);                                                 // the fault, reproduced
        CHECK(log.of(399) == cap[399]); CHECK(log.of(399 - 63) == cap[399 - 63]); CHECK(log.of(399 - 64) == 0); CHECK(log.of(400) == 0); CHECK(log.of(0) == 0);
        bool v = true; CHECK(mgpu::fsr_chain::frame_dt_ms(cap[398], log.of(500), 10000000ull, 22.0f, &v) == 22.0f); CHECK(!v);   // not known: the last good one
        CHECK(mgpu::fsr_chain::classify_dt(true, cap[398], log.of(500), false) == mgpu::fsr_chain::dt_reuse::missing_stamp);
        log.clear(); CHECK(log.of(399) == 0);
    }
    printf("scene_time_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
