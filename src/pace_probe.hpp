// ---------------------------------------------------------------------------
// pace_probe.hpp - PD1 (LR131): where frame generation's uneven screen timing
// comes from. DIAGNOSTIC, measure only (PacingProbe=1), present thread only.
// Portable; tested in tests/pace_probe_test.cpp.
//
// WHY. PresentMon (RoboCop 40 x 4, 2026-12-01, AMD and NVIDIA frame generation
// alike) showed the bridge SENDS frames fairly evenly (64-79 % of the gaps
// between Present calls within 1 ms of the mean) but they REACH THE SCREEN
// unevenly (31-34 % within 1 ms), with a pile-up at ~4.2 ms - frames held up,
// then shown back to back. Windows' own frame statistics cannot say why (they
// failed validation on G-SYNC, LR130-fp5m1). GPU timestamps can: the drawing
// list of every presented frame already carries two (GT1, gputime.cpp). This
// turns them into, per frame and per slot:
//   wait       = GPU start of the frame's drawing - its ExecuteCommandLists;
//                the time the drawing queued behind other work on the card,
//   draw       = GPU end - GPU start,
//   after call = GPU end - the Present call: the earliest the frame could be
//                shown, relative to when Windows was told to show it,
//   ready gap  = GPU end of one frame - GPU end of the frame before: when the
//                frames were really ready, to set beside the SEND gap (Present
//                call to Present call, = PresentMon MsBetweenPresents) and
//                PresentMon's screen gap (MsBetweenDisplayChange).
// And, for a sample of frames, how much of the wait and of the drawing the
// neural stage's queue was running (neural rendering / frame generation):
// whether the drawing waited BEHIND it.
//
// It changes nothing: no timing, no queue, no priority. If the ready gaps are
// as uneven as the screen's while the send gaps are even, and the waits line
// up with neural work, the cause is the card's scheduling, and the fix to try
// next is the present path's priority.
// ---------------------------------------------------------------------------
#pragma once
#include <cmath>

namespace mgpu
{
namespace pace_probe
{
constexpr unsigned MAX_SLOTS = 9;      // 0 = the real frame, 1..8 = in-between frames (FP2's numbering)
constexpr unsigned BINS = 500;         // 0.1 ms bins, 0 to 50 ms
constexpr unsigned NO_SLOT = 255;      // a frame outside a group (or the even clock): counted overall only

// A distribution in 0.1 ms bins: mean, spread, quantiles, share near the mean.
struct hist
{
    unsigned long long n = 0, under = 0, over = 0;   // under: negative values; over: 50 ms or more
    double sum = 0.0, sumsq = 0.0;
    unsigned bin[BINS] = {};

