// scene_time.hpp - LR252 (FW6): when the scene in a shown frame was handed over by the game.
// The real frame: its own hand-over time. In-between frames: their share of the way there from the
// real frame before it. Any time unit. Tested by tests/scene_time_test.cpp.
#pragma once

namespace mgpu
{
namespace scene_time
{
// The way from the previous real frame, or 0 when there is none to use (first frame, a pause, a restart).
inline unsigned long long span(unsigned long long own, unsigned long long prev, unsigned long long longest)
{
    return own != 0ull && prev != 0ull && own > prev && own - prev < longest ? own - prev : 0ull;
}
// frac: 0 = the previous real frame, 1 = this one. 0 back = not known (no warp for that frame).
inline unsigned long long at(unsigned long long own, unsigned long long way, double frac)
{
    if (own == 0ull) return 0ull;
    if (way == 0ull || frac >= 1.0) return own;
    if (frac < 0.0) frac = 0.0;
    return own - way + (unsigned long long)((double)way * frac);
}
// LR253 (FT1): when the game handed each frame over, by frame number, noted as the seal is written. The seal
// itself is read only after the frame's work, too late for what is recorded into that work. Written and read
// under the stream lock; deeper than any backlog the ring allows. 0 = not that frame's: never a neighbour's.
struct stamp_log
{
    static constexpr unsigned N = 64u;
    unsigned long long frame[N] = {}, qpc[N] = {};
    void note(unsigned long long f, unsigned long long t) { if (f != 0ull) { frame[f % N] = f; qpc[f % N] = t; } }
    unsigned long long of(unsigned long long f) const { return f != 0ull && frame[f % N] == f ? qpc[f % N] : 0ull; }
    void clear() { for (unsigned i = 0; i < N; ++i) frame[i] = qpc[i] = 0ull; }
};
}   // namespace scene_time
}   // namespace mgpu
