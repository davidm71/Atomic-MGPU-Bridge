// ---------------------------------------------------------------------------
// gen_last_adv.hpp - GL1 (LR136): send the group's LAST in-between frame a
// little early when the next frame's neural job is about to land on it.
// Portable; tested in tests/gen_last_adv_test.cpp.
//
// WHY. PD1 (LR131-LR135, RoboCop 40 x 4) showed where the neural job starts
// within a group is set by  start ~ game frame time - job length : the group is
// handed over when the job before finishes, the next job starts when the next
// frame has crossed from the game's card. That makes two stable states:
//  - good: the job (8-10 ms) starts after the last in-between frame, collides
//    only with the real frame, stays short -> 74-91 % of frames ready on time;
//  - bad: a longer job (11-13 ms, slowed by collisions) ends later, so the next
//    one starts EARLIER in its group, on the last in-between frame or before ->
//    more collisions, longer jobs -> 37-47 %.
// Holding the job back (NG1, LR135) stretched the whole cycle (42 -> 33 fps).
// Sending the last in-between frame up to ~1.5 ms early instead adds no
// waiting: it gets out before the job starts, the job runs uncontended and
// shorter, the next one starts later - back in the good state - and the
// advance relaxes to 0 by itself.
//
// THE SIGNAL. x = the neural job's GPU start - the Present call of the group's
// last in-between frame (GPU timestamps via PD1, joined ~0.25 s late; never
// Windows' frame statistics). x < margin: the job starts on top of it.
// THE CONTROL. Once per group: the median of the last 15 x; below the margin
// the advance grows by `rate`, above margin + relax it shrinks by `rate`,
// between it holds; 0 .. max_ms. Slow on purpose (the signal is 0.25 s old).
// ---------------------------------------------------------------------------
#pragma once
#include <algorithm>   // std::min / std::max

namespace mgpu
{
namespace gen_last
{
struct params
{
    double margin_ms = 1.0;   // the job should start at least this long after the frame's Present call
    double relax_ms = 1.0;    // ... and this much more before the advance shrinks
    double max_ms = 1.5;      // the most the frame is sent early
    double rate_ms = 0.05;    // change per group (~2 ms/s at 40 groups/s)
};

struct ctl
{
    static constexpr unsigned N = 15;
    double xs[N] = {};
    unsigned n = 0, pos = 0;
    double adv = 0.0;                 // ms the last in-between frame is sent early, now
    // Window stats (cleared by clear_window).
    unsigned long long samples = 0, before = 0, groups = 0, at_max = 0;
    double adv_sum = 0.0, adv_max = 0.0;
    double x_lo = 0.0, x_hi = 0.0;    // range of samples this window

    void reset() { *this = ctl{}; }
    void clear_window() { samples = before = groups = at_max = 0; adv_sum = adv_max = 0.0; x_lo = x_hi = 0.0; }

    // One neural job, resolved against the group's last in-between frame.
    void add(double x)
    {
        if (!(x == x)) return;
        xs[pos] = x; pos = (pos + 1u) % N; if (n < N) ++n;
        if (samples == 0 || x < x_lo) x_lo = x;
        if (samples == 0 || x > x_hi) x_hi = x;
        ++samples;
        if (x < 0.0) ++before;
    }
    // Median of the kept samples (n > 0).
    double median() const
    {
        double t[N];
        for (unsigned i = 0; i < n; ++i)   // insertion sort: 15 values at most
        {
            const double v = xs[i];
            unsigned j = i;
            while (j > 0u && t[j - 1u] > v) { t[j] = t[j - 1u]; --j; }
            t[j] = v;
        }
        return (n % 2u) ? t[n / 2u] : 0.5 * (t[n / 2u - 1u] + t[n / 2u]);
    }
    // Once per group. Returns the advance to use for the next group's last
    // in-between frame. Needs a few samples before it moves.
    double update(const params &p)
    {
        ++groups;
        if (n >= 5u)
        {
            const double m = median();
            if (m < p.margin_ms) adv = std::min(adv + p.rate_ms, p.max_ms);
            else if (m > p.margin_ms + p.relax_ms) adv = std::max(adv - p.rate_ms, 0.0);
        }
        if (adv > p.max_ms) adv = p.max_ms;
        if (adv < 0.0) adv = 0.0;
        adv_sum += adv;
        if (adv > adv_max) adv_max = adv;
        if (adv >= p.max_ms - 1e-9 && p.max_ms > 0.0) ++at_max;
        return adv;
    }
    // The group size changed, or the frames were off the grid: start over.
    void restart() { n = pos = 0; adv = 0.0; }
};

// When the last in-between frame (index ng-1 of ng) is due, ms after t0, given
// its normal due time and the advance - never earlier than half a step after
// the frame before it.
inline double due_last(double normal_due, double prev_due, double step, double adv)
{
    double d = normal_due - (adv > 0.0 ? adv : 0.0);
    const double floor_due = prev_due + 0.5 * step;
    return d < floor_due ? floor_due : d;
}
}  // namespace gen_last
}  // namespace mgpu
