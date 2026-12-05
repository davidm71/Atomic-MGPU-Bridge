// fg_trim_test.cpp - FP5 (LR128, hardened LR129): per-slot screen trim.
// A model of the present thread's non-clock path at the measured Black Myth
// 40 x 4 numbers (PresentMon, 2026-11-29): groups handed over every 25 ms,
// each slot presented at t0 + its planned time + its offset + the recording
// before the Present call, and reaching the screen a slot-dependent time later
// (gen1 2.29, gen2 2.30, gen3 1.49, real 1.76 ms). After each Present the
// model answers like GetFrameStatistics: the present count and screen time of
// the last frame on screen by then - or no report, or DISJOINT. A per-group
// hook changes the model mid-run (reports vanish or return, the base frame
// rate jumps, the presentation mode changes, the swap chain is recreated).
#include "fg_trim.hpp"
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace mgpu::fg_trim;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct model
{
    unsigned ng = 3;
    double interval = 25.0;    // ms between hand-offs (base frame time)
    double pre[MAX_SLOTS] = { 0.87, 0.66, 0.55, 0.55 };   // ms from the slot's time to the Present call
    double lat[MAX_SLOTS] = { 2.29, 2.30, 1.49, 1.76 };   // ms from the Present call to the screen
    double lat_add = 0.0;      // added to every frame's time to the screen (Composed Flip: ~ a refresh)
    double busy_until = 0.0;   // > 0: the neural card is busy until t0 + this; a present before it waits busy_gain of the rest
    double busy_gain = 0.0;
    double jit = 0.15;         // noise on the Present time and on the screen time
    double ajit = 0.3;         // hand-off jitter
    double hitch_every = 0.0;  // share of groups that arrive 20 ms late
    double pause_ms = 0.0;     // one-off: the next group comes this much later (then cleared)
    bool stats_ok = true;      // false: GetFrameStatistics gives nothing
    double miss = 0.0;         // share of reports missing at random
    bool disjoint_next = false;  // one-off: the next report is DISJOINT
    double disjoint_every = 0.0; // share of reports that are DISJOINT
    unsigned pc_skew = 0;      // a numbering that does not match GetLastPresentCount
    bool new_chain = false;    // one-off: the swap chain is recreated (counts start over)
    bool apply = true;
    params trim_params{};       // configurable FP5 tuning
    unsigned groups = 4000;
    unsigned seed = 11;
};

struct result
{
    double gap[MAX_SLOTS] = {};       // true mean screen gap before each slot, measuring window
    double meas_gap[MAX_SLOTS] = {};  // what the state measured, last report window
    double spread = 0.0;              // longest minus shortest slot gap
    double off[MAX_SLOTS] = {};       // applied at the end
    double mean_off = 0.0;
    double over_cap = 0.0;            // the most any applied offset ever exceeded the cap of its group's step
    std::vector<double> max_applied;  // per group: the largest applied offset
    state end;                        // the state at the end
};

using hook_fn = std::function<void(unsigned g, model &m, state &s)>;

