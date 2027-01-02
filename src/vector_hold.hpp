// ---------------------------------------------------------------------------
// vector_hold.hpp - VH1 (LR275): when the arm may trust motion vectors that
// live in another texture every frame. Portable: tests/vector_hold_test.cpp.
//
// R99 waits for the SAME handle on 240 frames in a row before the ring slot is
// sized from it. 007 First Light hands its DLSS another texture of the same
// kind on every frame of play (log of 2027-01-01, RTX 4090 + 5080, AutoArm=0:
// 12,600 frames held, never 240 alike). Only a menu, where nothing rotates,
// could start it. The copy never needed one handle: it checks size and format.
//
// So the arm also takes: the game's own DLSS evaluate, one per frame, whose
// vectors have the same size and format 240 frames in a row. The shape is read
// inside the evaluate, where the texture is certainly alive.
// ---------------------------------------------------------------------------
#pragma once
#include "live_resize.hpp"

namespace mgpu
{
namespace vector_hold
{

const unsigned NEED = 240u;        // as R99's STABLE_NEED
const unsigned EARLY = 8u;         // as RB1: enough to make the ring meanwhile
const unsigned MISS_MAX = 8u;      // frames without an evaluate that do not start the count over

// One evaluate in one 64-bit word, so the two threads need no lock:
// width 16, height 16, format 8, running number 24 (never 0).
inline unsigned long long pack(unsigned w, unsigned h, unsigned fmt, unsigned seq)
{
    if (w == 0u || h == 0u || w > 0xFFFFu || h > 0xFFFFu || fmt == 0u || fmt > 0xFFu) return 0ull;
    return ((unsigned long long)w << 48) | ((unsigned long long)h << 32) | ((unsigned long long)fmt << 24) | (seq & 0xFFFFFFu);
}
inline live_resize::shape shape_of(unsigned long long p)
{
    live_resize::shape s;
    s.w = (unsigned)(p >> 48); s.h = (unsigned)((p >> 32) & 0xFFFFu); s.fmt = (unsigned)((p >> 24) & 0xFFu);
    return s;
}

struct counter
{
    unsigned long long last = 0ull;   // the word seen last
    unsigned same = 0u;               // evaluates in a row with one shape
    unsigned misses = 0u;             // frames in a row without one
    bool now = false;                 // THIS frame had an evaluate that counts: its texture is alive

    void clear() { *this = counter{}; }

    // Once per game frame. `word`: the last evaluate; `match`: its texture is the one the arm would size from.
    void frame(unsigned long long word, bool match)
    {
        now = false;
        if (word == last || word == 0ull)
        {
            if (++misses > MISS_MAX) same = 0u;
            return;
        }
        const live_resize::shape a = shape_of(word), b = shape_of(last);
        const bool alike = last != 0ull && live_resize::same(a, b);
        last = word; misses = 0u;
        if (live_resize::never_vectors(a.fmt)) { same = 0u; return; }
        same = alike ? same + 1u : 1u;
        now = match;   // the evaluates may run a frame ahead on another thread: no match is no reason to start over
    }
    bool ready() const { return now && same >= NEED; }
    bool early() const { return now && same >= EARLY; }
};

} // namespace vector_hold
} // namespace mgpu
