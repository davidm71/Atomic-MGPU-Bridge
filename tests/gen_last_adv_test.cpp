// gen_last_adv_test.cpp - GL1 (LR136): the last in-between frame's advance.
// The unit checks, then a model of the two states PD1 found (RoboCop 40 x 4):
// groups every T = 23.8 ms, in-between frames at 0, s, 2s (s = T/4), the real
// frame at 3s. The next frame's neural job starts at  T - its length  after the
// group starts and runs 8.5 ms alone, plus 2 ms for every frame drawn while it
// runs (the collisions that make the bad state). A last in-between frame sent
// inside the job's run counts as a collision. Without the advance the model
// stays in whichever state it starts in; with it, a bad start is pulled into
// the good state, where the advance stops growing. The signal is fed with a
// 10-group delay, as PD1's 0.25 s.
#include "gen_last_adv.hpp"
#include <cmath>
#include <cstdio>
#include <deque>

using namespace mgpu::gen_last;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct result { double adv_end, adv_max, start_end; unsigned collide_last100; double dur_end; };

static result run(bool on, double start_len, unsigned groups = 1200, double max_ms = 1.5)
{
    const double T = 23.8, s = T / 4.0;
    params p; p.max_ms = max_ms;
    ctl c;
    double len = start_len;             // the job's length in the group before
    std::deque<double> lag;
    result r{};
    unsigned collide_window = 0;
    for (unsigned g = 0; g < groups; ++g)
    {
        const double start = T - len;                         // the next job's start, ms after this group's start
        const double last_due = on ? due_last(2.0 * s, s, s, c.adv) : 2.0 * s;
        const double sends[4] = { 0.0, s, last_due, 3.0 * s };
        // The job overlaps sends at or after its start, within its run (the next group's first
        // frame comes at T, after it has ended by construction).
        double run_len = 8.5;
        bool last_hit = false;
        for (int k = 0; k < 4; ++k)
            if (sends[k] >= start - 0.05 && sends[k] < start + run_len) { run_len += 2.0; if (k == 2) last_hit = true; }
        len = run_len;
        lag.push_back(start - last_due);                     // x: job start after the last in-between frame's call
        if (lag.size() > 10) { c.add(lag.front()); lag.pop_front(); }
        if (on) c.update(p);
        if (g >= groups - 100 && last_hit) ++collide_window;
        if (c.adv > r.adv_max) r.adv_max = c.adv;
        r.start_end = start; r.dur_end = len;
    }
    r.adv_end = c.adv;
    r.collide_last100 = collide_window;
    return r;
}

int main()
{
    // 1. Unit: the median, the moves, the limits, the window.
    {
        ctl c; params p;
        for (int i = 0; i < 4; ++i) c.add(-1.0);
        CHECK(c.update(p) == 0.0);                          // fewer than 5 samples: no move
        c.add(-1.0);
        CHECK(std::fabs(c.update(p) - 0.05) < 1e-12);     // below the margin: grows
        for (int i = 0; i < 100; ++i) c.update(p);
        CHECK(std::fabs(c.adv - 1.5) < 1e-12 && c.at_max > 0);   // capped
        for (int i = 0; i < 15; ++i) c.add(1.5);           // between margin and margin + relax: holds
        const double held = c.adv;
        c.update(p);
        CHECK(c.adv == held);
        for (int i = 0; i < 15; ++i) c.add(3.0);           // above: shrinks
        for (int i = 0; i < 100; ++i) c.update(p);
        CHECK(c.adv == 0.0);
        CHECK(c.samples == 35 && c.before == 5 && c.x_lo == -1.0 && c.x_hi == 3.0);
        c.clear_window();
        CHECK(c.samples == 0 && c.groups == 0 && c.adv == 0.0 && c.n == 15);
        c.add(std::nan(""));
        CHECK(c.samples == 0);
        c.restart();
        CHECK(c.n == 0 && c.adv == 0.0);
        // median with an outlier and an even count
        ctl m; for (double v : { 5.0, 1.0, 100.0, 2.0 }) m.add(v);
        CHECK(std::fabs(m.median() - 3.5) < 1e-12);
        // due_last: never earlier than half a step after the frame before.
        CHECK(std::fabs(due_last(12.0, 6.0, 6.0, 1.5) - 10.5) < 1e-12);
        CHECK(std::fabs(due_last(12.0, 6.0, 6.0, 5.0) - 9.0) < 1e-12);
        CHECK(std::fabs(due_last(12.0, 6.0, 6.0, -1.0) - 12.0) < 1e-12);
    }
    // 2. The model: good start stays good, off and on.
    {
        result off = run(false, 8.5), on = run(true, 8.5);
        std::printf("good start: off collide %u/100 len %.1f | on collide %u/100 len %.1f adv end %.2f max %.2f\n",
                    off.collide_last100, off.dur_end, on.collide_last100, on.dur_end, on.adv_end, on.adv_max);
        CHECK(off.collide_last100 == 0 && on.collide_last100 == 0);
        CHECK(on.adv_end == 0.0);
    }
    // 3. Bad start: without the advance it stays bad; with it, it recovers and relaxes.
    {
        result off = run(false, 12.5), on = run(true, 12.5);
        std::printf("bad start:  off collide %u/100 len %.1f | on collide %u/100 len %.1f adv end %.2f max %.2f start %.2f\n",
                    off.collide_last100, off.dur_end, on.collide_last100, on.dur_end, on.adv_end, on.adv_max, on.start_end);
        CHECK(off.collide_last100 == 100 && off.dur_end > 10.0);
        CHECK(on.collide_last100 == 0 && on.dur_end < 11.0);
        CHECK(on.adv_max > 0.0 && on.adv_max <= 1.5);
        CHECK(on.adv_end <= 0.8);                           // back in the good state: little or no advance kept
    }
    // 4. Too far gone for the limit (a very long job): the advance saturates, never past it.
    {
        result on = run(true, 16.0, 1200, 1.5);
        std::printf("far start:  on collide %u/100 len %.1f adv end %.2f max %.2f\n", on.collide_last100, on.dur_end, on.adv_end, on.adv_max);
        CHECK(on.adv_max <= 1.5 + 1e-12);
    }
    // 5. max 0: never moves.
    {
        result on = run(true, 12.5, 600, 0.0);
        CHECK(on.adv_max == 0.0 && on.collide_last100 == 100);
    }
    std::printf("gen_last_adv_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