// w0, w1: groups measured for gap[] (default: the last half).
static result run(model m, const hook_fn &hook = nullptr, unsigned w0 = ~0u, unsigned w1 = ~0u)
{
    if (w0 == ~0u) w0 = m.groups / 2u;
    if (w1 == ~0u) w1 = m.groups;
    std::mt19937 rng(m.seed);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    const params p = m.trim_params;
    state s;
    s.reset(m.ng);
    const double qms = 1000.0;   // "QPC" ticks per ms
    struct shown { uint32_t pc; double screen; };
    std::vector<shown> scr;
    uint32_t pc = 0;
    double prev_screen = -1.0;
    double gsum[MAX_SLOTS] = {}; unsigned gn[MAX_SLOTS] = {};
    double clock = 0.0, t_late = 0.0;
    result r;
    for (unsigned g = 0; g < m.groups; ++g)
    {
        if (hook) hook(g, m, s);
        if (m.new_chain) { m.new_chain = false; pc = 0; scr.clear(); s.reset_chain(); prev_screen = -1.0; }
        if (g == w0) s.clear_counts();
        if (m.hitch_every > 0.0 && u01(rng) < m.hitch_every) t_late += 20.0;
        clock += m.interval + m.pause_ms;
        m.pause_ms = 0.0;
        const double t0 = clock + t_late + m.ajit * u(rng);
        const double step = m.interval / (double)(m.ng + 1u);
        s.begin_group(m.ng, step, t0, p);
        double gmax = 0.0;
        for (unsigned i = 0; i <= m.ng; ++i)
        {
            const double planned = (double)i * step;
            const double off = m.apply ? s.applied(i, step, p) : 0.0;
            gmax = std::max(gmax, off);
            r.over_cap = std::max(r.over_cap, off - state::cap_for(step, p));
            const double tp = t0 + planned + off + m.pre[i] + m.jit * u(rng);
            double l = m.lat[i] + m.lat_add + m.jit * u(rng);
            if (m.busy_until > 0.0 && tp < t0 + m.busy_until) l += m.busy_gain * (t0 + m.busy_until - tp);
            const double screen = tp + l;
            ++pc;
            scr.push_back({ pc, screen });
            if (prev_screen >= 0.0 && g >= w0 && g < w1) { gsum[i] += screen - prev_screen; ++gn[i]; }
            prev_screen = screen;
            const double tr = tp + 0.4;   // the Present call returns; then the thread asks Windows
            s.note_present(pc + m.pc_skew, i, (long long)std::llround(t0 * qms), planned);
            uint32_t spc = 0; double sscr = 0.0;
            for (size_t k = scr.size(); k-- > 0;)
                if (scr[k].screen <= tr) { spc = scr[k].pc; sscr = scr[k].screen; break; }
            if (scr.size() > 64) scr.erase(scr.begin(), scr.begin() + 32);
            report kind = report::ok;
            if (!m.stats_ok || spc == 0) kind = report::none;
            else if (m.miss > 0.0 && u01(rng) < m.miss) kind = report::none;
            if (m.disjoint_next) { kind = report::disjoint; m.disjoint_next = false; }
            else if (m.disjoint_every > 0.0 && u01(rng) < m.disjoint_every) kind = report::disjoint;
            s.note_stats(kind, spc, (long long)std::llround(sscr * qms), qms, p, tr);
        }
        r.max_applied.push_back(gmax);
        s.update(m.ng, m.interval / (double)(m.ng + 1u), p, m.apply, t0 + m.interval * 0.8);
    }
    double lo = 1e9, hi = -1e9;
    const double step = m.interval / (double)(m.ng + 1u);
    for (unsigned i = 0; i <= m.ng; ++i)
    {
        r.gap[i] = gn[i] ? gsum[i] / gn[i] : 0.0;
        r.meas_gap[i] = s.screen_gap(i);
        lo = std::min(lo, r.gap[i]); hi = std::max(hi, r.gap[i]);
        r.off[i] = s.applied(i, step, p);
        r.mean_off += r.off[i] / (double)(m.ng + 1u);
    }
    r.spread = hi - lo;
    r.end = s;
    return r;
}

static void show(const char *what, const result &r, unsigned ng)
{
    std::printf("  %-40s", what);
    for (unsigned i = 0; i <= ng; ++i) std::printf(" %s%u %.2f", i == ng ? "real" : "gen", i == ng ? 0u : i + 1u, r.gap[i]);
    std::printf(" | spread %.2f | applied", r.spread);
    for (unsigned i = 0; i <= ng; ++i) std::printf(" %+.2f", r.off[i]);
    std::printf("\n");
}

static double max_in(const std::vector<double> &v, size_t a, size_t b)
{
    double x = 0.0;
    for (size_t i = a; i < b && i < v.size(); ++i) x = std::max(x, v[i]);
    return x;
}

