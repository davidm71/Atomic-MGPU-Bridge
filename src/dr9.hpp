// LR137 (DR9): the dynamic resolution steered by how EVENLY frames become ready.
//
// What the logs showed (LR131-136): with NR at ~67% the neural job is short and
// starts after the last in-between frame - 74-91% of frames ready within 1 ms
// of the mean gap. When the dynamic resolution climbs on "headroom" (to ~82%)
// the job lengthens, starts on top of the in-between frames, and only 37-56%
// are within 1 ms. The card is only ~50% busy then, so the busy-based rules
// (DR3/SM2) see nothing wrong and never step down.
//
// DR9 reads the share of ready gaps within 1 ms of the mean (pace_probe::
// evenness, every 2 s, random spikes ignored) and:
//   - two readings in a row under 65%: NR down 2 points (to a floor of 60%);
//   - after a step, two settle readings before the next judgement;
//   - a step that did not help by 5 points counts against it; three such
//     steps and it gives up: the scale goes back to where the streak began
//     and DR9 holds for 5 minutes;
//   - after a step down the scale stays at or below the new value for 2 minutes
//     (no climbing straight back into the bad state);
//   - a step up needs three readings in a row at 78% or better (6 s).
// Pure logic - no Windows, no clock of its own - so it is tested on Linux.
#pragma once

namespace mgpu
{
namespace dr9
{
struct params
{
    double bad = 0.65;          // a reading under this is uneven
    double good = 0.78;         // a reading at this or better is even
    int bad_n = 2;              // uneven readings in a row before a step
    int good_n = 3;             // even readings in a row before a step up may happen
    int step = 20;              // x10: 2 points
    int floor = 600;            // x10: DR9 never goes below 60%
    double improve = 0.05;      // a step that does not lift the reading this much did not help
    int give_up = 3;            // that many steps that did not help: restore and hold
    double ceil_s = 120.0;      // after a step down, no going above it for this long
    double hold_s = 300.0;      // after giving up
};

enum class act { none, down, restore, at_floor, held };

struct decision
{
    act what = act::none;
    int next = 0;          // x10
    int noeff = 0;
};

struct ctl
{
    unsigned used_seq = 0;      // the last reading acted on
    unsigned step_seq = 0;      // the reading count at the last step
    bool stepped = false;       // a streak of steps is running
    int start = 0;              // the scale where it began (x10)
    double before = -1.0;       // the reading the last step was taken on
    int noeff = 0;
    int ceiling = 0;            // x10; 0 = none
    double ceil_until = 0.0;    // s
    double hold_until = 0.0;    // s
    unsigned judged_seq = 0;    // the step (by step_seq) already judged
    unsigned long long downs = 0, restores = 0;

    void reset() { *this = ctl{}; }

    // A fresh reading: seq = readings so far, within = the reading (0..1),
    // bad_run = uneven readings in a row, cur / lo = scale and its lowest (x10).
    decision on_reading(unsigned seq, double within, int bad_run, int cur, int lo, double now_s, const params &p)
    {
        decision d;
        d.next = cur;
        if (seq == used_seq || within < 0.0) return d;
        used_seq = seq;
        if (within >= p.bad)
        {
            // Even enough: the streak is over (a step that got here helped).
            if (stepped && within >= p.good) { stepped = false; noeff = 0; before = -1.0; }
            return d;
        }
        if (now_s < hold_until) { d.what = act::held; return d; }
        if (bad_run < p.bad_n) return d;
        if (stepped && seq - step_seq < 3u) return d;    // one settle reading + two at the new scale
        // Each step is judged ONCE (LR139): at the floor the same step would otherwise
        // be judged again on every uneven reading and count as several failures.
        if (stepped && judged_seq != step_seq)
        {
            judged_seq = step_seq;
            if (within < before + p.improve) ++noeff; else noeff = 0;
            if (noeff >= p.give_up)
            {
                d.what = act::restore; d.next = start; d.noeff = noeff;
                hold_until = now_s + p.hold_s;
                stepped = false; noeff = 0; before = -1.0;
                ceiling = 0; ceil_until = 0.0;
                ++restores;
                return d;
            }
        }
        const int fl = lo > p.floor ? lo : p.floor;
        int nx = cur - p.step;
        if (nx < fl) nx = fl;
        if (nx >= cur) { d.what = act::at_floor; d.noeff = noeff; return d; }
        if (!stepped) { stepped = true; start = cur; noeff = 0; }
        before = within;
        step_seq = seq;
        ceiling = nx;
        ceil_until = now_s + p.ceil_s;
        d.what = act::down; d.next = nx; d.noeff = noeff;
        ++downs;
        return d;
    }

    // May the scale go up to `next` now? have = DR9 has readings at all (without
    // them - frame generation off, no probe - it does not stand in the way).
    bool may_up(int next, int good_run, bool have, double now_s, const params &p) const
    {
        if (!have) return true;
        if (now_s < hold_until) return good_run >= p.good_n;   // holding: no steps down, ups still need evenness
        if (good_run < p.good_n) return false;
        if (ceiling > 0 && now_s < ceil_until && next > ceiling) return false;
        return true;
    }
};
}  // namespace dr9
}  // namespace mgpu
