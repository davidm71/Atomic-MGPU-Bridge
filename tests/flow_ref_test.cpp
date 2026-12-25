// OF1 (LR188): the motion estimator on synthetic frames with known motion.
// Runs the CPU reference (src/flow_ref.hpp), which mirrors the shaders.
// Prints one line per case (what the estimator got) and checks the result
// against what that case should give. Portable; builds with g++/clang/MSVC.
//
// Convention checked: DLSS's - a vector is where the pixel was in the
// previous frame minus where it is now. Content moving right by +t gives -t.
#include "flow_ref.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

using namespace mgpu::flow_ref;

static int g_fail = 0;
static void require(bool ok, const char *what)
{
    if (!ok) { std::fprintf(stderr, "flow_ref: FAIL %s\n", what); ++g_fail; }
}

// ---- deterministic textures ----
static float hash2(int x, int y, uint32_t seed)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
}
// Value noise, 4 octaves: a natural-looking texture with detail at all scales.
static float tex(float x, float y, uint32_t seed)
{
    float v = 0, a = 0.5f, f = 1.0f / 32.0f;
    for (int o = 0; o < 4; ++o)
    {
        const float sx = x * f, sy = y * f;
        const int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
        float tx = sx - ix, ty = sy - iy;
        tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
        const float a00 = hash2(ix, iy, seed + o), a10 = hash2(ix + 1, iy, seed + o);
        const float a01 = hash2(ix, iy + 1, seed + o), a11 = hash2(ix + 1, iy + 1, seed + o);
        v += a * ((a00 + (a10 - a00) * tx) + ((a01 + (a11 - a01) * tx) - (a00 + (a10 - a00) * tx)) * ty);
        a *= 0.5f; f *= 2.0f;
    }
    return v;
}
static img make(int w, int h, const std::function<float(int, int)> &f)
{
    img m(w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) m.px(x, y) = f(x, y);
    return m;
}

// ---- measurement ----
struct stats { double median_err = 0, within1 = 0, mean_conf = 0; int n = 0; };
// Error against the expected vector (ex, ey) over pixels where pick(x,y) is true.
static stats measure(const result &r, const std::function<bool(int, int)> &pick,
                     const std::function<void(int, int, float &, float &)> &expect)
{
    std::vector<double> e;
    double conf = 0; int in1 = 0;
    const float scale = (float)r.w / (float)r.fin.w / 4.0f;   // full pixels per finest block
    for (int y = 0; y < r.h; ++y)
        for (int x = 0; x < r.w; ++x)
        {
            if (!pick(x, y)) continue;
            float ex = 0, ey = 0; expect(x, y, ex, ey);
            const double d = std::hypot(r.mx[(size_t)y * r.w + x] - ex, r.my[(size_t)y * r.w + x] - ey);
            e.push_back(d);
            if (d <= 1.0) ++in1;
            conf += r.fin.at((int)(x / (scale * 4.0f)), (int)(y / (scale * 4.0f))).z;
        }
    stats s;
    s.n = (int)e.size();
    if (s.n == 0) return s;
    std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
    s.median_err = e[e.size() / 2];
    s.within1 = (double)in1 / s.n;
    s.mean_conf = conf / s.n;
    return s;
}
static void line(const char *name, const result &r, const stats &s)
{
    std::printf("  %-34s median error %6.3f px | within 1 px %5.1f%% | confidence %.2f | cut %s (resid %.3f conf %.2f)\n",
                name, s.median_err, 100.0 * s.within1, s.mean_conf, r.cut.cut ? "YES" : "no",
                r.cut.mean_resid, r.cut.mean_conf);
}
static bool inner(int x, int y, int w, int h, int m) { return x >= m && y >= m && x < w - m && y < h - m; }