// ---- the LR128 cases --------------------------------------------------------

static void test_black_myth_4x()
{
    model m;
    m.apply = false;
    const result a = run(m);
    show("4x, measure only (FGScreenTrim=1)", a, 3);
    CHECK(a.end.updates > 50);
    CHECK(a.spread > 1.4);                                   // the pattern: ~7.1 / 6.0 / 5.3 / 6.5
    CHECK(a.gap[0] > 6.8 && a.gap[2] < 5.6);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(a.meas_gap[i] - a.gap[i]) < 0.1);   // read back by slot
    for (unsigned i = 0; i < 4; ++i) CHECK(a.off[i] == 0.0);                             // nothing moves
    CHECK(a.end.matched > a.end.stale * 10u);
    CHECK(a.end.lost_events == 0 && !a.end.lost);

    m.apply = true;
    const result b = run(m);
    show("4x, trim (FGScreenTrim=2)", b, 3);
    CHECK(b.spread < a.spread * 0.25);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(b.gap[i] - 6.25) < 0.25);
    for (unsigned i = 0; i < 4; ++i) CHECK(b.off[i] >= 0.0 && b.off[i] <= 2.0);
    CHECK(b.mean_off > 0.3 && b.mean_off < 1.0);             // the latency cost
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(b.meas_gap[i] - b.gap[i]) < 0.1);
    CHECK(b.over_cap <= 1e-12);
    CHECK(b.end.disc_jump == 0 && b.end.disc_step == 0 && b.end.disc_gap == 0);   // no false alarms
}

static void test_busy_card()
{
    model m;
    m.lat[0] = m.lat[1] = m.lat[2] = m.lat[3] = 1.5;
    m.busy_until = 9.0; m.busy_gain = 0.15;
    m.apply = false;
    const result a = run(m);
    m.apply = true;
    const result b = run(m);
    show("4x, busy card, measure", a, 3);
    show("4x, busy card, trim", b, 3);
    CHECK(a.spread > 0.8);
    CHECK(b.spread < a.spread * 0.35);
    CHECK(b.end.disc_jump == 0 && b.end.lost_events == 0);   // moving the frames is not a "latency jump"
}

static void test_3x_2x()
{
    model m;
    m.ng = 2;
    m.pre[0] = 0.7; m.pre[1] = 0.5; m.pre[2] = 0.5;
    m.lat[0] = 2.2; m.lat[1] = 1.4; m.lat[2] = 1.7;
    m.apply = false;
    const result a = run(m);
    m.apply = true;
    const result b = run(m);
    show("3x, measure", a, 2);
    show("3x, trim", b, 2);
    CHECK(b.spread < a.spread * 0.3);
    for (unsigned i = 0; i < 3; ++i) CHECK(std::fabs(b.gap[i] - 25.0 / 3.0) < 0.25);

    model t;
    t.ng = 1;
    t.pre[0] = 0.8; t.pre[1] = 0.5;
    t.lat[0] = 2.3; t.lat[1] = 1.5;
    t.apply = false;
    const result c = run(t);
    t.apply = true;
    const result d = run(t);
    show("2x, measure", c, 1);
    show("2x, trim", d, 1);
    CHECK(d.spread < c.spread * 0.3);
}

static void test_hitches()
{
    model m;
    m.hitch_every = 0.03;
    const result b = run(m);
    show("4x, 3% late groups, trim", b, 3);
    for (unsigned i = 1; i < 4; ++i) CHECK(std::fabs(b.gap[i] - 6.25) < 0.3);
    for (unsigned i = 0; i < 4; ++i) CHECK(b.off[i] >= 0.0 && b.off[i] <= 2.0);
    CHECK(b.end.disc_jump == 0 && b.end.lost_events == 0);   // late groups are not a mode change
}