    void add(double ms)
    {
        if (!(ms == ms)) return;   // NaN
        ++n; sum += ms; sumsq += ms * ms;
        if (ms < 0.0) { ++under; return; }
        const double b = ms * 10.0;
        if (b >= (double)BINS) { ++over; return; }
        ++bin[(unsigned)b];
    }
    void clear()
    {
        n = under = over = 0; sum = sumsq = 0.0;
        for (unsigned i = 0; i < BINS; ++i) bin[i] = 0;
    }
    double mean() const { return n ? sum / (double)n : 0.0; }
    double sd() const
    {
        if (n < 2) return 0.0;
        const double m = mean(), v = sumsq / (double)n - m * m;
        return v > 0.0 ? std::sqrt(v) : 0.0;
    }
    // q in 0..1; values below 0 count as 0, 50 ms or more as 50 (bin centres otherwise).
    double quantile(double q) const
    {
        if (n == 0) return 0.0;
        const double target = q * (double)n;
        double c = (double)under;
        if (c >= target && under) return 0.0;
        for (unsigned i = 0; i < BINS; ++i)
        {
            c += (double)bin[i];
            if (c >= target && bin[i]) return ((double)i + 0.5) / 10.0;
        }
        return (double)BINS / 10.0;
    }
    // Share (0..1) of the values within +-r ms of the mean (bin resolution).
    double within(double r) const
    {
        if (n == 0) return 0.0;
        const double m = mean();
        unsigned long long k = 0;
        for (unsigned i = 0; i < BINS; ++i)
        {
            const double c = ((double)i + 0.5) / 10.0;
            if (std::fabs(c - m) <= r + 1e-9) k += bin[i];
        }
        return (double)k / (double)n;
    }
};

// One presented frame, every time on the CPU's clock in ms.
struct sample
{
    unsigned slot = NO_SLOT;
    unsigned long long seq = 0;         // the frame's number on the present thread (consecutive)
    double submit = 0.0;                // ExecuteCommandLists of its drawing
    double call = 0.0;                  // its Present call
    double begin = 0.0, end = 0.0;      // its drawing on the GPU
    bool has_overlap = false;           // sampled: the neural stage's work around it is known
    double wait_busy = 0.0;             // ms of the wait the neural queue was running
    double draw_busy = 0.0;             // ms of the drawing the neural queue was running
};

// LR133: one list of the neural stage (neural rendering + frame generation) on the
// CPU's clock: when it was submitted and when it ran on the GPU.
struct nr_ival
{
    double submit = 0.0, a = 0.0, b = 0.0;
};

struct slot_acc
{
    hist wait, draw, after_call, ready_gap, send_gap;
    hist nr_left;                              // LR133: neural time left when this slot's drawing was submitted
    unsigned long long nr_running = 0;         // LR133: drawings submitted while a neural list ran
    unsigned long long nr_next = 0;            // LR133: neural lists whose next send was this slot
};

struct state
{
    hist send_gap, ready_gap, wait, draw, after_call;
    hist wait_nr_busy, wait_nr_idle;          // sampled waits of 0.5 ms or more, by what ran during them
    // LR133: the neural stage's lists against the sends.
    hist nr_left;                             // neural time left when a drawing was submitted while it ran
    unsigned long long draws_nr_running = 0;  // drawings submitted while a neural list ran
    unsigned long long draws_nr_jumped = 0;   // a neural list STARTED after the drawing was submitted, before it began
    hist nr_dur, nr_start_delay;              // list length on the GPU; GPU start - CPU submit
    hist nr_since_send, nr_until_send;        // its GPU start after the previous Present call / before the next
    hist nr_window;                           // previous Present call to the next one, around its start
    unsigned long long nr_n = 0, nr_hit = 0, nr_fits = 0;   // lists; that a drawing was submitted during; that would fit
    slot_acc sl[MAX_SLOTS];
    unsigned long long frames = 0, odd = 0;   // odd: impossible times (end before begin, begin before submit by > 1 ms)
    unsigned long long ov_n = 0;
    double ov_wait = 0.0, ov_wait_busy = 0.0, ov_draw = 0.0, ov_draw_busy = 0.0;
    // Continuity (kept across windows).
    unsigned long long prev_seq = 0;
    double prev_call = 0.0, prev_end = 0.0;
    bool have_prev = false;
    double max_gap = 100.0;                   // gaps longer than this (a pause, a hitch) are left out

