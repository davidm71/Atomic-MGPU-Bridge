// ---------------------------------------------------------------------------
// fg_first.hpp - FP1 (LR125). When the FIRST in-between frame of a pair is
// shown, without the even frame clock (FC1). Portable; tested in
// tests/fg_first_test.cpp.
//
// THE DEFECT. The present thread shows a pair's frames on a timetable counted
// from the hand-off (t0): in-between frame i at t0 + i*step, the real frame at
// t0 + N*step. Frame 0 had no slot of its own - it was shown "as soon as the
// thread got the pair": t0 + d, where d is the thread's wake-up, its
// bookkeeping and the present call's own start. Every later frame waits for
// its slot and is shown on time. So the gap before frame 0 came out step + d
// and the gap after it step - d: the short-long pattern the sweep reports as
// "gen1 long, gen2 short" (RoboCop 4x, 2026-11-29: 7.5 / 5.4 ms with bridge
// vsync on, 7.1 / 5.5 off, against 6.25 ms).
//
// THE FIX. The whole timetable moves by one offset: frame i at
// t0 + off + i*step, the real frame at t0 + off + N*step. off is a cautious
// estimate of d (its running mean plus twice its running spread), so frame 0
// is normally waiting for its slot like the others. Every gap is then step,
// including the one from the previous pair's real frame (both moved by off).
// The cost: every frame of the pair is shown about off later (~1 ms) - capped
// at 3 ms and at half a step, so the present thread is always free before the
// next pair arrives. FGFirstOnGrid=0 is LR124's timing exactly.
//
// LR126: MEASURED FALSE, OFF BY DEFAULT. On the rig (Black Myth, 2026-11-29)
// the hand-off-to-frame-0 time this corrects was 0.02-0.04 ms: the thread is
// not late. The pattern is real (gen1 7.1 / gen2 5.5 ms at 4x) but its cause is
// elsewhere - LR126's FP2 line splits each slot's gap to find it. Kept, off,
// for comparison (+f1).
// ---------------------------------------------------------------------------
#pragma once
#include <cmath>

namespace mgpu
{
namespace fg_first
{
struct params
{
    double alpha = 1.0 / 16.0;   // running average weight
    double k_dev = 2.0;          // offset = mean + k_dev * spread
    double cap_ms = 3.0;         // never more than this ...
    double cap_frac = 0.5;       // ... nor more than this share of a step
    unsigned warm = 8;           // pairs measured before the offset is used
};

struct est
{
    double mean = 0.0;           // ms from hand-off to "frame 0 could be shown"
    double dev = 0.0;            // its running mean absolute deviation
    unsigned n = 0;
    unsigned long long late = 0; // hand-offs taken more than a step late (not a wake-up time)

    void reset() { *this = est{}; }

    // d: ms from the hand-off to the moment the thread could show frame 0;
    // step: this pair's step in ms. Called for every pair, on or off, so
    // turning it on finds a warm estimate.
    void add(double d, double step, const params &p)
    {
        if (!(d >= 0.0) || !(step > 0.0)) return;
        if (d > step) { ++late; return; }   // the thread was busy or the pair waited: not its wake-up
        if (n == 0) { mean = d; dev = 0.0; }
        else
        {
            const double e = d - mean;
            mean += e * p.alpha;
            dev += (std::fabs(e) - dev) * p.alpha;
        }
        if (n < 1000000u) ++n;
    }

    // The offset for a pair with this step (0 while warming up).
    double offset(double step, const params &p) const
    {
        if (n < p.warm || !(step > 0.0)) return 0.0;
        double o = mean + p.k_dev * dev;
        double cap = step * p.cap_frac;
        if (p.cap_ms < cap) cap = p.cap_ms;
        if (o < 0.0) o = 0.0;
        if (o > cap) o = cap;
        return o;
    }
};

// When frame i of a pair (0 = first in-between, N = the real frame) is due,
// in ms after the hand-off.
inline double due(unsigned i, double step, double off) { return off + step * (double)i; }
}
}