static void test_no_reports()
{
    model m;
    m.stats_ok = false;
    const result a = run(m);
    CHECK(a.end.updates == 0);
    CHECK(a.end.nostat > 1000);
    for (unsigned i = 0; i < 4; ++i) CHECK(a.off[i] == 0.0);
    CHECK(a.end.lost);                       // the watchdog says so

    model k;
    k.pc_skew = 1000;   // the counts never match
    const result b = run(k);
    CHECK(b.end.updates == 0);
    CHECK(b.end.stale > 1000);
    for (unsigned i = 0; i < 4; ++i) CHECK(b.off[i] == 0.0);
    CHECK(b.end.lost);
}

static void test_cap()
{
    model m;
    m.lat[3] = 0.5; m.lat[0] = m.lat[1] = m.lat[2] = 3.5;   // real 3 ms earlier on screen than the rest
    const result b = run(m);
    double mx = 0.0;
    for (unsigned i = 0; i < 4; ++i) mx = std::max(mx, b.off[i]);
    CHECK(mx <= 0.3 * 6.25 + 1e-9);
    CHECK(mx > 1.8);
}

// ---- LR129: what happens when the measurement goes wrong ---------------------

// Reports stop after the offsets have converged: the offsets fall to zero
// within the loss time plus the decay time, and stay there.
static void test_reports_vanish()
{
    model m;
    m.groups = 2000;
    const hook_fn h = [](unsigned g, model &mm, state &) { if (g == 800) mm.stats_ok = false; };
    const result r = run(m, h);
    const double before = max_in(r.max_applied, 700, 800);
    CHECK(before > 0.8);                                    // converged and trimming
    // 40 groups/s: lost after ~1 s (40 groups), zero after at most another 1 s (cap 1.875 at 2 ms/s)
    CHECK(max_in(r.max_applied, 800, 830) > 0.5);           // not dropped on the first missing report
    CHECK(max_in(r.max_applied, 900, 2000) == 0.0);         // gone by 2.5 s
    CHECK(r.end.lost);
    for (unsigned i = 0; i < 4; ++i) CHECK(r.end.offset(i) == 0.0);
    // the fall is gradual: no group-to-group drop larger than 2 ms/s x one group (25 ms +- hand-off jitter)
    double worst = 0.0;
    for (size_t g = 801; g < 900; ++g) worst = std::max(worst, r.max_applied[g - 1] - r.max_applied[g]);
    CHECK(worst <= 0.06);
    CHECK(worst > 0.0);
    std::printf("  reports vanish at 20 s: max offset %.2f before, %.2f at +25 groups, %.2f after 900\n",
                before, r.max_applied[825], max_in(r.max_applied, 900, 2000));
}

// Reports come back: calibration restarts and converges again.
static void test_reports_resume()
{
    model m;
    m.groups = 3000;
    const hook_fn h = [](unsigned g, model &mm, state &) {
        if (g == 800) mm.stats_ok = false;
        if (g == 1200) mm.stats_ok = true;
    };
    const result r = run(m, h, 2200, 3000);
    show("4x, reports gone 10 s then back", r, 3);
    CHECK(max_in(r.max_applied, 1150, 1200) == 0.0);   // zero while lost
    CHECK(r.end.restarts == 0);                       // counted in the window that saw it (cleared at 2200) ...
    CHECK(!r.end.lost);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(r.gap[i] - 6.25) < 0.25);   // ... and trimming again
    // the restart itself, in a run whose report window covers it
    const result q = run(m, h, 0, 3000);
    CHECK(q.end.lost_events == 1 && q.end.restarts == 1);
}

