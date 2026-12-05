// pace_probe_test.cpp - PD1 (LR131): the pacing probe's arithmetic.
// A model of the neural card at the RoboCop 40 x 4 numbers: frames SENT on an
// even 6.25 ms grid, each frame's drawing (0.6 ms) queued on the GPU behind
// whatever the neural stage is running. Without neural work in the way the
// ready gaps are as even as the send gaps; with it, a frame drawn while the
// neural stage runs is ready late and the next one right behind it - the
// screen pattern PresentMon showed. The probe must tell the two apart, and
// its distributions, continuity and windows must behave.
#include "pace_probe.hpp"
#include <cmath>
#include <cstdio>
#include <random>

using namespace mgpu::pace_probe;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct model
{
    double nr_ms = 0.0;        // neural work per group, starting at the group's hand-off (0: none)
    double nr_at = 1.0;        // its start after the hand-off
    double jitter = 0.10;      // send jitter (ms, normal)
    unsigned groups = 2000;
    unsigned seed = 3;
    unsigned overlap_every = 7;   // as the bridge: cycles through the slots
};

static state run(const model &m)
{
    state st;
    std::mt19937 rng(m.seed);
    std::normal_distribution<double> nj(0.0, m.jitter);
    double gpu_free = 0.0;   // the 3D engine is free from here (one engine: in order)
    unsigned long long seq = 0;
    for (unsigned g = 0; g < m.groups; ++g)
    {
        const double t0 = 1000.0 + 25.0 * g;
        const double nr_a = t0 + m.nr_at, nr_b = nr_a + m.nr_ms;   // the neural stage's list for the next frame
        for (unsigned k = 0; k < 4; ++k)
        {
            sample s;
            s.seq = ++seq;
            s.slot = (k == 3) ? 0u : k + 1u;
            s.submit = t0 + 6.25 * k + std::fabs(nj(rng));
            s.call = s.submit + 0.05;
            double start = s.submit > gpu_free ? s.submit : gpu_free;
            // Submitted while the neural list runs: waits for it (normal priority, no preemption in the model).
            double wait_busy = 0.0;
            if (m.nr_ms > 0.0 && start >= nr_a && start < nr_b) { wait_busy = nr_b - start; start = nr_b; }
            s.begin = start + 0.02;
            s.end = s.begin + 0.6;
            gpu_free = s.end;
            if (m.overlap_every && s.seq % m.overlap_every == 0)
            {
                s.has_overlap = true;
                s.wait_busy = wait_busy;
                s.draw_busy = 0.0;
            }
            st.add(s);
        }
    }
    return st;
}

static void print(const char *name, const state &s)
{
    std::printf("%-24s frames %llu | send mean %.2f sd %.2f within1 %.0f%% | ready mean %.2f sd %.2f within1 %.0f%% p5 %.2f p95 %.2f | wait mean %.2f p95 %.2f | busy waits %llu idle %llu\n",
                name, s.frames, s.send_gap.mean(), s.send_gap.sd(), 100 * s.send_gap.within(1.0), s.ready_gap.mean(),
                s.ready_gap.sd(), 100 * s.ready_gap.within(1.0), s.ready_gap.quantile(.05), s.ready_gap.quantile(.95),
                s.wait.mean(), s.wait.quantile(.95), s.wait_nr_busy.n, s.wait_nr_idle.n);
}