    void add(const sample &s)
    {
        if (!(s.end >= s.begin) || s.begin < s.submit - 1.0) { ++odd; have_prev = false; return; }
        ++frames;
        const double w = s.begin - s.submit, d = s.end - s.begin, ac = s.end - s.call;
        wait.add(w); draw.add(d); after_call.add(ac);
        slot_acc *a = s.slot < MAX_SLOTS ? &sl[s.slot] : nullptr;
        if (a) { a->wait.add(w); a->draw.add(d); a->after_call.add(ac); }
        if (have_prev && s.seq == prev_seq + 1ull)
        {
            const double sg = s.call - prev_call, rg = s.end - prev_end;
            if (sg > 0.0 && sg < max_gap) { send_gap.add(sg); if (a) a->send_gap.add(sg); }
            if (rg >= 0.0 && rg < max_gap) { ready_gap.add(rg); if (a) a->ready_gap.add(rg); }
        }
        prev_seq = s.seq; prev_call = s.call; prev_end = s.end; have_prev = true;
        if (s.has_overlap)
        {
            ++ov_n;
            ov_wait += w > 0.0 ? w : 0.0; ov_wait_busy += s.wait_busy;
            ov_draw += d; ov_draw_busy += s.draw_busy;
            if (w >= 0.5) (s.wait_busy >= 0.5 * w ? wait_nr_busy : wait_nr_idle).add(w);
        }
    }
    // LR133: before add(): where the neural lists were when this drawing was submitted.
    // `v`: the neural lists near it (any order).
    void classify(const sample &s, const nr_ival *v, unsigned n)
    {
        slot_acc *a = s.slot < MAX_SLOTS ? &sl[s.slot] : nullptr;
        bool running = false, jumped = false;
        double left = 0.0;
        for (unsigned i = 0; i < n; ++i)
        {
            if (v[i].a <= s.submit && s.submit < v[i].b) { running = true; if (v[i].b - s.submit > left) left = v[i].b - s.submit; }
            else if (v[i].a > s.submit && v[i].a < s.begin) jumped = true;
        }
        if (running)
        {
            ++draws_nr_running; nr_left.add(left);
            if (a) { ++a->nr_running; a->nr_left.add(left); }
        }
        if (jumped) ++draws_nr_jumped;
    }
    // LR133: one neural list against the sends around it. prev_call / next_call: the
    // Present calls before and after its GPU start (0 = unknown); next_slot: the slot of
    // that next send; sends_during: drawings submitted while it ran; draw_ms: the
    // typical drawing (for "would it fit between two sends").
    void add_nr(const nr_ival &r, double prev_call, double next_call, unsigned next_slot, unsigned sends_during,
                double draw_ms)
    {
        if (!(r.b >= r.a)) return;
        ++nr_n;
        const double dur = r.b - r.a;
        nr_dur.add(dur);
        if (r.submit > 0.0) nr_start_delay.add(r.a - r.submit);
        if (sends_during) ++nr_hit;
        if (prev_call > 0.0) nr_since_send.add(r.a - prev_call);
        if (next_call > 0.0)
        {
            nr_until_send.add(next_call - r.a);
            if (next_slot < MAX_SLOTS) ++sl[next_slot].nr_next;
        }
        if (prev_call > 0.0 && next_call > prev_call)
        {
            const double w = next_call - prev_call;
            nr_window.add(w);
            if (dur + draw_ms <= w) ++nr_fits;
        }
    }
    // A frame that was never timed (lost list, a new chain): no gap across it.
    void gap() { have_prev = false; }
    // The 30 s window ends: the distributions start over, the continuity stays.
    // Field by field: the state is ~100 KB, so no temporary copy of it.
    void clear_window()
    {
        hist *all[] = { &send_gap, &ready_gap, &wait, &draw, &after_call, &wait_nr_busy, &wait_nr_idle,
                        &nr_left, &nr_dur, &nr_start_delay, &nr_since_send, &nr_until_send, &nr_window };
        for (hist *h : all) h->clear();
        for (unsigned i = 0; i < MAX_SLOTS; ++i)
        {
            sl[i].wait.clear(); sl[i].draw.clear(); sl[i].after_call.clear();
            sl[i].ready_gap.clear(); sl[i].send_gap.clear(); sl[i].nr_left.clear();
            sl[i].nr_running = sl[i].nr_next = 0;
        }
        draws_nr_running = draws_nr_jumped = nr_n = nr_hit = nr_fits = 0;
        frames = odd = ov_n = 0;
        ov_wait = ov_wait_busy = ov_draw = ov_draw_busy = 0.0;
    }
};
// LR137 (DR9): how evenly frames became ready over a short window (~2 s), for the
// dynamic resolution. The share of ready gaps within 1 ms of the window's mean.
// Random spikes are ignored, as asked: a gap over spike_x times the step (a
// background process, a driver hiccup) is counted, not used, and so are the
// next `after` gaps (the cadence catching up). A window with too few usable gaps
// gives no reading.
struct evenness
{
    hist h;
    unsigned skip = 0;
    unsigned long long spikes = 0, used = 0;
    double spike_x = 2.5;
    unsigned after = 3;

    void clear() { h.clear(); skip = 0; spikes = 0; used = 0; }
    // One ready gap (ms) and the step it should be.
    void add(double gap, double step)
    {
        if (!(gap == gap) || !(step > 0.0)) return;
        if (gap > spike_x * step || gap < 0.0) { ++spikes; skip = after; return; }
        if (skip > 0u) { --skip; return; }
        ++used;
        h.add(gap);
    }
    // -1: not enough gaps for a reading. Spikes are ignored while they are rare;
    // at 2% of the window or more they are the pattern, and count as uneven gaps.
    double reading(unsigned long long min_used = 150) const
    {
        if (used < min_used) return -1.0;
        const double w = h.within(1.0);
        const double all = (double)(used + spikes);
        return (double)spikes >= 0.02 * all ? w * (double)used / all : w;
    }
};
}  // namespace pace_probe
}  // namespace mgpu
