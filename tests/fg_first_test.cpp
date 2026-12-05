// fg_first_test.cpp - FP1 (LR125): the first in-between frame on the timetable.
// A model of fg_present_thread_main's non-clock path: pairs handed over every
// interval (with jitter), the thread waking d ms after each hand-off, waits
// overshooting by a little (and skipped under 0.2 ms, as fg_wait_until does),
// and the gaps between shown frames measured by slot - old timing against new.
#include "fg_first.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace mgpu::fg_first;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct result
{
    double slot[8] = {};     // mean gap before each slot (0 = real frame, 1.. = in-between frames)
    double spread_pct = 0;   // longest minus shortest slot, % of the mean gap
    double latency = 0;      // mean ms from hand-off to the real frame on screen
    double offset = 0;       // the last offset used
};

// ng in-between frames per pair; interval ms; d_mean/d_jit: wake-up delay;
// over: timer overshoot; ajit: hand-off jitter; on: FP1.
static result run(unsigned ng, double interval, double d_mean, double d_jit, double over, double ajit, bool on,
                  unsigned pairs = 4000, unsigned seed = 7, double late_every = 0.0)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    params p;
    est e;
    const double step = interval / (double)(ng + 1u);
    std::vector<double> shown;              // times frames reached the screen
    std::vector<unsigned> kind;             // slot of each
    double now = 0.0, lat = 0.0;
    result r;
    for (unsigned k = 0; k < pairs; ++k)
    {
        double t0 = (double)k * interval + ajit * u(rng);
        if (late_every > 0.0 && k % (unsigned)late_every == 0u && k > 0) t0 += step * 1.5;   // a late hand-off now and then
        double t = (now > t0 ? now : t0) + d_mean + d_jit * u(rng);   // the thread has the pair
        const double d = t - t0;
        e.add(d, step, p);
        const double off = on ? e.offset(step, p) : 0.0;
        r.offset = off;
        auto wait_to = [&](double target) {
            const double w = target - t;
            if (w > 0.2) t = target + over * (0.5 + 0.5 * u(rng));   // timer wakes a little late
        };
        for (unsigned i = 0; i < ng; ++i)
        {
            if (i > 0u || off > 0.0) wait_to(t0 + due(i, step, off));
            shown.push_back(t); kind.push_back(i + 1u);
            t += 0.15;                                              // the present call itself
        }
        wait_to(t0 + due(ng, step, off));
        shown.push_back(t); kind.push_back(0u);
        lat += t - t0;
        t += 0.15;
        now = t;
    }
    double sum[8] = {}; unsigned cnt[8] = {};
    for (size_t i = 200; i < shown.size(); ++i)                    // skip the warm-up
    { sum[kind[i]] += shown[i] - shown[i - 1]; ++cnt[kind[i]]; }
    double mn = 1e9, mx = -1e9, tot = 0; unsigned tn = 0;
    for (unsigned s = 0; s <= ng; ++s)
    {
        r.slot[s] = cnt[s] ? sum[s] / cnt[s] : 0.0;
        if (r.slot[s] < mn) mn = r.slot[s];
        if (r.slot[s] > mx) mx = r.slot[s];
        tot += sum[s]; tn += cnt[s];
    }
    const double mean = tn ? tot / tn : 1.0;
    r.spread_pct = 100.0 * (mx - mn) / mean;
    r.latency = lat / pairs;
    return r;
}

static void test_estimator()
{
    params p;
    est e;
    CHECK(e.offset(6.25, p) == 0.0);                 // nothing measured
    for (int i = 0; i < 7; ++i) e.add(1.0, 6.25, p);
    CHECK(e.offset(6.25, p) == 0.0);                 // still warming up (8 needed)
    e.add(1.0, 6.25, p);
    CHECK(std::fabs(e.offset(6.25, p) - 1.0) < 1e-9);   // steady 1 ms: offset 1 ms
    e.add(20.0, 6.25, p);                            // a late hand-off: not a wake-up time
    CHECK(e.late == 1 && std::fabs(e.mean - 1.0) < 1e-9);
    est big; for (int i = 0; i < 50; ++i) big.add(5.0, 6.25, p);
    CHECK(std::fabs(big.offset(6.25, p) - 3.0) < 1e-9);  // capped at 3 ms
    CHECK(std::fabs(big.offset(4.0, p) - 2.0) < 1e-9);   // ... and at half a step (6x at 40 fps)
    est j; for (int i = 0; i < 200; ++i) j.add(i % 2 ? 1.5 : 0.5, 6.25, p);
    CHECK(j.offset(6.25, p) > 1.4 && j.offset(6.25, p) < 2.2);   // mean 1 + 2 x spread 0.5
    est bad; bad.add(-1.0, 6.25, p); bad.add(1.0, 0.0, p); bad.add(NAN, 6.25, p);
    CHECK(bad.n == 0);                               // impossible samples ignored
    CHECK(due(0, 6.25, 1.0) == 1.0 && due(3, 6.25, 1.0) == 19.75);
}

