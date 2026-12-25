// depth_small.hpp - SD1 (LR239): SmallDepth - the depth goes across the bus at the game's own render size. The rules,
// free of Windows, so tests/depth_small_test.cpp runs them. mgpu_depth_tap.fx draws the depth into the upper left
// `region` of its full-size texture; only that region is copied. {0,0} = the whole texture, as before LR239.
#pragma once
#include "live_resize.hpp"

namespace mgpu { namespace depth_small {

struct dims { unsigned w = 0, h = 0; };
inline bool same(dims a, dims b) { return a.w == b.w && a.h == b.h; }
inline bool whole(dims a) { return a.w == 0u || a.h == 0u; }
inline unsigned pack(dims a) { return whole(a) ? 0u : (a.w << 16) | (a.h & 0xFFFFu); }
inline dims unpack(unsigned v) { dims d; d.w = v >> 16; d.h = v & 0xFFFFu; return d; }

// raw = the game's depth buffer as ReShade hands it over, out = the picture. Small only when that saves something
// (under 90% on both axes), it is plausibly this picture (its shape, at least a quarter on each axis).
inline dims choose(dims raw, dims out)
{
    if (whole(raw) || whole(out) || raw.w > 0xFFFFu || raw.h > 0xFFFFu) return dims{};
    if (raw.w * 10ull >= out.w * 9ull || raw.h * 10ull >= out.h * 9ull) return dims{};
    if (raw.w * 4ull < out.w || raw.h * 4ull < out.h) return dims{};
    if (!live_resize::same_aspect(raw.w, raw.h, out.w, out.h)) return dims{};
    return raw;
}
// A menu or a load screen shows other buffers for a moment: a new size must be asked for on this many frames in a row.
const unsigned STEADY = 30u;
struct follower
{
    dims cand, told; unsigned n = 0;   // told: the size last asked of the shader
    // now = what the shader draws, want = what it should. True: tell the shader `want`.
    bool step(dims now, dims want)
    {
        if (same(now, want)) { n = 0; return false; }
        if (whole(now) && !whole(want) && same(want, told)) { n = 0; return true; }   // an effect reload reset the shader
        if (n == 0u || !same(cand, want)) { cand = want; n = 1u; return false; }
        if (++n < STEADY) return false;
        n = 0; told = want; return true;
    }
};
// The size to copy from a texture of full size `tex`: the region if it lies inside, else all of it.
inline dims copy_size(dims region, dims tex)
{
    return (whole(region) || region.w > tex.w || region.h > tex.h) ? tex : region;
}

} }
