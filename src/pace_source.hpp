// pace_source.hpp - PS2 (LR156-psc2, diagnostic; runs with PacingProbe on).
//
// Run J (LR156-psc1, Black Myth 42x4, GamePresentSkip=2, 2026-12-04): the bridge's
// sends stumbled ~7 times a second - one gap ~9 ms, then two sends ~0.5 ms apart -
// repeating every 24 shown frames (every 6 game frames). Off the even clock each
// group's timetable is anchored to its hand-off to the present thread (job.t0), so
// a late hand-off makes the long gap and the next, early one the near-double.
//
// This says WHERE the hand-off timing comes from. Per group three times are known:
//   cap   the game's render thread released the frame (after the frame cap)
//   seen  the bridge noticed the frame had landed on the neural card
//   t0    the group was handed to the present thread (neural stage + frame gen done)
// so each hand-off gap = game gap + change in transfer time + change in neural time,
// and a late hand-off can be put down to the part that moved most.
//
// Free of Windows so it can be tested (tests/pace_source_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace mgpu { namespace pace_source {

// slot: the hand-over ring slot the real frame came through (-1 = not known); psc3.
// start_ms / rec_ms (psc4, 0 = not known): the bridge started on the frame, and finished
// recording its neural job - splitting the neural stage into wait / record / GPU + frame gen.
struct sample { double cap_ms, seen_ms, t0_ms; int slot = -1; double start_ms = 0.0, rec_ms = 0.0; };

static const int MAX_SLOTS = 12;   // LR250: physical slots, spare ones too
struct slot_stats
{
    unsigned n = 0, late = 0; double transfer = 0.0, neural = 0.0;   // sums until report
    unsigned nsplit = 0; double wait = 0.0, record = 0.0, gpu = 0.0;  // psc4: frames with the split known
};

struct stats { unsigned n = 0; double mean = 0, sd = 0, p5 = 0, p50 = 0, p95 = 0, within1 = 0; };

inline double pct(const std::vector<double> &sorted, double p)
{
    if (sorted.empty()) return 0.0;
    const double x = p * (double)(sorted.size() - 1u);
    const size_t i = (size_t)x;
    if (i + 1u >= sorted.size()) return sorted.back();
    return sorted[i] + (sorted[i + 1u] - sorted[i]) * (x - (double)i);
}

// within1: share (%) within 1 ms of the median.
inline stats describe(std::vector<double> v)
{
    stats s;
    s.n = (unsigned)v.size();
    if (v.empty()) return s;
    double sum = 0.0;
    for (double x : v) sum += x;
    s.mean = sum / (double)v.size();
    double ss = 0.0;
    for (double x : v) ss += (x - s.mean) * (x - s.mean);
    s.sd = v.size() > 1u ? std::sqrt(ss / (double)(v.size() - 1u)) : 0.0;
    std::sort(v.begin(), v.end());
    s.p5 = pct(v, 0.05); s.p50 = pct(v, 0.50); s.p95 = pct(v, 0.95);
    unsigned w = 0;
    for (double x : v) if (std::fabs(x - s.p50) <= 1.0) ++w;
    s.within1 = 100.0 * (double)w / (double)v.size();
    return s;
}

// Correlation of a series with itself `lag` places later (0 when it cannot be told).
inline double autocorr(const std::vector<double> &v, unsigned lag)
{
    if (lag == 0u || v.size() < (size_t)lag + 8u) return 0.0;
    double m = 0.0;
    for (double x : v) m += x;
    m /= (double)v.size();
    double num = 0.0, den = 0.0;
    for (size_t i = 0; i < v.size(); ++i) den += (v[i] - m) * (v[i] - m);
    for (size_t i = lag; i < v.size(); ++i) num += (v[i] - m) * (v[i - lag] - m);
    return den > 1e-12 ? num / den : 0.0;
}

struct causes { unsigned late = 0, game = 0, transfer = 0, neural = 0, mixed = 0; };

struct report
{
    stats game_gap, seen_gap, hand_gap;   // spacing at each stage
    stats transfer, neural;               // seen - cap, t0 - seen
    causes c;
    unsigned best_lag = 0;                // 2..8: where the hand-off gaps repeat most
    double best_r = 0.0, game_r = 0.0, neural_r = 0.0, transfer_r = 0.0;   // at best_lag
    unsigned groups = 0, gaps = 0;
    // LR156-psc3: per ring slot - is one slot slower (always the same one late), or
    // does the lateness move round them (a load or phase effect)?
    slot_stats slot[MAX_SLOTS];
    int slots = 0;   // highest slot seen + 1
};