int main()
{
    // 1. hist: mean, sd, quantiles, within.
    {
        hist h;
        for (int i = 0; i < 1000; ++i) h.add(6.0 + (i % 2 ? 0.5 : -0.5));
        CHECK(h.n == 1000 && std::fabs(h.mean() - 6.0) < 1e-9 && std::fabs(h.sd() - 0.5) < 1e-6);
        CHECK(std::fabs(h.quantile(0.25) - 5.55) < 0.06 && std::fabs(h.quantile(0.75) - 6.55) < 0.06);
        CHECK(h.within(1.0) > 0.99 && h.within(0.3) < 0.01);
        h.add(-1.0); h.add(80.0);
        CHECK(h.under == 1 && h.over == 1);
        CHECK(h.quantile(0.0) == 0.0 && h.quantile(1.0) == 50.0);
        h.add(std::nan(""));
        CHECK(h.n == 1002);
        h.clear();
        CHECK(h.n == 0 && h.mean() == 0.0 && h.quantile(0.5) == 0.0 && h.within(1.0) == 0.0);
    }
    // 2. No neural work in the way: ready gaps as even as the send gaps, no waits.
    {
        model m; state s = run(m); print("no neural work", s);
        CHECK(s.frames == 8000 && s.odd == 0);
        CHECK(std::fabs(s.send_gap.mean() - 6.25) < 0.05 && std::fabs(s.ready_gap.mean() - 6.25) < 0.05);
        CHECK(s.send_gap.within(1.0) > 0.95 && s.ready_gap.within(1.0) > 0.95);
        CHECK(s.wait.quantile(.95) < 0.1);
        CHECK(s.wait_nr_busy.n == 0);
        for (unsigned k = 0; k < 4; ++k) CHECK(std::fabs(s.sl[k].ready_gap.mean() - 6.25) < 0.1);
    }
    // 3. Neural work (4.5 ms from 5 ms after the hand-off) blocks the second frame's
    //    drawing: that frame is ready late, the next right behind it -> uneven ready gaps,
    //    even send gaps, the waits attributed to the neural work, and to the right slot.
    {
        model m; m.nr_ms = 4.5; m.nr_at = 5.0; state s = run(m); print("neural work in the way", s);
        CHECK(s.send_gap.within(1.0) > 0.95);
        CHECK(s.ready_gap.within(1.0) < 0.6);
        CHECK(s.ready_gap.sd() > 1.0);
        CHECK(std::fabs(s.ready_gap.mean() - 6.25) < 0.05);           // the average is still right
        CHECK(s.wait.quantile(.95) > 2.0);
        CHECK(s.wait_nr_busy.n > 0 && s.wait_nr_idle.n == 0);         // every long wait had neural work running
        CHECK(s.ov_wait_busy > 0.9 * s.ov_wait);
        CHECK(s.sl[2].wait.mean() > 2.0 && s.sl[1].wait.mean() < 0.1 && s.sl[0].wait.mean() < 0.1);   // gen2 waited
        CHECK(s.sl[2].ready_gap.mean() > 8.0 && s.sl[3].ready_gap.mean() < 4.5);                      // late, then bunched
        CHECK(std::fabs(s.sl[2].send_gap.mean() - 6.25) < 0.1);
    }
    // 4. Continuity: a gap (untimed frame) and a sequence jump leave no gap sample;
    //    windows clear the distributions but keep the continuity; odd times are refused.
    {
        state s;
        sample a; a.seq = 1; a.slot = 1; a.submit = 0.0; a.call = 0.1; a.begin = 0.2; a.end = 0.8;
        s.add(a);
        sample b = a; b.seq = 2; b.submit = 6.0; b.call = 6.1; b.begin = 6.2; b.end = 6.8;
        s.add(b);
        CHECK(s.ready_gap.n == 1 && std::fabs(s.ready_gap.mean() - 6.0) < 1e-9 && s.send_gap.n == 1);
        s.gap();
        sample c = b; c.seq = 3; c.submit = 12.0; c.call = 12.1; c.begin = 12.2; c.end = 12.8;
        s.add(c);
        CHECK(s.ready_gap.n == 1);                     // across the gap: none
        sample d = c; d.seq = 5; d.submit = 24.0; d.call = 24.1; d.begin = 24.2; d.end = 24.8;
        s.add(d);
        CHECK(s.ready_gap.n == 1);                     // a frame missing: none
        s.clear_window();
        CHECK(s.frames == 0 && s.ready_gap.n == 0 && s.sl[1].wait.n == 0 && s.have_prev && s.prev_seq == 5);
        sample e = d; e.seq = 6; e.submit = 30.0; e.call = 30.1; e.begin = 30.2; e.end = 30.8;
        s.add(e);
        CHECK(s.ready_gap.n == 1 && std::fabs(s.ready_gap.mean() - 6.0) < 1e-9);   // continuity kept
        sample bad = e; bad.seq = 7; bad.end = bad.begin - 1.0;
        s.add(bad);
        CHECK(s.odd == 1 && !s.have_prev);
        sample early = e; early.seq = 8; early.submit = 50.0; early.begin = 40.0; early.end = 41.0;
        s.add(early);
        CHECK(s.odd == 2);
        sample far = e; far.seq = 9; far.submit = 300.0; far.call = 300.1; far.begin = 300.2; far.end = 300.8;
        s.add(far);
        sample farn = far; farn.seq = 10; farn.submit = 600.0; farn.call = 600.1; farn.begin = 600.2; farn.end = 600.8;
        s.add(farn);
        CHECK(s.ready_gap.n == 1);                     // a 300 ms pause is not a gap sample
        sample ns = e; ns.seq = 11; ns.slot = NO_SLOT; ns.submit = 606.0; ns.call = 606.1; ns.begin = 606.2; ns.end = 606.8;
        s.add(ns);
        CHECK(s.ready_gap.n == 2 && s.frames == 4);    // counted overall, no slot
    }
    // 5. LR133: classify() - a drawing submitted while a neural list runs, one the
    //    neural list jumps ahead of, and one with nothing near; per slot.
    {
        state s;
        nr_ival v[2];
        v[0].submit = 0.0; v[0].a = 10.0; v[0].b = 14.0;      // runs 10-14
        v[1].submit = 15.0; v[1].a = 20.5; v[1].b = 23.0;     // starts 20.5
        sample a; a.seq = 1; a.slot = 2; a.submit = 12.0; a.call = 12.1; a.begin = 14.0; a.end = 15.0;
        s.classify(a, v, 2); s.add(a);
        CHECK(s.draws_nr_running == 1 && std::fabs(s.nr_left.mean() - 2.0) < 1e-9 && s.sl[2].nr_running == 1);
        sample b = a; b.seq = 2; b.slot = 3; b.submit = 20.0; b.call = 20.1; b.begin = 23.0; b.end = 24.0;
        s.classify(b, v, 2); s.add(b);
        CHECK(s.draws_nr_jumped == 1 && s.draws_nr_running == 1 && s.sl[3].nr_running == 0);
        sample c = a; c.seq = 3; c.slot = 0; c.submit = 30.0; c.call = 30.1; c.begin = 30.1; c.end = 31.0;
        s.classify(c, v, 2); s.add(c);
        CHECK(s.draws_nr_running == 1 && s.draws_nr_jumped == 1);
        s.classify(c, nullptr, 0);
        CHECK(s.draws_nr_running == 1);
        // add_nr: since / until / window / fits / hit / next slot.
        nr_ival r; r.submit = 9.0; r.a = 10.0; r.b = 14.0;
        s.add_nr(r, 7.0, 12.1, 2, 1, 1.0);
        CHECK(s.nr_n == 1 && s.nr_hit == 1 && std::fabs(s.nr_since_send.mean() - 3.0) < 1e-9);
        CHECK(std::fabs(s.nr_until_send.mean() - 2.1) < 1e-9 && std::fabs(s.nr_window.mean() - 5.1) < 1e-9);
        CHECK(s.nr_fits == 1 && s.sl[2].nr_next == 1 && std::fabs(s.nr_start_delay.mean() - 1.0) < 1e-9);
        nr_ival big; big.submit = 39.0; big.a = 40.0; big.b = 46.0;     // 6 ms in a 6.25 ms window: does not fit with 1 ms drawing
        s.add_nr(big, 38.0, 44.25, 1, 0, 1.0);
        CHECK(s.nr_n == 2 && s.nr_fits == 1 && s.nr_hit == 1 && s.sl[1].nr_next == 1);
        nr_ival unk; unk.a = 50.0; unk.b = 52.0;
        s.add_nr(unk, 0.0, 0.0, NO_SLOT, 0, 1.0);
        CHECK(s.nr_n == 3 && s.nr_window.n == 2 && s.nr_since_send.n == 2 && s.nr_start_delay.n == 2);
        nr_ival bad; bad.a = 60.0; bad.b = 59.0;
        s.add_nr(bad, 0.0, 0.0, NO_SLOT, 0, 1.0);
        CHECK(s.nr_n == 3);
        s.clear_window();
        CHECK(s.nr_n == 0 && s.draws_nr_running == 0 && s.sl[2].nr_running == 0 && s.sl[2].nr_next == 0 && s.nr_dur.n == 0);
    }
    // 6. The model of test 3 with the neural lists known: every gen2 drawing is
    //    submitted into a running list, the others are not.
    {
        model m; m.nr_ms = 4.5; m.nr_at = 5.0; m.groups = 200;
        state s;
        double gpu_free = 0.0; unsigned long long seq = 0;
        for (unsigned g = 0; g < m.groups; ++g)
        {
            const double t0 = 1000.0 + 25.0 * g;
            nr_ival nr; nr.submit = t0 + m.nr_at - 0.2; nr.a = t0 + m.nr_at; nr.b = nr.a + m.nr_ms;
            for (unsigned k = 0; k < 4; ++k)
            {
                sample sm; sm.seq = ++seq; sm.slot = (k == 3) ? 0u : k + 1u;
                sm.submit = t0 + 6.25 * k; sm.call = sm.submit + 0.05;
                double start = sm.submit > gpu_free ? sm.submit : gpu_free;
                if (start >= nr.a && start < nr.b) start = nr.b;
                sm.begin = start + 0.02; sm.end = sm.begin + 0.6; gpu_free = sm.end;
                s.classify(sm, &nr, 1); s.add(sm);
            }
            s.add_nr(nr, t0, t0 + 6.25 + 0.05, 2, 1, 0.6);
        }
        CHECK(s.sl[2].nr_running == 200 && s.sl[1].nr_running == 0 && s.sl[3].nr_running == 0 && s.sl[0].nr_running == 0);
        CHECK(std::fabs(s.sl[2].nr_left.mean() - 3.25) < 0.01);
        // 4.5 ms of neural work + 0.6 ms drawing fit in the 6.25 ms between two sends: it could be moved clear.
        CHECK(s.nr_hit == 200 && s.nr_fits == 200 && s.sl[2].nr_next == 200);
    }
    // 7. LR137 (DR9): evenness - spikes and the gaps right after them are ignored.
    {
        evenness e;
        for (int i = 0; i < 200; ++i) e.add(6.0 + (i % 2 ? 0.3 : -0.3), 6.0);
        const double clean = e.reading();
        CHECK(clean > 0.99 && e.spikes == 0 && e.used == 200);
        e.add(40.0, 6.0);                   // a background hiccup
        e.add(1.0, 6.0); e.add(1.0, 6.0); e.add(1.0, 6.0);   // the catch-up right after it
        CHECK(e.spikes == 1 && e.used == 200 && std::fabs(e.reading() - clean) < 1e-12);
        e.add(1.0, 6.0);                    // a 4th short gap is used again
        CHECK(e.used == 201);
        e.add(-1.0, 6.0);
        CHECK(e.spikes == 2);
        e.add(std::nan(""), 6.0); e.add(5.0, 0.0);
        CHECK(e.used == 201);
        e.clear();
        CHECK(e.reading() < 0.0 && e.used == 0 && e.spikes == 0);
        // The uneven state is NOT a spike: gaps of 4 and 9 ms are under 2.5 steps and count.
        for (int i = 0; i < 300; ++i) e.add(i % 2 ? 9.0 : 4.0, 6.25);
        CHECK(e.spikes == 0 && e.reading() < 0.05);
        evenness f;
        for (int i = 0; i < 100; ++i) f.add(6.0, 6.0);
        CHECK(f.reading() < 0.0 && f.reading(100) > 0.99);   // too few gaps: no reading
        // Frequent spikes (2% or more of the window) are the pattern, not chance: they count.
        evenness g;
        for (int i = 0; i < 300; ++i) g.add(6.0, 6.0);
        g.add(30.0, 6.0); g.add(30.0, 6.0); g.add(30.0, 6.0);   // 3 of ~300: 1% - ignored
        CHECK(g.spikes == 3 && g.reading() > 0.99);
        for (int i = 0; i < 4; ++i) { g.add(30.0, 6.0); for (int j = 0; j < 4; ++j) g.add(6.0, 6.0); }
        CHECK(g.spikes == 7 && g.reading() < 0.98 && g.reading() > 0.95);   // 7 of ~320: counted
    }
    std::printf("pace_probe_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