// Base frame rate doubles with the multiplier unchanged: the step halves, the
// cap with it - no applied offset is ever above the new cap, not even in the
// first group; the old samples are dropped and it settles again.
static void test_fps_jump()
{
    model m;
    m.groups = 3000;
    const hook_fn h = [](unsigned g, model &mm, state &) { if (g == 1000) mm.interval = 12.5; };   // 40 -> 80 fps base
    const result r = run(m, h, 2000, 3000);
    show("4x, base 40 -> 80 fps at g=1000", r, 3);
    CHECK(r.over_cap <= 1e-12);                       // cap at use, every group
    CHECK(max_in(r.max_applied, 990, 1000) > 1.0);    // offsets above the new cap (0.94) just before ...
    CHECK(max_in(r.max_applied, 1000, 3000) <= 0.3 * 3.125 + 1e-9);   // ... never above it after
    const result q = run(m, h, 0, 3000);
    CHECK(q.end.disc_step >= 1);
    CHECK(r.spread < 0.6);                            // still evener than untrimmed (~1.7)
    // and back down: 80 -> 40, offsets may grow again to the larger cap
    const hook_fn h2 = [](unsigned g, model &mm, state &) { if (g == 0) mm.interval = 12.5; if (g == 1000) mm.interval = 25.0; };
    const result b = run(m, h2, 2000, 3000);
    CHECK(b.over_cap <= 1e-12);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(b.gap[i] - 6.25) < 0.25);
}

// DISJOINT: counted apart from missing reports, drops the samples; rare ones
// do not stop it working, a burst does not move anything wrongly.
static void test_disjoint()
{
    model m;
    m.disjoint_every = 0.002;   // ~1 in 500 reports
    const result r = run(m, nullptr, 0, 4000);
    CHECK(r.end.disjoint > 5);
    CHECK(r.end.nostat < r.end.disjoint * 3u);   // not lumped in with "no report"
    const result t = run(m);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(t.gap[i] - 6.25) < 0.3);
    // a single DISJOINT drops what was gathered: no update for a while after it
    params p;
    state s;
    s.reset(3);
    for (unsigned i = 0; i < 4; ++i) { s.note_present(10 + i, i, 0, 0.0); s.note_stats(report::ok, 10 + i, 2000, 1000.0, p, 1.0); }
    CHECK(s.rn[0] == 1 && s.rn[3] == 1);
    s.note_stats(report::disjoint, 0, 0, 1000.0, p, 2.0);
    CHECK(s.disjoint == 1 && s.nostat == 0);
    CHECK(s.rn[0] == 0 && s.rn[3] == 0 && s.prev_pc == 0);
}

// Independent Flip -> Composed and back: every frame's time to the screen
// moves by ~4 ms and the slot pattern changes. The jump is seen, the old
// samples go, and it settles on the new pattern.
static void test_mode_change()
{
    model m;
    m.groups = 4000;
    const hook_fn h = [](unsigned g, model &mm, state &) {
        if (g == 1000)   // composed: +4.2 ms, DWM evens the slots out
        {
            mm.lat_add = 4.2;
            for (unsigned i = 0; i < 4; ++i) mm.lat[i] = 1.8;
        }
        if (g == 2500)   // independent again
        {
            mm.lat_add = 0.0;
            mm.lat[0] = 2.29; mm.lat[1] = 2.30; mm.lat[2] = 1.49; mm.lat[3] = 1.76;
        }
    };
    const result all = run(m, h, 0, 4000);
    CHECK(all.end.disc_jump >= 2);           // both changes seen
    CHECK(all.over_cap <= 1e-12);
    const result mid = run(m, h, 1800, 2500);   // settled in composed
    show("4x, composed after g=1000", mid, 3);
    CHECK(mid.spread < 0.35);
    const result end = run(m, h, 3300, 4000);   // settled back
    show("4x, independent again after g=2500", end, 3);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(end.gap[i] - 6.25) < 0.25);
}

// Intermittent missing reports (40% gone at random): no watchdog trips, it
// still converges.
static void test_intermittent()
{
    model m;
    m.miss = 0.4;
    const result r = run(m, nullptr, 0, 4000);
    CHECK(r.end.lost_events == 0);
    CHECK(r.end.nostat > 1000);
    const result t = run(m);
    show("4x, 40% of reports missing", t, 3);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(t.gap[i] - 6.25) < 0.25);
}

