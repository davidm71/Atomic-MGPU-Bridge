// ---------------------------------------------------------------------------
// depth_source.hpp - GD1 (LR277): the rules behind DepthGrabFromDLSS. Portable:
// tests/depth_source_test.cpp. The D3D12 half is depth_grab.cpp.
// ---------------------------------------------------------------------------
#pragma once
#include <cmath>

namespace mgpu
{
namespace depth_source
{
struct rect { unsigned x = 0, y = 0, w = 0, h = 0; };

// The part of the game's depth texture that holds the picture: what the game told its DLSS, else the whole texture.
// false: the two do not fit together, so nothing is read.
inline bool part(unsigned tex_w, unsigned tex_h, bool told, rect r, rect &out)
{
    if (tex_w < 16u || tex_h < 16u) return false;
    if (!told || r.w == 0u || r.h == 0u) { out = rect{ 0u, 0u, tex_w, tex_h }; return true; }
    if (r.w > tex_w || r.h > tex_h || r.x > tex_w - r.w || r.y > tex_h - r.h || r.w < 16u || r.h < 16u) return false;
    out = r;
    return true;
}

// The format a shader reads the depth plane with. 0: not a format depth comes in. Numbers are DXGI_FORMAT.
inline unsigned read_format(unsigned f)
{
    switch (f)
    {
    case 19: case 20: case 21: return 21;              // R32G8X24 typeless, D32S8 -> R32_FLOAT_X8X24
    case 39: case 40: case 41: return 41;              // R32 typeless, D32, R32F
    case 44: case 45: case 46: return 46;              // R24G8 typeless, D24S8 -> R24_UNORM_X8
    case 53: case 55: case 56: return 56;              // R16 typeless, D16, R16 UNORM
    case 54: return 54;                                // R16F
    }
    return 0;
}

// LR279. Ray Reconstruction may be given distances from the camera instead of a depth buffer (007 First Light: its DLSS is
// Ray Reconstruction). said: what the game told NVIDIA, 1 a depth buffer, 0 distances, -1 nothing (NVIDIA then reads
// distances). A texture the card has depth-tested against holds a depth buffer whatever was said.
inline bool distances(bool ray_reconstruction, int said, bool depth_tested) { return ray_reconstruction && said != 1 && !depth_tested; }
// Formats only a depth buffer has.
inline bool depth_only(unsigned f) { return f == 19u || f == 20u || f == 40u || f == 44u || f == 45u || f == 55u; }

// From a distance to what a depth buffer holds: (a * z + b) / (c * z + d), z = sign * distance.
struct lens { float a = 0, b = 0, c = 1, d = 0, sign = 1; bool game = false; };
inline float bent(const lens &l, float dist)
{
    if (!(std::fabs(dist) > 1e-6f) || !(std::fabs(dist) < 1e30f)) return l.c != 0 ? l.a / l.c : 0.0f;   // nothing there: the far end
    const float z = l.sign * std::fabs(dist), v = (l.a * z + l.b) / (l.c * z + l.d);
    return v < 0 ? 0.0f : v > 1 ? 1.0f : v;
}
// From the game's own view-to-clip matrix when it is a usable one (either layout), else as a camera with its near end at 0.1.
// Only the scale is a guess then: what is nearer and by what ratio stays right.
inline lens from_matrix(const float *m, bool inverted)
{
    for (int t = 0; m != nullptr && t < 2; ++t)
    {
        lens l; l.a = m[10]; l.b = t == 0 ? m[14] : m[11]; l.c = t == 0 ? m[11] : m[14]; l.d = m[15]; l.game = true;
        if (!(std::fabs(std::fabs(l.c) - 1.0f) < 1e-3f) || !(std::fabs(l.d) < 1e-3f) || !std::isfinite(l.a) || !std::isfinite(l.b) || l.b == 0.0f) continue;
        l.sign = l.c < 0 ? -1.0f : 1.0f;
        const auto raw = [&](float dist) { const float z = l.sign * dist; return (l.a * z + l.b) / (l.c * z + l.d); };
        const float close = raw(1e3f), far_ = raw(1e5f);
        if (!(close > -0.01f && close < 1.01f && far_ > -0.01f && far_ < 1.01f) || (close > far_) != inverted) continue;
        return l;
    }
    lens l; l.a = inverted ? 0.0f : 1.0f; l.b = inverted ? 0.1f : -0.1f;
    return l;
}

// Which map goes with this frame. One call to frame() per frame of the game, with the number of maps drawn into the
// texture in use (0 for a new texture: LR278) and whether the last one has the size wanted.
struct chooser
{
    unsigned long long last = 0;
    unsigned age = 0;
    // A game that prepares frames ahead may hand over two in one interval and none in the next: one frame of grace.
    // (The card does the work in order, so the texture still holds this frame's map or the one before.)
    bool frame(unsigned long long taken, bool same_size)
    {
        if (taken != last) { last = taken; age = 0; }
        else if (age < 1000u) ++age;
        return taken != 0ull && age <= 1u && same_size;
    }
    // A new texture: nothing counts until the first map is in it.
    void clear() { last = 0; age = 0; }
    // Switched on again: what is in the texture is old, whatever its number. The next map counts.
    void stale(unsigned long long taken) { last = taken; age = 2u; }
};

// ---- LR281: DepthGrabFromDLSS=2, the mod decides ----
// A few lines of both maps are looked at now and then. The game's own map is preferred: it is what the game gives NVIDIA.
// It is given up only on evidence. LR282: one value in 98% of the picture counts as empty (99% zeros with a few real
// values used to pass as good), and parts that only ReShade's map shows count, when the two agree everywhere else. Sky is
// no evidence: it is empty in both.
struct look
{
    unsigned n = 0, bad = 0, far_ = 0, same = 0, votes = 0; float lo = 0, hi = 0, top = 0, end = 0;   // top: the most frequent value, if one has the majority
    explicit look(float far_end = 0) : end(far_end) {}
    static bool like(float a, float b) { return std::fabs(a - b) <= 1e-6f + 1e-4f * std::fabs(b); }
    static bool usable(float v) { return v >= -0.001f && v <= 1.001f; }   // false for not-a-number, too
    bool is_far(float v) const { return std::fabs(v - end) <= 1e-6f; }
    void add(float v)
    {
        ++n;
        if (!usable(v)) { ++bad; return; }
        if (n - bad == 1u) { lo = hi = v; } else { lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
        if (is_far(v)) ++far_;
        if (votes == 0u) { top = v; votes = 1u; } else if (like(v, top)) ++votes; else --votes;
    }
    void again(float v) { if (usable(v) && like(v, top)) ++same; }   // second pass: how much of it the majority value is
    bool broken() const { return n == 0u || bad * 50u > n; }         // more than 2%
    bool empty() const { return !(hi - lo > 1e-6f) || same * 50u >= (n - bad) * 49u; }   // one value in 98%
    float covered() const { return n == 0u ? 0.0f : (float)(n - bad - far_) / (float)n; }
};
// The two maps against each other, at the same places.
struct both
{
    unsigned pairs = 0, agree = 0;    // places far enough apart in depth in both: is the same one nearer
    unsigned shown = 0, missing = 0;  // where ReShade's shows something, and the game's has only the far end there
    bool trust() const { return pairs >= 50u && agree * 10u >= pairs * 9u; }
    float holes() const { return shown == 0u ? 0.0f : (float)missing / (float)shown; }
};
enum class verdict { unknown, good, bad };
enum class reason { none, values, empty, parts };
// invalid: the share of the game's own texture that held no usable value, counted before they were replaced by 0 (< 0: not known)
inline verdict judge_map(const look &game, float invalid, const look *reshade, const both *cmp, reason *why = nullptr)
{
    const auto say = [&](reason r, verdict v) { if (why != nullptr) *why = r; return v; };
    if (game.broken() || invalid > 0.02f) return say(reason::values, verdict::bad);
    const bool other = reshade != nullptr && !reshade->broken() && !reshade->empty();
    if (game.empty()) return other ? say(reason::empty, verdict::bad) : say(reason::none, verdict::unknown);   // both empty: a menu
    if (other && cmp != nullptr && cmp->trust() && cmp->shown * 20u >= reshade->n && cmp->holes() > 0.25f) return say(reason::parts, verdict::bad);
    return say(reason::none, verdict::good);
}
// One look is not enough to leave a map that has been good: a menu or a loading screen passes. Coming back is quicker.
// A look that says nothing leaves the evidence as it is; three of them in a row end it (LR282): it was about another scene.
struct decider
{
    bool rejected = false, seen_good = false; int bad = 0, good = 0, idle = 0;
    bool add(verdict v)   // true: the decision changed
    {
        if (v == verdict::unknown) { if (++idle >= 3) bad = good = 0; return false; }
        idle = 0;
        if (v == verdict::good)
        {
            seen_good = true; bad = 0;
            if (rejected && ++good >= 2) { rejected = false; good = 0; return true; }
        }
        else
        {
            good = 0;
            if (!rejected && ++bad >= (seen_good ? 5 : 2)) { rejected = true; bad = 0; return true; }
        }
        return false;
    }
};
} // namespace depth_source
} // namespace mgpu