static void test_pairs()
{
    // RoboCop 4x at 40 fps, vsync off: ~0.9 ms from hand-off to frame 0
    const result o = run(3, 25.0, 0.9, 0.3, 0.1, 0.5, false);
    const result n = run(3, 25.0, 0.9, 0.3, 0.1, 0.5, true);
    std::printf("  4x, wake 0.9 ms: old slots real %.2f gen1 %.2f gen2 %.2f gen3 %.2f spread %.1f%% lat %.2f | "
                "new real %.2f gen1 %.2f gen2 %.2f gen3 %.2f spread %.1f%% lat %.2f (offset %.2f)\n",
                o.slot[0], o.slot[1], o.slot[2], o.slot[3], o.spread_pct, o.latency,
                n.slot[0], n.slot[1], n.slot[2], n.slot[3], n.spread_pct, n.latency, n.offset);
    CHECK(o.slot[1] - o.slot[2] > 1.2);              // the old pattern: gen1 long, gen2 short
    CHECK(o.spread_pct > 18.0);
    CHECK(n.spread_pct < 6.0);                       // the new timing: even
    CHECK(std::fabs(n.slot[1] - n.slot[2]) < 0.35);
    CHECK(n.latency - o.latency < 1.6);              // costs about the offset
    CHECK(n.offset > 0.9 && n.offset <= 3.0);

    // vsync on: a bigger and wider delay (RoboCop: 7.5 / 5.4 ms)
    const result ov = run(3, 25.0, 1.3, 0.8, 0.1, 0.5, false);
    const result nv = run(3, 25.0, 1.3, 0.8, 0.1, 0.5, true);
    std::printf("  4x, wake 1.3+-0.8 ms: old spread %.1f%%, new %.1f%% (offset %.2f, +%.2f ms latency)\n",
                ov.spread_pct, nv.spread_pct, nv.offset, nv.latency - ov.latency);
    CHECK(nv.spread_pct < ov.spread_pct * 0.4);

    // 3x: already close to even; must not get worse
    const result o3 = run(2, 25.0, 0.3, 0.2, 0.1, 0.5, false);
    const result n3 = run(2, 25.0, 0.3, 0.2, 0.1, 0.5, true);
    CHECK(n3.spread_pct <= o3.spread_pct + 1.0);

    // 6x at 40 fps (step 3.6 ms): the cap keeps the present thread free before the next pair
    const result n6 = run(5, 25.0, 0.9, 0.3, 0.1, 0.5, true);
    CHECK(n6.offset <= 3.6 * 0.5 + 1e-9);
    CHECK(n6.spread_pct < 8.0);

    // a thread that wakes at once: no offset worth having, timing as before
    const result z = run(3, 25.0, 0.0, 0.0, 0.1, 0.5, true);
    CHECK(z.offset < 0.05);

    // late hand-offs every 50 pairs do not drag the offset up
    const result l = run(3, 25.0, 0.9, 0.3, 0.1, 0.5, true, 4000, 7, 50.0);
    CHECK(l.offset < 1.8);
    CHECK(l.spread_pct < 8.0);

    // 2x (one in-between frame) also evens out
    const result o2 = run(1, 20.0, 0.9, 0.3, 0.1, 0.5, false);
    const result n2 = run(1, 20.0, 0.9, 0.3, 0.1, 0.5, true);
    CHECK(n2.spread_pct < o2.spread_pct);
}

// LR127 (FP3): what LR126's FP2 measured at 3x - the thread wakes at once
// (0.03 ms) but every timed wait wakes ~0.3 ms late, and frame 0 never waits:
// the gap after it comes out long. Precise waits (~0.02 ms late) even it out.
static void test_precise_waits()
{
    const result o3 = run(2, 25.0, 0.03, 0.01, 0.6, 0.3, false);   // over 0.6 -> 0.3 average late (uniform 0.5..1 x)
    const result n3 = run(2, 25.0, 0.03, 0.01, 0.04, 0.3, false);
    std::printf("  3x, timer 0.3 ms late vs 0.02: gen1 %.2f gen2 %.2f -> gen1 %.2f gen2 %.2f (spread %.1f%% -> %.1f%%)\n",
                o3.slot[1], o3.slot[2], n3.slot[1], n3.slot[2], o3.spread_pct, n3.spread_pct);
    CHECK(o3.slot[2] - o3.slot[1] > 0.3);           // the LR126 3x pattern: gen2 long
    CHECK(n3.spread_pct < o3.spread_pct * 0.3);     // precise waits even it
}

int main()
{
    test_estimator();
    test_pairs();
    test_precise_waits();
    std::printf("fg_first_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