// A recreated swap chain: counts start over, offsets go back to zero, then it
// calibrates again on the new chain.
static void test_new_chain()
{
    model m;
    m.groups = 3000;
    std::vector<double> at;
    const hook_fn h = [](unsigned g, model &mm, state &) { if (g == 1000) mm.new_chain = true; };
    const result r = run(m, h, 2000, 3000);
    CHECK(max_in(r.max_applied, 900, 1000) > 0.8);
    CHECK(r.max_applied[1000] == 0.0);                // the first group on the new chain: no offsets
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(r.gap[i] - 6.25) < 0.25);
    const result q = run(m, h, 0, 3000);
    CHECK(q.end.chains == 1);
}

// A pause (loading, alt-tab, the even-clock path) drops the samples.
static void test_pause()
{
    model m;
    m.groups = 1500;
    const hook_fn h = [](unsigned g, model &mm, state &) { if (g == 700) mm.pause_ms = 2000.0; };
    const result r = run(m, h, 0, 1500);
    CHECK(r.end.disc_gap == 1);
    CHECK(r.end.lost_events == 0);                    // a pause is not a lost measurement
    CHECK(r.over_cap <= 1e-12);
    CHECK(max_in(r.max_applied, 700, 702) > 0.8);     // and the offsets are kept across it
    const result t = run(m, h, 1000, 1500);
    for (unsigned i = 0; i < 4; ++i) CHECK(std::fabs(t.gap[i] - 6.25) < 0.25);
}

// The state's own rules.
static void test_state()
{
    params p;
    state s;
    s.reset(3);
    CHECK(s.offset(0) == 0.0 && s.offset(7) == 0.0);
    // a different multiplier resets
    s.off[1] = 1.0;
    CHECK(!s.update(2, 8.33, p, true, 0.0));
    CHECK(s.ng == 2 && s.off[1] == 0.0);
    // a repeated report of the same frame counts once
    s.note_present(5, 0, 0, 0.0);
    s.note_stats(report::ok, 5, 3000, 1000.0, p, 0.0);
    s.note_stats(report::ok, 5, 3000, 1000.0, p, 0.0);
    CHECK(s.matched == 1 && s.rn[0] == 1);
    // out of range
    s.note_present(6, 1, 0, 0.0);
    s.note_stats(report::ok, 6, 40000, 1000.0, p, 0.0);
    CHECK(s.range == 1 && s.rn[1] == 0);
    // slot beyond the table is ignored
    s.note_present(7, MAX_SLOTS, 0, 0.0);
    CHECK(s.presents == 2);
    // cap at use: a stored offset above the cap of the step in use is not used
    s.off[0] = 1.9;
    CHECK(std::fabs(s.applied(0, 6.25, p) - 1.875) < 1e-12);
    CHECK(std::fabs(s.applied(0, 3.125, p) - 0.9375) < 1e-12);
    CHECK(s.applied(0, 20.0, p) == 1.9);
    CHECK(s.applied(0, 0.0, p) == 0.0 && s.applied(0, -1.0, p) == 0.0 && s.applied(0, NAN, p) == 0.0);
    s.off[1] = -0.5;
    CHECK(s.applied(1, 6.25, p) == 0.0);
    // no report: one sample lost, nothing else
    s.note_present(8, 2, 0, 0.0);
    s.note_stats(report::ok, 8, 2000, 1000.0, p, 0.0);
    const unsigned had = s.rn[2];
    s.note_stats(report::none, 0, 0, 1000.0, p, 0.0);
    CHECK(s.rn[2] == had && s.nostat == 1 && s.disjoint == 0);
}