int main()
{
    const int W = 640, H = 360;
    const uint32_t S = 7;
    std::printf("flow_ref: OF1 estimator on synthetic frames (%dx%d unless noted)\n", W, H);

    // 1 static
    {
        img a = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        result r = estimate(a, a);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("static", r, s);
        require(s.within1 > 0.999 && s.median_err < 1e-3, "static image gives zero motion");
        require(!r.cut.cut, "static is not a cut");
    }
    // 2 integer translation: content moves (+7, -3) -> vector (-7, +3)
    {
        const float tx = 7, ty = -3;
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex(x - tx, y - ty, S); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 24); }, [&](int, int, float &ex, float &ey) { ex = -tx; ey = -ty; });
        line("translate (7,-3)", r, s);
        require(s.median_err < 0.5 && s.within1 > 0.9, "integer translation");
    }
    // 3 fractional translation (2.5, 1.25)
    {
        const float tx = 2.5f, ty = 1.25f;
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex(x - tx, y - ty, S); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 24); }, [&](int, int, float &ex, float &ey) { ex = -tx; ey = -ty; });
        line("translate (2.5,1.25)", r, s);
        require(s.median_err < 0.6 && s.within1 > 0.8, "fractional translation");
    }
    // 4 independently moving object: a 120x120 square moves (+10, 0) over a static background
    {
        const int ox = 200, oy = 120, sz = 120; const float mv = 10;
        auto bg = [&](int x, int y) { return tex((float)x, (float)y, S); };
        auto ob = [&](float x, float y) { return 0.3f + 0.7f * tex(x * 1.3f, y * 1.3f, S + 99); };
        img p = make(W, H, [&](int x, int y) { return (x >= ox && x < ox + sz && y >= oy && y < oy + sz) ? ob((float)x - ox, (float)y - oy) : bg(x, y); });
        img c = make(W, H, [&](int x, int y) { return (x >= ox + mv && x < ox + mv + sz && y >= oy && y < oy + sz) ? ob(x - mv - ox, (float)y - oy) : bg(x, y); });
        result r = estimate(p, c);
        stats so = measure(r, [&](int x, int y) { return x >= ox + mv + 12 && x < ox + mv + sz - 12 && y >= oy + 12 && y < oy + sz - 12; },
                           [&](int, int, float &ex, float &ey) { ex = -mv; ey = 0; });
        stats sb = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8) && (x < ox - 24 || x >= ox + sz + mv + 24 || y < oy - 24 || y >= oy + sz + 24); },
                           [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        // disocclusion: the strip the object uncovered (in the previous frame it was there, now background shows)
        stats sd = measure(r, [&](int x, int y) { return x >= ox && x < ox + (int)mv && y >= oy + 8 && y < oy + sz - 8; },
                           [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("moving object: object", r, so);
        line("moving object: background", r, sb);
        line("moving object: uncovered strip", r, sd);
        require(so.median_err < 0.6 && so.within1 > 0.85, "moving object tracked");
        require(sb.within1 > 0.97, "background around a moving object stays still");
        require(!r.cut.cut, "a moving object is not a cut");
    }
    // 5 repeating texture: stripes with an 8 px period moved 5 px (ambiguous by nature)
    {
        const float mv = 5;
        auto st = [&](float x, float y) { return 0.5f + 0.4f * std::sin(x * 6.2831853f / 8.0f) + 0.05f * tex(x, y, S); };
        img p = make(W, H, [&](int x, int y) { return st((float)x, (float)y); });
        img c = make(W, H, [&](int x, int y) { return st(x - mv, (float)y); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 24); }, [&](int, int, float &ex, float &ey) { ex = -mv; ey = 0; });
        line("repeating stripes (8 px), move 5", r, s);
        // LR192: the cost penalty (MVecEstSmooth) picks the look-alike that
        // agrees with the coarser levels; LR191 behaviour (0) is kept for comparison.
        require(s.within1 > 0.90, "repeating stripes: the right look-alike is picked (MVecEstSmooth)");
        params p0; p0.smooth_pct = 0;
        result r0 = estimate(p, c, p0);
        stats s0 = measure(r0, [&](int x, int y) { return inner(x, y, W, H, 24); }, [&](int, int, float &ex, float &ey) { ex = -mv; ey = 0; });
        line("  same, MVecEstSmooth=0 (LR191)", r0, s0);
    }
    // 5b LR193 fill: a flat 64x64 patch riding on a pan (7,-2). Nothing in the
    //    patch can be matched, so LR192 snaps it to zero; the fill gives it the
    //    confident motion around it.
    {
        const float dx = 7, dy = -2; const int fx = 260, fy = 140, fs = 64;
        auto sc = [&](float x, float y)
        { return (x >= fx && x < fx + fs && y >= fy && y < fy + fs) ? 0.45f : tex(x, y, S); };
        img p = make(W, H, [&](int x, int y) { return sc((float)x, (float)y); });
        img c = make(W, H, [&](int x, int y) { return sc(x - dx, y - dy); });
        auto patch = [&](int x, int y) { return x >= fx + dx + 4 && x < fx + dx + fs - 4 && y >= fy + dy + 4 && y < fy + dy + fs - 4; };
        auto ex = [&](int, int, float &ux, float &uy) { ux = -dx; uy = -dy; };
        result r = estimate(p, c);
        params p0; p0.fill = false;
        result r0 = estimate(p, c, p0);
        stats s = measure(r, patch, ex), s0 = measure(r0, patch, ex);
        line("flat patch in a pan (MVecEstFill)", r, s);
        line("  same, MVecEstFill=0 (LR192)", r0, s0);
        require(s.within1 > 0.9, "a flat patch in a pan takes the pan (MVecEstFill)");
    }
    // 5c LR193 depth: a 140x100 object at 1/4 of the background's distance
    //    moves (+12, 0) over a still background. Measured in a 6 px band on
    //    each side of the object's top and bottom edges (the uncovered strip on
    //    the left is excluded): plain bilinear blurs the two motions across a
    //    block; with the depth the edge follows the object.
    {
        const int ox = 220, oy = 120, ow = 140, oh = 100; const float mv = 12;
        auto bg = [&](int x, int y) { return tex((float)x, (float)y, S); };
        auto ob = [&](float x, float y) { return 0.3f + 0.7f * tex(x * 1.3f, y * 1.3f, S + 77); };
        auto in_obj = [&](int x, int y, float off) { return x >= ox + off && x < ox + off + ow && y >= oy && y < oy + oh; };
        img p = make(W, H, [&](int x, int y) { return in_obj(x, y, 0) ? ob((float)x - ox, (float)y - oy) : bg(x, y); });
        img c = make(W, H, [&](int x, int y) { return in_obj(x, y, mv) ? ob(x - mv - ox, (float)y - oy) : bg(x, y); });
        img d = make(W, H, [&](int x, int y) { return in_obj(x, y, mv) ? 0.4f : 0.1f; });   // reversed-Z nearness
        auto band = [&](int x, int y)
        {
            if (x < ox + mv + 8 || x >= ox + mv + ow - 8) return false;   // top/bottom edges only
            return (y >= oy - 6 && y < oy + 6) || (y >= oy + oh - 6 && y < oy + oh + 6);
        };
        auto ex = [&](int x, int y, float &ux, float &uy) { ux = in_obj(x, y, mv) ? -mv : 0.0f; uy = 0; };
        result r = estimate(p, c, params{}, nullptr, &d, true);
        result r0 = estimate(p, c);
        stats s = measure(r, band, ex), s0 = measure(r0, band, ex);
        line("object edge with depth (MVecEstDepth)", r, s);
        line("  same, no depth (LR192)", r0, s0);
        require(s.within1 > s0.within1 + 0.1 && s.within1 > 0.85, "depth keeps motion edges on the object (MVecEstDepth)");
        // standard (not reversed) depth: same result through nearness()
        img d2 = make(W, H, [&](int x, int y) { return 1.0f - d.at(x, y); });
        result r2 = estimate(p, c, params{}, nullptr, &d2, false);
        stats s2 = measure(r2, band, ex);
        require(std::fabs(s2.within1 - s.within1) < 1e-9, "standard and reversed depth give the same edges");
        // a half-size depth image (some games' depth is at render resolution)
        img dh = make(W / 2, H / 2, [&](int x, int y) { return d.at(x * 2, y * 2); });
        result rh = estimate(p, c, params{}, nullptr, &dh, true);
        stats sh = measure(rh, band, ex);
        line("  same, half-size depth", rh, sh);
        require(sh.within1 > s0.within1 + 0.05, "a half-size depth still helps");
    }
    // 6 flat image shifted: nothing to match -> no motion, low confidence
    {
        img a = make(W, H, [](int, int) { return 0.4f; });
        result r = estimate(a, a);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("flat grey", r, s);
        require(s.within1 > 0.999, "flat image gives zero motion");
        require(s.mean_conf < 0.2, "flat image has low confidence");
    }
    // 7 noise on a static image (sigma ~0.02): must not invent motion
    {
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S) + 0.04f * (hash2(x, y, 1) - 0.5f); });
        img c = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S) + 0.04f * (hash2(x, y, 2) - 0.5f); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("static + noise", r, s);
        require(s.within1 > 0.95, "noise does not create motion");
        require(!r.cut.cut, "noise is not a cut");
    }
    // 8 scene cut: two unrelated pictures
    {
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex((float)x * 0.7f + 333, (float)y * 0.7f + 77, S + 1000); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("scene cut", r, s);
        require(r.cut.cut, "unrelated pictures are a cut");
        require(s.within1 > 0.999, "a cut writes zero vectors");
    }
    // 9 fade (whole picture 25% darker, no motion): not a cut, no motion
    {
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return 0.75f * tex((float)x, (float)y, S); });
        result r = estimate(p, c);
        stats s = measure(r, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        line("fade 25% darker", r, s);   // reported: block matching on raw brightness is not fade-proof
    }
    // 10 search reach (LR191): about 20% of the width at every common resolution.
    //    A pan at 18% of the width must be found; at 30% it is out of reach for
    //    one frame on its own (it may be called a cut, which is the right answer).
    {
        struct rs { const char *name; int w, h; };
        const rs list[] = { { "1280x720", 1280, 720 }, { "1920x1080", 1920, 1080 }, { "2560x1440", 2560, 1440 },
                            { "3440x1440 UW", 3440, 1440 }, { "3840x2160 4K", 3840, 2160 },
                            { "5120x1440 super UW", 5120, 1440 } };
        std::printf("  reach by resolution (plan, then a pan at 18%% and 30%% of the width):\n");
        for (const rs &r : list)
        {
            const plan_t pl = plan(r.w, r.h);
            img p0 = make(r.w, r.h, [&](int x, int y) { return tex((float)x, (float)y, S); });
            const float near_ = std::floor(0.18f * r.w), far_ = std::floor(0.30f * r.w);
            img a = make(r.w, r.h, [&](int x, int y) { return tex(x - near_, (float)y, S); });
            img b = make(r.w, r.h, [&](int x, int y) { return tex(x - far_, (float)y, S); });
            result ra = estimate(p0, a), rb = estimate(p0, b);
            const int m = (int)far_ + 32;
            stats sa = measure(ra, [&](int x, int y) { return x >= m && inner(x, y, r.w, r.h, 32); },
                               [&](int, int, float &ex, float &ey) { ex = -near_; ey = 0; });
            stats sb = measure(rb, [&](int x, int y) { return x >= m && inner(x, y, r.w, r.h, 32); },
                               [&](int, int, float &ex, float &ey) { ex = -far_; ey = 0; });
            std::printf("    %-20s 1/%d, %d levels, coarsest +-%2d -> reach +-%4d px (%2d%%) | 18%%: err %5.2f px, %5.1f%% within %d px | 30%%: %s\n",
                        r.name, pl.s, pl.L, pl.rc, pl.reach, 100 * pl.reach / r.w, sa.median_err, 100.0 * sa.within1, 1,
                        rb.cut.cut ? "cut (out of reach)" : (sb.median_err < 2.0 ? "found" : "wrong"));
            require(pl.reach * 100 >= 17 * r.w, "reach is at least 17% of the width");
            require(sa.median_err < 0.5 * pl.s, "an 18% pan is found");
            require(sa.within1 > 0.95, "an 18% pan is found almost everywhere (LR192 no regression)");
        }
    }
    // 10b sustained, speeding-up pan (LR191 camera motion): each frame's pan is
    //     within last frame's camera motion + the coarsest window, so it keeps
    //     being found past the single-frame reach. Without it, the fast ones fail.
    {
        const int W2 = 2560, H2 = 1440;
        const float sp[] = { 0.10f, 0.18f, 0.26f, 0.34f, 0.42f };
        for (int g = 1; g >= 0; --g)
        {
            params pg; pg.global = (g == 1);
            state st;
            float pos = 0;
            img prev = make(W2, H2, [&](int x, int y) { return tex((float)x, (float)y, S); });
            std::printf("  speeding-up pan at %dx%d, camera motion %s:", W2, H2, g ? "ON " : "OFF");
            int found_fast = 0;
            for (float f : sp)
            {
                const float v = std::floor(f * W2);
                img cur = make(W2, H2, [&](int x, int y) { return tex(x - (pos + v), (float)y, S); });
                result r = estimate(prev, cur, pg, &st);
                const int m = (int)(v + 32);
                stats sv = measure(r, [&](int x, int y) { return x >= m && inner(x, y, W2, H2, 32); },
                                   [&](int, int, float &ex, float &ey) { ex = -v; ey = 0; });
                const bool ok = !r.cut.cut && sv.median_err < 1.0;
                std::printf(" %2.0f%%:%s", f * 100, ok ? "ok" : (r.cut.cut ? "cut" : "wrong"));
                if (f > 0.25f && ok) ++found_fast;
                pos += v; prev = cur;
            }
            std::printf("\n");
            if (g == 1) require(found_fast == 3, "with camera motion a speeding-up pan is followed past the single-frame reach");
        }
    }

    // 11 each LR188 change on its own (item: "incrementally, so their effects can be measured")
    {
        std::printf("  LR188 changes one at a time (within 1 px / confidence / cut):\n");
        struct cfg { const char *name; params p; };
        params p187; p187.zero_mean = false; p187.new_conf = false; p187.cut_ratio = 0.0f; p187.smooth_pct = 0; p187.fill = false;
        params pzm = p187; pzm.zero_mean = true;
        params pcf = p187; pcf.new_conf = true;
        params pct = p187; pct.cut_ratio = 0.6f;
        params pall; pall.smooth_pct = 0; pall.fill = false;   // LR188 as built (LR192's smoothing off)
        const cfg cfgs[] = { { "LR187 (all off)", p187 }, { "+ZeroMean", pzm }, { "+Conf", pcf }, { "+Cut", pct },
                             { "LR188 (all on)", pall } };
        img base = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img mov = make(W, H, [&](int x, int y) { return tex(x - 7.0f, y + 3.0f, S); });
        img fade = make(W, H, [&](int x, int y) { return 0.75f * tex((float)x, (float)y, S); });
        img flat = make(W, H, [](int, int) { return 0.4f; });
        img other = make(W, H, [&](int x, int y) { return tex((float)x * 0.7f + 333, (float)y * 0.7f + 77, S + 1000); });
        auto all = [&](int x, int y) { return inner(x, y, W, H, 24); };
        auto zero = [](int, int, float &ex, float &ey) { ex = 0; ey = 0; };
        auto mv = [](int, int, float &ex, float &ey) { ex = -7; ey = 3; };
        std::printf("    %-16s | %-22s | %-22s | %-22s | %-22s\n", "", "translate (7,-3)", "fade 25%", "flat grey", "scene cut");
        for (const cfg &c : cfgs)
        {
            result r1 = estimate(base, mov, c.p), r2 = estimate(base, fade, c.p), r3 = estimate(flat, flat, c.p),
                   r4 = estimate(base, other, c.p);
            stats s1 = measure(r1, all, mv), s2 = measure(r2, all, zero), s3 = measure(r3, all, zero), s4 = measure(r4, all, zero);
            auto cell = [](const stats &st, const result &r) {
                static char b[4][40]; static int i = 0; i = (i + 1) & 3;
                std::snprintf(b[i], sizeof b[i], "%5.1f%% / %.2f / %s", 100.0 * st.within1, st.mean_conf, r.cut.cut ? "cut" : "-");
                return (const char *)b[i];
            };
            std::printf("    %-16s | %-22s | %-22s | %-22s | %-22s\n", c.name, cell(s1, r1), cell(s2, r2), cell(s3, r3), cell(s4, r4));
        }
    }

    // 5d LR194: a roll-up shutter - horizontal slats (period 26 px, dark gap
    // lines, faint grime) with see-through holes in the upper half showing a
    // far background (depth 0.1 vs 0.5, moving at 0.2x). The camera pans for
    // 12 frames with state kept. What shimmers on screen is motion ACROSS the
    // slats (y here) that is wrong or jumps between frames, so that is scored:
    // slat pixels whose y motion is within 1 px, and whose y motion jumps
    // more than 1 px from the frame before (frames 3..12).
    {
        const int W = 640, H = 360;
        auto slat = [](float x, float y, bool &hole) {
            float py = std::fmod(y, 26.0f); if (py < 0) py += 26;
            float px = std::fmod(x, 40.0f); if (px < 0) px += 40;
            hole = false;
            if (py < 3) return 0.08f;
            const float base = 0.22f + 0.04f * std::sin(py * 0.5f) + 0.03f * tex(x * 0.5f, y * 0.5f, 5);
            if (y < 180 && py > 8 && py < 20 && px > 6 && px < 34)
            {
                const float ex = (px - 20) / 14, ey = (py - 14) / 6;
                if (ex * ex + ey * ey < 1) hole = true;
            }
            return base;
        };
        auto frame = [&](img &I, img &D, float cx, float cy) {
            I = img(W, H); D = img(W, H);
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x)
                {
                    bool hole; float v = slat(x + cx, y + cy, hole);
                    if (hole) { v = 0.55f + 0.3f * tex((x + cx * 0.2f) * 0.7f, (y + cy * 0.2f) * 0.7f, 9); D.px(x, y) = 0.1f; }
                    else D.px(x, y) = 0.5f;
                    I.px(x, y) = v + 0.004f * (hash2(x, y, (uint32_t)(cx * 7 + cy * 13)) - 0.5f);
                }
        };
        struct out { double ok, jump; };
        auto run = [&](float dx, float dy, const params &pr) {
            state st; img P, Dp; frame(P, Dp, 0, 0);
            std::vector<float> ly; double oks = 0, js = 0; int n = 0;
            for (int f = 1; f <= 12; ++f)
            {
                img C, D; frame(C, D, dx * f, dy * f);
                result r = estimate(P, C, pr, &st, &D, true);
                int ok = 0, tot = 0, jp = 0;
                for (int y = 24; y < H - 24; y += 2)
                    for (int x = 24; x < W - 24; x += 2)
                    {
                        bool hole; slat(x + dx * f, y + dy * f, hole);
                        if (hole) continue;
                        const float vy = r.my[(size_t)y * W + x]; ++tot;
                        if (std::fabs(vy - dy) <= 1) ++ok;
                        if (!ly.empty() && std::fabs(vy - ly[(size_t)y * W + x]) > 1) ++jp;
                    }
                if (f >= 3) { oks += (double)ok / tot; js += (double)jp / tot; ++n; }
                ly = r.my; P = C;
            }
            return out{ oks / n, js / n };
        };
        params p0; params pt; pt.temporal_pct = 5; params pb; pb.binomial = true;
        params pa; pa.temporal_pct = 5; pa.binomial = true;
        std::printf("  5d LR194 shutter, across-slat motion within 1 px / jumps > 1 px between frames:\n");
        std::printf("    %-10s | %-16s | %-16s | %-16s | %-16s\n", "pan", "LR193 defaults", "+Pyramid", "+Temporal 5", "both");
        const float pans[4][2] = { { 0, 5 }, { 10, 4 }, { 0, 2 }, { 6, 0 } };
        for (auto &pn : pans)
        {
            const out a = run(pn[0], pn[1], p0), b = run(pn[0], pn[1], pb), c = run(pn[0], pn[1], pt), d = run(pn[0], pn[1], pa);
            char nm[32]; std::snprintf(nm, sizeof nm, "(%g,%g)", pn[0], pn[1]);
            auto cell = [](const out &o) {
                static char bf[4][32]; static int i = 0; i = (i + 1) & 3;
                std::snprintf(bf[i], sizeof bf[i], "%5.1f%% / %5.1f%%", 100.0 * o.ok, 100.0 * o.jump);
                return (const char *)bf[i];
            };
            std::printf("    %-10s | %-16s | %-16s | %-16s | %-16s\n", nm, cell(a), cell(b), cell(c), cell(d));
            require(d.ok >= a.ok - 0.02 && d.jump <= a.jump + 0.02, "LR194 pyramid + temporal is no worse than LR193 on the shutter");
            if (pn[1] >= 4) require(d.ok > 0.85 && d.jump < 0.2, "LR194 pyramid + temporal holds the slats on a vertical pan");
        }
    }

    // 5e LR195 MVecEstCutGlobal: a fast turn that trips the cut test. The
    // cut limit is forced low so this pan is called a cut; without the key
    // the frame gets zero vectors (a frozen in-between frame = a pop), with
    // it every pixel gets the camera motion, close to the true pan.
    {
        const float tx = 21, ty = 2;
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex(x - tx, y - ty, S); });
        params a; a.cut_ratio = 0.0001f;
        params b = a; b.cut_global = true;
        result ra = estimate(p, c, a), rb = estimate(p, c, b);
        auto in = [&](int x, int y) { return inner(x, y, W, H, 32); };
        auto ex = [&](int, int, float &vx, float &vy) { vx = -tx; vy = -ty; };
        stats sa = measure(ra, in, ex), sb = measure(rb, in, ex);
        std::printf("  5e LR195 forced cut on a (21,2) pan: zero vectors err %.2f px | camera motion err %.2f px, within 1 px %.1f%%\n",
                    sa.median_err, sb.median_err, 100.0 * sb.within1);
        require(ra.cut.cut && rb.cut.cut, "the forced cut is a cut");
        require(sa.median_err > 15.0, "without MVecEstCutGlobal a cut gives zero vectors");
        // the camera motion comes from the coarsest level, so it is close but
        // not sub-pixel exact (about 2 px here) - against 21 px for zero.
        require(sb.median_err < 3.0 && sb.median_err * 5 < sa.median_err, "MVecEstCutGlobal gives the camera motion on a cut");
        // and nothing changes on a frame that is not a cut
        params d; d.cut_global = true;
        result rd = estimate(p, c, d), re = estimate(p, c);
        require(!rd.cut.cut && rd.mx == re.mx && rd.my == re.my, "MVecEstCutGlobal changes only cut frames");
    }

    // 5f LR197 MVecEstAnchor: a camera turn that speeds up and slows down
    // past vertical posts 26 px apart (textured wall above and below), with
    // an object crossing the other way. Last frame's motion lags behind the
    // turn, so with MVecEstTemporal alone the posts flip between look-alikes;
    // the anchor (this frame's camera motion) holds them. The crossing object
    // must keep its own motion.
    {
        const int TW = 640, TH = 360; const float PP = 26;
        auto hs = [](int x, int y, int s) { unsigned h = x * 374761393u + y * 668265263u + s * 2147483647u; h = (h ^ (h >> 13)) * 1274126177u; return (h ^ (h >> 16)) / 4294967295.0f; };
        auto vn = [&](float x, float y, int s) { const int xi = (int)std::floor(x), yi = (int)std::floor(y); const float fx = x - xi, fy = y - yi;
            const float a0 = hs(xi, yi, s), b0 = hs(xi + 1, yi, s), c0 = hs(xi, yi + 1, s), d0 = hs(xi + 1, yi + 1, s);
            return (a0 + (b0 - a0) * fx) + ((c0 + (d0 - c0) * fx) - (a0 + (b0 - a0) * fx)) * fy; };
        auto world = [&](float x, float y) {
            if (y >= 60 && y < 300) { float px = std::fmod(x, PP); if (px < 0) px += PP;
                return (px < 4 ? 0.1f : 0.35f + 0.03f * std::sin(px * 0.5f)) + 0.03f * vn(x * 0.5f, y * 0.5f, 5); }
            return 0.4f + 0.25f * vn(x * 0.15f, y * 0.15f, 7) + 0.1f * vn(x * 0.6f, y * 0.6f, 8); };
        const float sp[] = { 2, 4, 7, 10, 13, 15, 13, 10, 7, 4, 2, -3, -7, -11, -14, -11, -7, -3 };
        const int N = (int)(sizeof sp / sizeof sp[0]);
        auto run = [&](int temporal, int anchor, double &posts_ok, double &posts_jump, double &obj_ok, bool &same_as_off)
        {
            params pr; pr.smooth_pct = 2; pr.fill = true; pr.binomial = true; pr.temporal_pct = temporal;
            pr.cut_global = true; pr.anchor_pct = anchor;
            params off = pr; off.anchor_pct = 0;
            state st, st0; float cx = 0, ox = 420; const float odx = -6;
            auto frame = [&](float camx, float objx) { return make(TW, TH, [&](int x, int y) {
                if (y >= 140 && y < 220 && x >= objx && x < objx + 60) return 0.7f + 0.25f * vn((x - objx) * 0.4f, y * 0.4f, 11);
                return world(x + camx, (float)y) + 0.004f * (hs(x, y, (int)(camx * 7)) - 0.5f); }); };
            img pv = frame(cx, ox); std::vector<float> lx;
            posts_ok = posts_jump = obj_ok = 0; int n = 0; same_as_off = true;
            for (int f = 0; f < N; ++f)
            {
                const float dx = sp[f]; cx += dx; ox += odx;
                img cu = frame(cx, ox);
                result r = estimate(pv, cu, pr, &st);
                if (f < 3) { result r0 = estimate(pv, cu, off, &st0); if (anchor == 0 && (r0.mx != r.mx || r0.my != r.my)) same_as_off = false; }
                int o = 0, t = 0, j = 0, oo = 0, ot = 0;
                for (int y = 64; y < 296; y += 2)
                    for (int x = 24; x < TW - 24; x += 2)
                    {
                        const float vx = r.mx[(size_t)y * TW + x];
                        if (y >= 140 && y < 220 && x > ox + 8 && x < ox + 52) { ++ot; if (std::fabs(vx + odx) <= 1.5f) ++oo; continue; }
                        if (x >= ox - 12 && x < ox + 72 && y >= 128 && y < 232) continue;
                        ++t; if (std::fabs(vx - dx) <= 1) ++o;
                        if (!lx.empty() && std::fabs(vx - lx[(size_t)y * TW + x]) > std::fabs(dx - sp[f - 1]) + 1) ++j;
                    }
                if (f >= 2) { posts_ok += (double)o / t; posts_jump += (double)j / t; if (ot) obj_ok += (double)oo / ot; ++n; }
                lx = r.mx; pv = cu;
            }
            posts_ok *= 100.0 / n; posts_jump *= 100.0 / n; obj_ok *= 100.0 / n;
        };
        double ok0, j0, oo0, ok1, j1, oo1; bool s0, s1;
        run(20, 0, ok0, j0, oo0, s0);
        run(20, 20, ok1, j1, oo1, s1);
        std::printf("  5f LR197 turn past posts (T20): anchor off ok %.1f%% jump %.1f%% obj %.1f%% | anchor 20 ok %.1f%% jump %.1f%% obj %.1f%%\n",
                    ok0, j0, oo0, ok1, j1, oo1);
        require(ok0 < 70.0 && j0 > 30.0, "the turn reproduces the post flicker without the anchor");
        require(ok1 > 95.0 && j1 < 5.0, "MVecEstAnchor holds the posts during the turn");
        require(oo1 > 95.0, "MVecEstAnchor keeps the crossing object's own motion");
        require(s0 && s1, "the anchor path is deterministic");
    }

    // 6 LR201 MVecEstCutJump: a hard scene that creeps up to the cut limit and
    // sits there is not cut every few frames; a real cut (a jump) still is.
    {
        params pj; pj.cut_jump = 0.15f;
        params p0;   // jump off
        auto run = [&](const params &pr, const std::vector<float> &seq, int &cuts, int &held)
        {
            state st; cuts = 0; held = 0;
            for (float m : seq)
            {
                cut_info c; c.mean_resid = m; c.cut = m > pr.cut_ratio;
                cut_hold(c, pr, &st);
                cuts += c.cut ? 1 : 0; held += c.held ? 1 : 0;
            }
        };
        std::vector<float> hard;   // 0.30 rising to 0.60 over 40 frames, then 0.58..0.62
        for (int i = 0; i < 40; ++i) hard.push_back(0.30f + 0.30f * (float)i / 39.0f);
        for (int i = 0; i < 60; ++i) hard.push_back((i % 3 == 0) ? 0.62f : ((i % 3 == 1) ? 0.58f : 0.61f));
        int c0, h0, c1, h1;
        run(p0, hard, c0, h0);
        run(pj, hard, c1, h1);
        std::vector<float> real(30, 0.20f); real.push_back(0.90f); real.insert(real.end(), 10, 0.25f);
        int c2, h2; run(pj, real, c2, h2);
        std::vector<float> hard2(40, 0.55f); hard2.push_back(0.95f);   // a cut from one hard scene to another
        int c3, h3; run(pj, hard2, c3, h3);
        std::printf("  6 LR201 cut jump: near-limit scene cuts off %d / jump 0.15 %d (held %d); real cut %d; hard->hard cut %d\n",
                    c0, c1, h1, c2, c3);
        require(c0 >= 30, "without the jump the near-limit scene is cut again and again");
        require(c1 == 0 && h1 >= 30, "MVecEstCutJump holds the near-limit 'cuts' back");
        require(c2 == 1 && h2 == 0, "a real cut (a jump) is still a cut");
        require(c3 == 1, "a cut from one hard scene to another is still a cut");
        int c4, h4; run(p0, real, c4, h4);
        require(c4 == 1 && h4 == 0, "with the jump off the cut test is unchanged");
    }
    // 7 LR201 MVecEstCheck: the self-check is low for the right motion and high for a wrong one.
    {
        const float tx = 6, ty = -2;
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex(x - tx, y - ty, S); });
        const int bw = (W + 3) / 4, bh = (H + 3) / 4;
        field good(bw, bh), zero(bw, bh), half(bw, bh), mt(bw, bh);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
            {
                good.px(x, y) = vec4{ -tx, -ty, 1, 0 };
                zero.px(x, y) = vec4{ 0, 0, 1, 0 };
                half.px(x, y) = vec4{ -tx * 0.5f, -ty * 0.5f, 1, 0 };
                mt.px(x, y) = vec4{ 0, 0, 1, 0.05f };
            }
        check_info cg, cz, chf;
        (void)self_check(c, p, good, mt, true, &cg);
        (void)self_check(c, p, zero, mt, true, &cz);
        (void)self_check(c, p, half, mt, true, &chf);
        params pc; pc.check = true;
        result r = estimate(p, c, pc);
        params pn; result rn = estimate(p, c, pn);
        std::printf("  7 LR201 self-check: right motion %.3f (bad %.1f%%), half motion %.3f, no motion %.3f (bad %.1f%%); "
                    "estimator's own field %.3f (best match alone %.3f)\n",
                    cg.mean_err, 100.0 * cg.bad_frac, chf.mean_err, cz.mean_err, 100.0 * cz.bad_frac,
                    r.check.mean_err, r.check.mean_match);
        require(cg.mean_err < 0.1 && cg.bad_frac < 0.02, "the right motion leaves little unexplained");
        require(cz.mean_err > 0.5 && cz.bad_frac > 0.5, "no motion leaves most of the detail unexplained");
        require(chf.mean_err > cg.mean_err + 0.2, "half the motion is clearly worse than the right motion");
        require(r.check.n > 0 && r.check.mean_err < 0.2, "the estimator's own field passes its self-check");
        require(rn.mx == r.mx && rn.my == r.my, "the self-check changes no vector");
    }

    // 8 LR211 MVecEstFix: the repair puts a corrupted patch back, leaves a good field
    // alone, and gives a block nothing explains the camera motion.
    {
        const float tx = 6, ty = -2;
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex(x - tx, y - ty, S); });
        const int bw = (W + 3) / 4, bh = (H + 3) / 4;
        field good(bw, bh), bad(bw, bh), raw(bw, bh);
        int patch = 0;
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
            {
                good.px(x, y) = vec4{ -tx, -ty, 1, 0 };
                raw.px(x, y) = vec4{ -tx, -ty, 1, 0.05f };
                const bool in = x >= bw / 3 && x < bw / 3 + 3 && y >= bh / 3 && y < bh / 3 + 3;   // 3x3 corrupt patch
                bad.px(x, y) = in ? vec4{ 9, 7, 1, 0 } : vec4{ -tx, -ty, 1, 0 };
                patch += in ? 1 : 0;
            }
        field rg = repair(c, p, good, raw, true, true, -tx, -ty);
        field rb = repair(c, p, bad, raw, true, false, 0, 0);   // no camera motion: neighbours / matcher must do it
        field rc = repair(c, p, bad, bad, true, true, -tx, -ty); // matcher wrong too: camera motion must do it
        int same = 0, fixed_b = 0, fixed_c = 0;
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
            {
                same += (rg.at(x, y).x == good.at(x, y).x && rg.at(x, y).y == good.at(x, y).y) ? 1 : 0;
                fixed_b += (std::fabs(rb.at(x, y).x + tx) < 0.01f && std::fabs(rb.at(x, y).y + ty) < 0.01f) ? 1 : 0;
                fixed_c += (std::fabs(rc.at(x, y).x + tx) < 0.01f && std::fabs(rc.at(x, y).y + ty) < 0.01f) ? 1 : 0;
            }
        check_info cb, cf;
        (void)self_check(c, p, bad, raw, true, &cb);
        (void)self_check(c, p, rb, raw, true, &cf);
        params pf; pf.fix = true;
        result r1 = estimate(p, c, pf);
        params pn; result r0 = estimate(p, c, pn);
        double d = 0, e0 = 0, e1 = 0, ei0 = 0, ei1 = 0; int nd = 0, ni = 0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
            {
                const size_t i = (size_t)y * W + x;
                const double a0 = std::hypot(r0.mx[i] + tx, r0.my[i] + ty), a1 = std::hypot(r1.mx[i] + tx, r1.my[i] + ty);
                d = std::max(d, (double)std::fabs(r0.mx[i] - r1.mx[i]));
                e0 += a0; e1 += a1;
                if (inner(x, y, W, H, 16)) { ei0 += a0; ei1 += a1; ++ni; }
                nd += (std::fabs(r0.mx[i] - r1.mx[i]) > 0.01f) ? 1 : 0;
            }
        e0 /= (double)W * H; e1 /= (double)W * H; ei0 /= ni; ei1 /= ni;
        std::printf("     estimator vs the true motion: off %.3f px -> fix %.3f px (inside the 16 px border %.3f -> %.3f); %d px changed\n",
                    e0, e1, ei0, ei1, nd);
        std::printf("  8 LR211 repair: good field untouched %d/%d; corrupt %d-block patch fixed %d/%d (matcher) and "
                    "%d/%d (camera motion); self-check %.3f -> %.3f; estimator with fix differs by at most %.3f px\n",
                    same, bw * bh, patch, fixed_b, bw * bh, fixed_c, bw * bh, cb.mean_err, cf.mean_err, d);
        require(same == bw * bh, "the repair leaves a good field alone");
        require(fixed_b == bw * bh, "the matcher's vector or the neighbours' median puts a corrupt patch back");
        require(fixed_c == bw * bh, "with the matcher wrong too, the camera motion puts it back");
        require(cf.mean_err < cb.mean_err, "the repair lowers the self-check error");
        require(e1 <= e0 + 0.01 && ei1 <= ei0 + 0.01, "on clean motion the repair makes the estimator no worse");
    }
    // 9 LR214 MVecEstFix keeps the whole-frame scene cut for a real scene change
    //   (two unrelated pictures), but a change over part of the picture is not
    //   a whole-frame cut with the repair on (it is repaired per area).
    {
        img p = make(W, H, [&](int x, int y) { return tex((float)x, (float)y, S); });
        img c = make(W, H, [&](int x, int y) { return tex((float)x * 0.7f + 333, (float)y * 0.7f + 77, S + 1000); });
        img h = make(W, H, [&](int x, int y) { return x < W * 2 / 3 ? tex((float)x, (float)y, S) : tex((float)x * 0.7f + 333, (float)y * 0.7f + 77, S + 1000); });
        params pf; pf.fix = true;
        params pn;
        result rf = estimate(p, c, pf), rn = estimate(p, c, pn);
        result hf = estimate(p, h, pf), hn = estimate(p, h, pn);
        params pr = pf; pr.fix_cut = 0.85f;   // MVecEstFixCut raised above what this cut measures
        result rr = estimate(p, c, pr);
        stats s = measure(rf, [&](int x, int y) { return inner(x, y, W, H, 8); }, [](int, int, float &ex, float &ey) { ex = 0; ey = 0; });
        std::printf("  9 LR214 scene cut with MVecEstFix: unrelated pictures unexplained %.2f -> cut %s (without fix %s); "
                    "a third of the picture changed %.2f -> cut %s with fix (without fix %s); MVecEstFixCut 0.85 -> cut %s\n",
                    rf.cut.mean_resid, rf.cut.cut ? "yes" : "no", rn.cut.cut ? "yes" : "no",
                    hf.cut.mean_resid, hf.cut.cut ? "yes" : "no", hn.cut.cut ? "yes" : "no", rr.cut.cut ? "yes" : "no");
        require(rf.cut.cut, "a real scene change is a whole-frame cut with MVecEstFix too");
        require(s.within1 > 0.999, "with MVecEstFix a cut writes zero vectors (no camera motion here)");
        require(!hf.cut.cut, "with MVecEstFix a partial change is not a whole-frame cut");
        require(!rr.cut.cut, "MVecEstFixCut raises the whole-frame cut threshold");
    }

    if (g_fail == 0) std::printf("flow_ref: all checks passed\n");
    return g_fail == 0 ? 0 : 1;
}