// late_ms: a hand-off gap this much over the usual (median) one counts as late.
// Gaps over 100 ms (a hitch, a pause) are left out.
inline report analyse(const std::vector<sample> &s, double late_ms = 2.0)
{
    report r;
    r.groups = (unsigned)s.size();
    std::vector<double> gg, sg, hg, tr, nr, dtr, dnr;
    std::vector<int> hslot;   // the slot of the group that closes each gap
    for (const sample &x : s)
    {
        tr.push_back(x.seen_ms - x.cap_ms); nr.push_back(x.t0_ms - x.seen_ms);
        if (x.slot >= 0 && x.slot < MAX_SLOTS)
        {
            slot_stats &k = r.slot[x.slot];
            ++k.n; k.transfer += x.seen_ms - x.cap_ms; k.neural += x.t0_ms - x.seen_ms;
            if (x.start_ms > 0.0 && x.rec_ms >= x.start_ms && x.t0_ms >= x.rec_ms)   // psc4
            {
                ++k.nsplit;
                k.wait += x.start_ms - x.seen_ms; k.record += x.rec_ms - x.start_ms; k.gpu += x.t0_ms - x.rec_ms;
            }
            if (x.slot + 1 > r.slots) r.slots = x.slot + 1;
        }
    }
    for (size_t i = 1; i < s.size(); ++i)
    {
        const double h = s[i].t0_ms - s[i - 1u].t0_ms;
        const double g = s[i].cap_ms - s[i - 1u].cap_ms;
        if (!(h > 0.0) || h > 100.0 || !(g > 0.0) || g > 100.0) continue;
        hg.push_back(h); gg.push_back(g);
        sg.push_back(s[i].seen_ms - s[i - 1u].seen_ms);
        dtr.push_back(tr[i] - tr[i - 1u]);
        dnr.push_back(nr[i] - nr[i - 1u]);
        hslot.push_back(s[i].slot);
    }
    r.gaps = (unsigned)hg.size();
    r.game_gap = describe(gg); r.seen_gap = describe(sg); r.hand_gap = describe(hg);
    r.transfer = describe(tr); r.neural = describe(nr);
    const double game_med = r.game_gap.p50, hand_med = r.hand_gap.p50;
    for (size_t i = 0; i < hg.size(); ++i)
    {
        const double ex = hg[i] - hand_med;
        if (ex < late_ms) continue;
        ++r.c.late;
        if (hslot[i] >= 0 && hslot[i] < MAX_SLOTS) ++r.slot[hslot[i]].late;
        const double parts[3] = { gg[i] - game_med, dtr[i], dnr[i] };
        int big = 0;
        for (int k = 1; k < 3; ++k) if (parts[k] > parts[big]) big = k;
        if (parts[big] < 0.5 * ex) ++r.c.mixed;
        else if (big == 0) ++r.c.game;
        else if (big == 1) ++r.c.transfer;
        else ++r.c.neural;
    }
    for (unsigned lag = 2; lag <= 8u; ++lag)
    {
        const double a = autocorr(hg, lag);
        if (lag == 2u || a > r.best_r) { r.best_r = a; r.best_lag = lag; }
    }
    // the per-group delays, not their changes: a stage that is slow every Nth group repeats there
    std::vector<double> trv, nrv;
    for (size_t i = 1; i < s.size(); ++i) { trv.push_back(tr[i]); nrv.push_back(nr[i]); }
    r.game_r = autocorr(gg, r.best_lag);
    r.transfer_r = autocorr(trv, r.best_lag);
    r.neural_r = autocorr(nrv, r.best_lag);
    return r;
}

// "slot 0: n 210 late 3 transfer 28.4 neural 39.5 | slot 1: ..." (means in ms)
inline int format_slots(char *out, size_t n, const report &r)
{
    int w = 0;
    if (n) out[0] = 0;
    for (int i = 0; i < r.slots && w >= 0 && (size_t)w < n; ++i)
    {
        const slot_stats &k = r.slot[i];
        w += std::snprintf(out + w, n - (size_t)w, "%sslot %d: %u frames, late %u, transfer %.2f, neural %.2f",
                           i ? "; " : "", i, k.n, k.late, k.n ? k.transfer / k.n : 0.0, k.n ? k.neural / k.n : 0.0);
        if (k.nsplit > 0u && w >= 0 && (size_t)w < n)   // psc4
            w += std::snprintf(out + w, n - (size_t)w, " (wait %.2f, record %.2f, GPU + frame gen %.2f)",
                               k.wait / k.nsplit, k.record / k.nsplit, k.gpu / k.nsplit);
    }
    return w;
}

inline int format_stats(char *out, size_t n, const stats &s)
{
    return std::snprintf(out, n, "mean %.2f sd %.2f p5 %.2f p50 %.2f p95 %.2f, within 1 ms of p50 %.0f%%",
                         s.mean, s.sd, s.p5, s.p50, s.p95, s.within1);
}

}}   // namespace mgpu::pace_source