// Regression: pending DXGI reports from a previous calibration epoch are
// discarded, including after a step change between empty sample windows.
static void test_stale_epoch()
{
    params p;
    state s;
    s.reset(3);
    s.begin_group(3, 6.25, 0.0, p);
    s.note_present(100, 0, 1000, 0.0);
    s.note_stats(report::disjoint, 0, 0, 1000.0, p, 1.0);
    s.note_stats(report::ok, 100, 3000, 1000.0, p, 3.0);
    CHECK(s.stale == 1 && s.rn[0] == 0 && s.last_valid[0] < 0.0);
    s.note_present(101, 0, 4000, 0.0);
    s.note_stats(report::ok, 101, 6000, 1000.0, p, 6.0);
    CHECK(s.rn[0] == 1);
    s.begin_group(3, 6.25, 25.0, p);
    s.note_present(102, 1, 25000, 6.25);
    s.begin_group(3, 3.125, 50.0, p);
    s.note_stats(report::ok, 102, 33250, 1000.0, p, 51.0);
    CHECK(s.disc_step == 1 && s.rn[1] == 0 && s.stale == 2);
    s.note_present(103, 1, 50000, 3.125);
    s.begin_group(3, 3.125, 1000.0, p);
    s.note_stats(report::ok, 103, 55125, 1000.0, p, 1001.0);
    CHECK(s.disc_gap == 1 && s.rn[1] == 0 && s.stale == 3);
    // No samples in the window must not erase the previous step anchor.
    s.reset(3);
    s.begin_group(3, 6.25, 0.0, p);
    s.note_present(104, 0, 1000, 0.0);
    s.begin_group(3, 3.125, 25.0, p);
    s.note_stats(report::ok, 104, 3000, 1000.0, p, 26.0);
    CHECK(s.disc_step == 1 && s.stale == 1 && s.rn[0] == 0);
}

// Borderline step on only one slot. The old EMA followed it, and the
// interleaved normal reports reset the global counter before it could fire.
static void test_single_slot_jump()
{
    params p;
    state s;
    s.reset(1);
    uint32_t pc = 0;
    auto sample = [&](unsigned k, double rr) {
        ++pc;
        const long long t = (long long)pc * 25000;
        s.note_present(pc, k, t, 0.0);
        s.note_stats(report::ok, pc, t + (long long)std::llround(rr * 1000.0), 1000.0, p, (double)t / 1000.0 + rr);
    };
    sample(0, 2.0); sample(1, 2.0);
    for (unsigned i = 0; i < p.jump_n - 1; ++i)
    {
        sample(0, 5.1); sample(1, 2.0);
        CHECK(s.level[0] == 2.0 && s.rn[0] == 1);
        CHECK(s.disc_jump == 0 && s.slot_jump_run[0] == i + 1);
    }
    // The pending record must be rejected after the detected jump.
    s.note_present(1000, 1, 100000, 0.0);
    sample(0, 5.1);
    CHECK(s.disc_jump == 1 && s.rn[0] == 0 && !s.level_ok[0]);
    s.note_stats(report::ok, 1000, 102000, 1000.0, p, 1000.0);
    CHECK(s.stale == 1 && s.rn[1] == 0);
    sample(0, 5.1); sample(1, 2.0);
    CHECK(s.level_ok[0] && std::fabs(s.level[0] - 5.1) < 1e-9);
    CHECK(s.rn[0] == 1 && s.rn[1] == 1);
    // A single outlier does not reset the calibration, and a normal sample
    // clears that slot's candidate without contaminating its baseline.
    sample(0, 9.0);
    CHECK(s.slot_jump_run[0] == 1 && s.rn[0] == 1);
    sample(0, 5.1);
    CHECK(s.slot_jump_run[0] == 0 && s.rn[0] == 2 && s.disc_jump == 1);
}

// Recovery must work even when every report arrives one group late.
static void test_delayed_recovery()
{
    params p;
    state s;
    s.reset(1);
    s.begin_group(1, 12.5, 0.0, p);
    s.update(1, 12.5, p, true, 0.0);
    s.note_present(1, 0, 0, 0.0);
    s.update(1, 12.5, p, true, 1100.0);
    CHECK(s.lost && s.lost_events == 1);
    s.note_stats(report::ok, 1, 2000, 1000.0, p, 1101.0);
    CHECK(s.stale == 1);
    s.note_present(2, 0, 1100000, 0.0);
    s.note_present(3, 1, 1100000, 12.5);
    s.update(1, 12.5, p, true, 1125.0);
    CHECK(s.lost);
    s.note_stats(report::ok, 2, 1102000, 1000.0, p, 1126.0);
    s.note_stats(report::ok, 3, 1114500, 1000.0, p, 1127.0);
    CHECK(s.rn[0] == 0 && s.rn[1] == 0);
    s.note_present(4, 0, 1125000, 0.0);
    s.update(1, 12.5, p, true, 1150.0);
    CHECK(!s.lost && s.restarts == 1);
    s.note_stats(report::ok, 4, 1127000, 1000.0, p, 1151.0);
    CHECK(s.stale == 2 && s.rn[0] == 0);
}

static void test_gentle_cap()
{
    params p;
    p.cap_ms = 0.75; p.cap_frac = 0.15; p.gain = 0.25;
    state s;
    s.reset(3);
    s.off[3] = 1.9;
    CHECK(s.applied(3, 6.25, p) == 0.75);
    CHECK(std::fabs(s.applied(3, 3.125, p) - 0.46875) < 1e-12);
    model m;
    m.trim_params = p;
    const result gentle = run(m);
    const result normal = run(model{});
    show("4x, gentle trim (750 us / 15% / 25%)", gentle, 3);
    CHECK(gentle.over_cap <= 1e-12);
    CHECK(gentle.mean_off < normal.mean_off);
    CHECK(gentle.spread < 1.0);
    p.cap_ms = 0.0;
    CHECK(s.applied(3, 6.25, p) == 0.0);
}

// LR137 (FP6): samples fed directly (GPU-ready times). The real frame (slot 3 at
// 3x... here ng=3: slots 0..2 in-between, 3 real) is 1.5 ms late every time; the
// others get padded up toward it, within the cap. Random spikes (a 9 ms hiccup now
// and then) are ignored and do not move the offsets.
static void test_fp6_samples()
{
    params p;
    p.cap_ms = 1.5;
    state s;
    const double step = 6.0;
    double now = 0.0;
    unsigned spikes_sent = 0;
    for (unsigned g = 0; g < 400; ++g)
    {
        now += 24.0;
        s.begin_group(3, step, now, p);
        for (unsigned k = 0; k <= 3; ++k)
        {
            // What the frame's ready time would be: its own lateness minus the padding we add.
            double r = (k == 3 ? 1.5 : 0.0) + 0.1 * (double)((g + k) % 3) + s.applied(k, step, p);
            if (k == 1 && g % 37 == 11) { r += 9.0; ++spikes_sent; }
            s.note_sample(k, r, p, now);
        }
        (void)s.update(3, step, p, true, now);
    }
    CHECK(s.updates > 10);
    CHECK(s.spikes >= spikes_sent && s.disc_jump == 0);
    // Real frame: no padding; in-between frames padded ~1.5 ms (the cap).
    CHECK(s.applied(3, step, p) < 0.1);
    for (unsigned k = 0; k < 3; ++k) CHECK(std::fabs(s.applied(k, step, p) - 1.5) < 0.15);
    // A sample for a slot past the group is ignored.
    const unsigned long long m = s.matched;
    s.note_sample(5, 0.0, p, now);
    CHECK(s.matched == m);
}

int main()
{
    test_black_myth_4x();
    test_busy_card();
    test_3x_2x();
    test_hitches();
    test_no_reports();
    test_cap();
    test_reports_vanish();
    test_reports_resume();
    test_fps_jump();
    test_disjoint();
    test_mode_change();
    test_intermittent();
    test_new_chain();
    test_pause();
    test_state();
    test_stale_epoch();
    test_single_slot_jump();
    test_delayed_recovery();
    test_gentle_cap();
    test_fp6_samples();
    std::printf("fg_trim_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
