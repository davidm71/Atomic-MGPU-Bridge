// OF1 (LR188): a CPU reference of the OF1 motion estimator, step for step
// the same as the shaders in flow_est.cpp (same clamping, candidate order,
// thresholds, rounding). It exists so the algorithm can be measured on
// synthetic images with known motion (tests/flow_ref_test.cpp) on any
// machine - the shaders themselves only run on the neural card.
//
// KEEP IN STEP WITH kHLSL IN flow_est.cpp. A change to one is a change to
// both; the test's numbers describe the shader only while they match.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mgpu::flow_ref
{
    struct img
    {
        int w = 0, h = 0;
        std::vector<float> p;
        img() = default;
        img(int w_, int h_) : w(w_), h(h_), p((size_t)w_ * (size_t)h_, 0.0f) {}
        float at(int x, int y) const
        {
            x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1);
            return p[(size_t)y * (size_t)w + (size_t)x];
        }
        float &px(int x, int y) { return p[(size_t)y * (size_t)w + (size_t)x]; }
    };

    struct vec4 { float x = 0, y = 0, z = 0, w = 0; };

    struct field
    {
        int w = 0, h = 0;
        std::vector<vec4> v;
        field() = default;
        field(int w_, int h_) : w(w_), h(h_), v((size_t)w_ * (size_t)h_) {}
        const vec4 &at(int x, int y) const
        {
            x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1);
            return v[(size_t)y * (size_t)w + (size_t)x];
        }
        vec4 &px(int x, int y) { return v[(size_t)y * (size_t)w + (size_t)x]; }
    };

    struct params
    {
        // LR188 switches, each its own mgpu.ini key so its effect can be
        // measured alone. Defaults = the LR188 behaviour.
        bool zero_mean = true;    // MVecEstZeroMean: each window's own average is removed before comparing
        // LR211 (MVecEstFix, 0 = off): after SMOOTH, each block the final field
        // leaves badly off (self-check error > 0.5) re-tests the camera motion,
        // its 8 neighbours' median and the matcher's own vector, and keeps the
        // best when it is under 0.8x its own error; a block nothing explains
        // (all >= 1.0) takes the camera motion. Scene cuts are then decided per
        // area. LR214: the WHOLE-frame cut applies with fix on too (LR211 had
        // turned it off): a real scene change has no motion to repair. By
        // default at the same threshold (cut_ratio); fix_cut above it raises
        // the bar while fix is on. Kernel 13 in flow_est.cpp.
        bool fix = false;
        float fix_cut = 0.0f;     // MVecEstFixCut (LR214): 0 = same as cut_ratio; higher = fewer whole-frame cuts with fix
        bool new_conf = true;     // MVecEstConf: confidence needs detail as well as a good match
        // MVecEstCut: scene cut when, over the blocks with detail, the best
        // matches leave more than this share of the detail unexplained on
        // average. 0 = off.
        float cut_ratio = 0.6f;
        // LR201 (MVecEstCutJump, 0 = off): a cut also needs the unexplained
        // share to JUMP by more than this above its recent level (a running
        // average, 1/4 per frame). A hard scene that sits near cut_ratio frame
        // after frame (foliage, fog) is then not cut every few frames.
        float cut_jump = 0.0f;
        // LR195 (MVecEstCutGlobal=1, 0 = off): on a scene cut the frame gets
        // this frame's camera motion everywhere (when one was found) instead of
        // zero vectors. A fast turn that trips the cut test then interpolates
        // as a turn, not as a frozen picture (a pop).
        bool cut_global = false;
        // LR197 (MVecEstAnchor, percent, 0 = off): capped preference for this
        // frame's camera motion among look-alikes (needs MVecEstGlobal).
        int anchor_pct = 0;
        // LR191 (MVecEstReach / MVecEstScale / MVecEstGlobal).
        int reach_pct = 20;       // reach at least this share of the width per frame
        int force_scale = 0;      // 0 auto, else 2/4/8 (level 1 = 1/scale of the frame)
        bool global = true;       // camera-motion candidate + last frame's camera motion as a 2nd search centre
        // LR192 (MVecEstSmooth, percent): each candidate costs its SAD plus
        // smooth% of the window's detail per pixel of distance from the
        // predicted motion, so among near-equal matches (repeating patterns)
        // the one that agrees with its surroundings wins; and a block whose
        // best and second-best (2+ px apart) are within 5% of its detail is
        // ambiguous and loses confidence. 0 = off (LR191 behaviour).
        int smooth_pct = 2;
        // LR193 (MVecEstFill): a block the estimator is unsure of (confidence
        // under 0.25 - flat, or an ambiguous look-alike) takes the
        // confidence-weighted average of the confident blocks around it (5x5),
        // or this frame's camera motion when none is near. 0 = off.
        bool fill = true;
        // LR193 (MVecEstDepth): with the game's depth on the neural card, the
        // fill and the per-pixel upsample weigh blocks by how close their depth
        // is to the pixel's, so motion edges follow object outlines instead of
        // the 4x4 block grid. 0 = off (plain bilinear, as LR192).
        bool depth = true;
        // LR194 (MVecEstTemporal, percent, 0 = off): at the finest level each
        // candidate also pays a small capped penalty for distance from the
        // motion this block's content had last frame - so a look-alike cannot
        // jump to the next slat between frames. Last frame's motion is tried as
        // a candidate too.
        int temporal_pct = 0;
        // LR201 (MVecEstCheck): run the self-check (result::check). Changes no vector.
        bool check = false;
        // LR194 (MVecEstPyramid=1, 0 = off): the coarser levels are built with
        // a 4-tap binomial filter [1 3 3 1]/8 instead of a 2x2 average, so thin repeating
        // lines fade out instead of aliasing into false patterns.
        bool binomial = false;
    };

    // LR193: depth as "nearness" (larger = closer). Reversed-Z already is;
    // standard depth is turned round. Two depths are alike when they differ by
    // a small share of the larger one - for reversed-Z infinite that is the
    // same share of distance. Weight 1 when equal, 0.2 at 10% apart.
    inline float nearness(float z, bool inverted) { return inverted ? z : 1.0f - z; }
    inline float depth_alike(float a, float b)
    {
        const float rel = std::fabs(a - b) / std::max(std::max(a, b), 1e-6f);
        const float t = rel * 20.0f;
        return 1.0f / (1.0f + t * t);
    }
    // The depth image (any size) sampled at a full-resolution position.
    struct depth_in
    {
        const img *d = nullptr; bool inverted = true; int fw = 0, fh = 0;   // fw x fh: the frame's size
        bool ok() const { return d != nullptr && d->w > 0 && d->h > 0 && fw > 0 && fh > 0; }
        float at_full(float fx, float fy) const
        {
            const int x = std::clamp((int)(fx * (float)d->w / (float)fw), 0, d->w - 1);
            const int y = std::clamp((int)(fy * (float)d->h / (float)fh), 0, d->h - 1);
            return nearness(d->at(x, y), inverted);
        }
    };

    // Kernel 10 (LR193): per level-1 block, its depth (nearness at the centre)
    // and its purity - how alike the depths at its centre and four corners
    // are. A block on an object edge holds two depths and its vector belongs
    // to neither cleanly; purity keeps it from deciding an edge pixel.
    struct block_depth
    {
        int w = 0, h = 0;
        std::vector<float> z, pure;
        float zat(int x, int y) const { x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1); return z[(size_t)y * w + x]; }
        float pat(int x, int y) const { x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1); return pure[(size_t)y * w + x]; }
    };
    inline block_depth make_block_depth(const depth_in &dp, int bw, int bh, float scale)
    {
        block_depth b; b.w = bw; b.h = bh; b.z.resize((size_t)bw * bh); b.pure.resize((size_t)bw * bh);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
            {
                const float x0 = ((float)x * 4.0f + 0.5f) * scale, x1 = ((float)x * 4.0f + 3.5f) * scale;
                const float y0 = ((float)y * 4.0f + 0.5f) * scale, y1 = ((float)y * 4.0f + 3.5f) * scale;
                const float c = dp.at_full(((float)x * 4.0f + 2.0f) * scale, ((float)y * 4.0f + 2.0f) * scale);
                const float a = dp.at_full(x0, y0), bb = dp.at_full(x1, y0), cc = dp.at_full(x0, y1), d = dp.at_full(x1, y1);
                const float lo = std::min(std::min(std::min(a, bb), std::min(cc, d)), c);
                const float hi = std::max(std::max(std::max(a, bb), std::max(cc, d)), c);
                b.z[(size_t)y * bw + x] = c;
                b.pure[(size_t)y * bw + x] = depth_alike(lo, hi);
            }
        return b;
    }

    // LR191: carried from one frame to the next (the GPU keeps it in a 1x1 texture).
    struct state
    {
        bool gm_ok = false;       // the last frame produced a camera motion
        float gx = 0, gy = 0;     // in coarsest-level pixels (the plan does not change between frames)
        // LR194: last frame's final level-1 field (after smoothing and fill),
        // for MVecEstTemporal. prev_ok is false after a cut or a size change.
        bool prev_ok = false;
        field prev;
        // LR201 (MVecEstCutJump): the running level of the unexplained share.
        // The GPU keeps it in texel (1,0) of the cut texture.
        bool cut_ok = false;
        float cut_level = 0.0f;
    };

    // Confidence (LR188). Old: 1 - best / (detail + 0.32), which gave a flat
    // area full confidence (nothing to match, nothing left over). New:
    // detail x match. detail = the window's mean deviation against a floor
    // (kTexFloor per pixel); match = how much of that detail the best offset
    // explains.
    constexpr float kTexFloor = 0.01f;
    inline float confidence(float best, float energy, bool fixed)
    {
        if (!fixed) return std::clamp(1.0f - best / (energy + 0.32f), 0.0f, 1.0f);
        const float detail = std::clamp((energy / 64.0f) / kTexFloor, 0.0f, 1.0f);
        const float match = std::clamp(1.0f - best / (energy + 1e-4f), 0.0f, 1.0f);
        return detail * match;
    }

    constexpr int kMaxLevels = 8;

    // LR191: the plan - working scale, level count and coarsest search radius -
    // from the frame size, so the search reaches about reach_pct % of the width
    // per frame at every resolution. SHARED with flow_est.cpp (the shaders' host
    // code calls this same function), so the two cannot disagree.
    struct plan_t
    {
        int s = 2, L = 0, rc = 4, reach = 0;
        int lw[kMaxLevels + 1] = {}, lh[kMaxLevels + 1] = {};
    };
    inline long long plan_reach(int s, int L, int rc)
    {
        // full-resolution pixels per level-k pixel: s * 2^(k-1)
        auto f = [&](int k) { return (long long)s << (k - 1); };
        if (L <= 1) return (long long)rc * f(1);
        long long r = (long long)rc * f(L) + f(1);
        for (int k = 2; k < L; ++k) r += 2 * f(k);
        return r;
    }
    inline plan_t plan(int w, int h, int reach_pct = 20, int force_scale = 0)
    {
        plan_t p;
        const double px = (double)w * (double)h;
        p.s = (force_scale == 2 || force_scale == 4 || force_scale == 8) ? force_scale
            : (px > 20.0e6 ? 8 : (px > 5.5e6 ? 4 : 2));
        int maxL = 0;
        for (int k = 1; k <= kMaxLevels; ++k)
        {
            const long long d = (long long)p.s << (k - 1);
            const int a = (int)((w + d - 1) / d), b = (int)((h + d - 1) / d);
            if (a < 16 || b < 16) break;   // the coarsest level keeps a few rows of 4x4 blocks
            p.lw[k] = a; p.lh[k] = b; maxL = k;
        }
        if (maxL < 2) { p.L = 0; return p; }
        // The coarsest search alone covers the target (the finer levels only
        // refine): the fewest levels where +-4 does, else all of them and a
        // wider coarsest window (up to +-16).
        const long long target = (long long)w * std::clamp(reach_pct, 5, 50) / 100;
        auto fL = [&](int L) { return (long long)p.s << (L - 1); };
        p.L = 2;
        while (p.L < maxL && 4 * fL(p.L) < target) ++p.L;
        p.rc = (int)std::clamp<long long>((target + fL(p.L) - 1) / fL(p.L), 4, 16);
        p.reach = (int)plan_reach(p.s, p.L, p.rc);
        return p;
    }

    // Level sizes for the default plan (kept for older callers).
    inline int levels(int w, int h, int lw[kMaxLevels + 1], int lh[kMaxLevels + 1])
    {
        const plan_t p = plan(w, h);
        for (int k = 1; k <= p.L; ++k) { lw[k] = p.lw[k]; lh[k] = p.lh[k]; }
        return p.L;
    }

    // Kernel 1 at 1/f: the average of an f x f patch (edges clamped like the shader).
    inline img down(const img &s, int dw, int dh, int f)
    {
        img d(dw, dh);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x)
            {
                float v = 0;
                for (int j = 0; j < f; ++j)
                    for (int i = 0; i < f; ++i) v += s.at(std::min(f * x + i, s.w - 1), std::min(f * y + j, s.h - 1));
                d.px(x, y) = v / (float)(f * f);
            }
        return d;
    }

    // Kernel 1 (from luma rather than colour: the colour -> luma step is the
    // shader's dot product and compression, not part of what is tested).
    inline img half(const img &s, int dw, int dh)
    {
        img d(dw, dh);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x)
                d.px(x, y) = 0.25f * (s.at(std::min(2 * x, s.w - 1), std::min(2 * y, s.h - 1)) +
                                      s.at(std::min(2 * x + 1, s.w - 1), std::min(2 * y, s.h - 1)) +
                                      s.at(std::min(2 * x, s.w - 1), std::min(2 * y + 1, s.h - 1)) +
                                      s.at(std::min(2 * x + 1, s.w - 1), std::min(2 * y + 1, s.h - 1)));
        return d;
    }

    // Kernel 8 (LR188): the average over the same 8x8 window the match uses
    // (offsets -4..+3), per pixel. Zero-mean matching subtracts it from the
    // previous frame's window at each candidate, and the current window's own
    // average from the current window, so a brightness change across the
    // picture (a fade, exposure, flicker) no longer looks like motion, while
    // every detail inside the window still counts.
    inline img mean8(const img &s)
    {
        img d(s.w, s.h);
        for (int y = 0; y < s.h; ++y)
            for (int x = 0; x < s.w; ++x)
            {
                float m = 0;
                for (int j = -4; j < 4; ++j) for (int i = -4; i < 4; ++i) m += s.at(x + i, y + j);
                d.px(x, y) = m * (1.0f / 64.0f);
            }
        return d;
    }

    struct pyramid { int L = 0; img lv[kMaxLevels + 1]; img mn[kMaxLevels + 1]; };

    // LR194 kernel 2 (MVecEstPyramid=1): separable binomial [1 3 3 1] / 8,
    // centred on the same point as the 2x2 average (2x + 0.5). Lines near the
    // finer level's limit are damped (a 4-px period keeps 35% instead of 71%)
    // instead of turning into a false coarser pattern.
    inline img half_binomial(const img &s, int dw, int dh)
    {
        const float k[4] = { 0.125f, 0.375f, 0.375f, 0.125f };
        img d(dw, dh);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x)
            {
                float v = 0;
                for (int j = 0; j < 4; ++j)
                {
                    const int yy = std::clamp(2 * y - 1 + j, 0, s.h - 1);
                    float r = 0;
                    for (int i = 0; i < 4; ++i) r += k[i] * s.at(std::clamp(2 * x - 1 + i, 0, s.w - 1), yy);
                    v += k[j] * r;
                }
                d.px(x, y) = v;
            }
        return d;
    }

    inline pyramid build(const img &full, bool with_mean, const plan_t &pl, bool binomial = false)
    {
        pyramid p;
        p.L = pl.L;
        if (p.L < 1) return p;
        p.lv[1] = down(full, pl.lw[1], pl.lh[1], pl.s);
        for (int k = 2; k <= p.L; ++k)
            p.lv[k] = binomial ? half_binomial(p.lv[k - 1], pl.lw[k], pl.lh[k]) : half(p.lv[k - 1], pl.lw[k], pl.lh[k]);
        for (int k = 1; k <= p.L; ++k) p.mn[k] = with_mean ? mean8(p.lv[k]) : img(p.lv[k].w, p.lv[k].h);
        return p;
    }

    // Kernel 3.
    // prv_mean: the previous level's mean8 image (all zero = plain SAD).
    // LR191: gcand (finer levels) - the camera motion in this level's pixels,
    // tried as one more predictor; c2 (coarsest level) - last frame's camera
    // motion, a second search centre with the same radius.
    inline field match(const img &cur, const img &prv, const img &prv_mean, bool zero_mean,
                       const field *coarse, int radius, bool finest, bool new_conf,
                       const float *gcand = nullptr, const float *c2 = nullptr, float smooth = 0.0f,
                       const field *tprev = nullptr, float temporal = 0.0f, float anchor = 0.0f,
                       float a_tol = 0.0f)
    {
        const int bw = (cur.w + 3) / 4, bh = (cur.h + 3) / 4;
        field out(bw, bh);
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx)
            {
                const int cx = bx * 4 + 2, cy = by * 4 + 2;
                float cw[64]; float mean = 0;
                for (int j = 0; j < 8; ++j)
                    for (int i = 0; i < 8; ++i) { const float v = cur.at(cx + i - 4, cy + j - 4); cw[j * 8 + i] = v; mean += v; }
                mean *= 1.0f / 64.0f;
                float energy = 0;
                for (int k = 0; k < 64; ++k) energy += std::fabs(cw[k] - mean);
                const float mc = zero_mean ? mean : 0.0f;
                auto sad = [&](int dx, int dy)
                {
                    const float mp = prv_mean.at(cx + dx, cy + dy);
                    float s = 0;
                    for (int j = 0; j < 8; ++j)
                        for (int i = 0; i < 8; ++i) s += std::fabs((cw[j * 8 + i] - mc) - (prv.at(cx + i - 4 + dx, cy + j - 4 + dy) - mp));
                    return s;
                };
                // LR192: selection by cost = SAD + lam * |d - pred|_1. pred = the
                // coarser level's vector here (finer levels) or last frame's
                // camera motion (coarsest, when known); no prediction, no penalty.
                const float lam = smooth * energy;
                // The prediction keeps its sub-pixel part (coarse levels refine to
                // sub-pixel when smoothing is on), so a coarse 0.6 px becomes a
                // 1.2 px prediction and not a 2 px one halfway between two aliases.
                bool has_pred = false; float pxv = 0, pyv = 0;
                if (coarse != nullptr)
                {
                    // the per-component median of the block's coarse vector and its
                    // 4 neighbours: one wrong coarse block cannot lock itself in.
                    float xs[5], ys[5];
                    const int o5[5][2] = { { 0, 0 }, { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                    for (int q = 0; q < 5; ++q)
                    {
                        const vec4 &c = coarse->at(bx / 2 + o5[q][0], by / 2 + o5[q][1]);
                        xs[q] = c.x; ys[q] = c.y;
                    }
                    std::sort(xs, xs + 5); std::sort(ys, ys + 5);
                    pxv = xs[2] * 2.0f; pyv = ys[2] * 2.0f; has_pred = true;
                }
                else if (c2 != nullptr) { pxv = c2[0]; pyv = c2[1]; has_pred = true; }
                // LR194 (MVecEstTemporal): at the finest level, where this
                // block's content moved last frame - last frame's field read
                // where the content was then (one lookup step).
                const bool has_t = finest && tprev != nullptr && temporal > 0.0f && tprev->w == bw && tprev->h == bh;
                float ptx = 0, pty = 0;
                if (has_t)
                {
                    const vec4 &v0 = tprev->at(bx, by);
                    const vec4 &v1 = tprev->at(bx + (int)std::nearbyint(v0.x * 0.25f), by + (int)std::nearbyint(v0.y * 0.25f));
                    ptx = v1.x; pty = v1.y;
                }
                const float lam_t = temporal * energy;
                // LR197 (MVecEstAnchor): this frame's camera motion as a second
                // capped preference, on every level that has it (gcand). Static
                // scenery in a turn moves with the camera, so among look-alike
                // posts the one that moves with the camera wins - and unlike
                // last frame's motion it does not lag when the turn speeds up.
                // Dead zone a_tol: it picks between look-alikes far apart and
                // never nudges a vector within the camera motion's own error.
                const bool has_a = gcand != nullptr && anchor > 0.0f;
                const float lam_a = anchor * energy;
                auto cost_of = [&](int dx, int dy, float sv)
                {
                    // capped at 4 px: the penalty only breaks near-ties, it never
                    // overrules a clearly better match far from the prediction.
                    float c = has_pred ? sv + lam * std::min(std::fabs((float)dx - pxv) + std::fabs((float)dy - pyv), 4.0f) : sv;
                    if (has_t) c += lam_t * std::min(std::fabs((float)dx - ptx) + std::fabs((float)dy - pty), 4.0f);
                    if (has_a) c += lam_a * std::clamp(std::fabs((float)dx - gcand[0]) + std::fabs((float)dy - gcand[1]) - a_tol, 0.0f, 4.0f);
                    return c;
                };
                int bxv = 0, byv = 0;
                float bs = sad(0, 0);
                const float s0 = bs;
                float bc = cost_of(0, 0, bs);
                float c2nd = 3.0e38f;   // best cost 2+ px (Chebyshev) from the current best
                auto consider = [&](int dx, int dy)
                {
                    const float sv = sad(dx, dy), cv = cost_of(dx, dy, sv);
                    const bool far_ = std::max(std::abs(dx - bxv), std::abs(dy - byv)) >= 2;
                    if (cv < bc)
                    {
                        if (far_) c2nd = bc;
                        bc = cv; bs = sv; bxv = dx; byv = dy;
                    }
                    else if (far_ && cv < c2nd) c2nd = cv;
                };
                if (coarse != nullptr)
                {
                    const int cbx = bx / 2, cby = by / 2;
                    const int o[5][2] = { { 0, 0 }, { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                    for (auto &e : o)
                    {
                        const vec4 &c = coarse->at(cbx + e[0], cby + e[1]);
                        consider((int)std::nearbyint(c.x * 2.0f), (int)std::nearbyint(c.y * 2.0f));
                    }
                    if (gcand != nullptr) consider((int)std::nearbyint(gcand[0]), (int)std::nearbyint(gcand[1]));
                    if (has_t) consider((int)std::nearbyint(ptx), (int)std::nearbyint(pty));   // LR194
                }
                const int ctx = bxv, cty = byv;
                for (int dy = -radius; dy <= radius; ++dy)
                    for (int dx = -radius; dx <= radius; ++dx)
                    {
                        if (dx == 0 && dy == 0) continue;
                        consider(ctx + dx, cty + dy);
                    }
                if (c2 != nullptr)
                {
                    const int ux = (int)std::nearbyint(c2[0]), uy = (int)std::nearbyint(c2[1]);
                    if (ux != 0 || uy != 0)
                        for (int dy = -radius; dy <= radius; ++dy)
                            for (int dx = -radius; dx <= radius; ++dx) consider(ux + dx, uy + dy);
                }
                float vx = (float)bxv, vy = (float)byv;
                auto subpix = [&]()
                {
                    const float sxm = sad(bxv - 1, byv), sxp = sad(bxv + 1, byv);
                    const float sym = sad(bxv, byv - 1), syp = sad(bxv, byv + 1);
                    const float ax = sxm - 2.0f * bs + sxp, ay = sym - 2.0f * bs + syp;
                    if (ax > 1e-5f) vx += std::clamp(0.5f * (sxm - sxp) / ax, -0.5f, 0.5f);
                    if (ay > 1e-5f) vy += std::clamp(0.5f * (sym - syp) / ay, -0.5f, 0.5f);
                };
                if (!finest && smooth > 0.0f) subpix();   // LR192: sub-pixel coarse vectors feed the prediction
                if (finest)
                {
                    // LR192: "prefer no motion" compares costs (equal to SADs with smoothing off).
                    const float c0 = cost_of(0, 0, s0);
                    if (c0 <= bc * 1.03f + 0.02f) { vx = 0; vy = 0; bs = s0; bc = c0; }
                    else subpix();
                }
                float conf = confidence(bs, energy, new_conf);
                // LR192: ambiguous - another offset 2+ px away scores within 5% of the detail.
                if (smooth > 0.0f && c2nd < 1.0e38f)
                {
                    const float amb = (c2nd - bc) / (energy + 1e-4f);
                    if (amb < 0.05f) conf *= std::max(amb, 0.0f) / 0.05f;
                }
                // w = the share of the window's detail the best match leaves
                // unexplained (the scene-cut signal); 4 = no detail to judge.
                const bool detail = energy / 64.0f >= kTexFloor * 0.25f;
                out.px(bx, by) = vec4{ vx, vy, conf, detail ? std::min(bs / energy, 3.0f) : 4.0f };
            }
        return out;
    }

    // Kernel 7 (LR188): scene cut, from the FINEST field (after every level
    // had its chance to explain the motion). Over the blocks with detail
    // (w < 4 means detail was there; see match), the average share of detail
    // the best match leaves unexplained, each block capped at 2 so a few
    // wild blocks cannot decide it. A cut needs a quarter of the blocks to
    // have detail - a mostly flat picture is never called a cut.
    struct cut_info { float mean_resid = 0, mean_conf = 0; bool cut = false; bool held = false; };
    inline cut_info cut_check(const field &f, const params &pr)
    {
        cut_info c;
        double r = 0, k = 0; size_t n = 0;
        for (const vec4 &e : f.v)
        {
            k += e.z;
            if (e.w >= 4.0f) continue;   // no detail
            r += std::min(e.w, 2.0f); ++n;
        }
        c.mean_conf = (float)(k / (double)std::max<size_t>(1, f.v.size()));
        c.mean_resid = n ? (float)(r / (double)n) : 0.0f;
        // LR214: with MVecEstFix, MVecEstFixCut can raise the whole-frame cut
        // threshold (never lower it).
        const float thr = (pr.fix && pr.fix_cut > pr.cut_ratio) ? pr.fix_cut : pr.cut_ratio;
        c.cut = pr.cut_ratio > 0.0f && n * 4 >= f.v.size() && c.mean_resid > thr;
        return c;
    }

    // LR201 kernel 7, second half (MVecEstCutJump): a cut that is not a jump
    // above the recent level is held back; the level then follows the
    // unexplained share by 1/4 per frame (always, cut or not).
    inline void cut_hold(cut_info &c, const params &pr, state *st)
    {
        if (st == nullptr) return;
        const float lvl = st->cut_ok ? st->cut_level : c.mean_resid;
        if (c.cut && pr.cut_jump > 0.0f && c.mean_resid - lvl <= pr.cut_jump) { c.cut = false; c.held = true; }
        st->cut_level = st->cut_ok ? lvl + 0.25f * (c.mean_resid - lvl) : c.mean_resid;
        st->cut_ok = true;
    }

    // LR201 kernels 11/12 (MVecEstCheck): the self-check. For each level-1
    // block, how much of its detail the FINAL vector (after smoothing, fill,
    // temporal and anchor - what is sent on) leaves unexplained, with the
    // previous frame sampled bilinearly at the sub-pixel vector. x = that
    // share (4 = no detail to judge), y = the matcher's own share for the
    // best offset (match().w), so x - y is what the later steps added.
    struct check_info { float mean_err = 0, bad_frac = 0, mean_match = 0; int n = 0; };
    inline float bilin(const img &m, float x, float y)
    {
        const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
        const float tx = x - (float)x0, ty = y - (float)y0;
        const float a = m.at(x0, y0), b = m.at(x0 + 1, y0), c = m.at(x0, y0 + 1), d = m.at(x0 + 1, y0 + 1);
        return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
    }
    // LR211 kernel 13: one block's self-check error for one vector (see self_check)
    inline float block_err(const img &cur, const img &prv, int bx, int by, float vx, float vy, bool zero_mean)
    {
        const int cx = bx * 4 + 2, cy = by * 4 + 2;
        float cw[64], pw[64], mc = 0, mp = 0;
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i)
            {
                const float a = cur.at(cx + i - 4, cy + j - 4);
                const float b = bilin(prv, (float)(cx + i - 4) + vx, (float)(cy + j - 4) + vy);
                cw[j * 8 + i] = a; pw[j * 8 + i] = b; mc += a; mp += b;
            }
        mc *= 1.0f / 64.0f; mp *= 1.0f / 64.0f;
        float energy = 0, s = 0;
        for (int k = 0; k < 64; ++k)
        {
            energy += std::fabs(cw[k] - mc);
            s += zero_mean ? std::fabs((cw[k] - mc) - (pw[k] - mp)) : std::fabs(cw[k] - pw[k]);
        }
        return (energy / 64.0f >= 0.0025f) ? std::min(s / energy, 3.0f) : 4.0f;
    }
    inline float med8(float x[8])
    {
        std::sort(x, x + 8);
        return x[3];   // lower median, as the shader
    }
    // LR211 kernel 13 (MVecEstFix): per-area repair of the final field.
    inline field repair(const img &cur, const img &prv, const field &fin, const field &raw, bool zero_mean,
                        bool gok, float gx, float gy)
    {
        field out = fin;
        for (int by = 0; by < fin.h; ++by)
            for (int bx = 0; bx < fin.w; ++bx)
            {
                const vec4 &v = fin.at(bx, by);
                // a window that leaves the frame (here or where its vector points) samples
                // clamped edge pixels: its error says nothing, so it is left alone
                const float x0 = (float)(bx * 4 - 2), y0 = (float)(by * 4 - 2), x1 = x0 + 8.0f, y1 = y0 + 8.0f;
                const float lw = (float)(cur.w - 1), lh = (float)(cur.h - 1);
                if (x0 < 0 || y0 < 0 || x1 > lw || y1 > lh || x0 + v.x < 0 || y0 + v.y < 0 || x1 + v.x > lw || y1 + v.y > lh)
                    continue;
                const float e0 = block_err(cur, prv, bx, by, v.x, v.y, zero_mean);
                if (!(e0 > 0.5f && e0 < 3.5f)) continue;
                float nx[8], ny[8]; int q = 0;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                        if (i != 0 || j != 0) { nx[q] = fin.at(bx + i, by + j).x; ny[q] = fin.at(bx + i, by + j).y; ++q; }
                const float mx = med8(nx), my = med8(ny);
                const vec4 &rv = raw.at(bx, by);
                float be = 1e30f, bvx = v.x, bvy = v.y;
                auto test = [&](float x, float y) { const float e = block_err(cur, prv, bx, by, x, y, zero_mean); if (e < be) { be = e; bvx = x; bvy = y; } };
                if (gok) test(gx, gy);
                test(mx, my);
                test(rv.x, rv.y);
                vec4 &o = out.px(bx, by);
                if (be < e0 * 0.8f) { o.x = bvx; o.y = bvy; }
                if (std::min(be, e0) >= 1.0f && gok) { o.x = gx; o.y = gy; }
            }
        return out;
    }
    inline field self_check(const img &cur, const img &prv, const field &fin, const field &matched, bool zero_mean,
                            check_info *ci = nullptr)
    {
        field out(fin.w, fin.h);
        double se = 0, sm = 0; size_t n = 0, bad = 0;
        for (int by = 0; by < fin.h; ++by)
            for (int bx = 0; bx < fin.w; ++bx)
            {
                const vec4 &v = fin.at(bx, by);
                const int cx = bx * 4 + 2, cy = by * 4 + 2;
                float cw[64], pw[64], mc = 0, mp = 0;
                for (int j = 0; j < 8; ++j)
                    for (int i = 0; i < 8; ++i)
                    {
                        const float a = cur.at(cx + i - 4, cy + j - 4);
                        const float b = bilin(prv, (float)(cx + i - 4) + v.x, (float)(cy + j - 4) + v.y);
                        cw[j * 8 + i] = a; pw[j * 8 + i] = b; mc += a; mp += b;
                    }
                mc *= 1.0f / 64.0f; mp *= 1.0f / 64.0f;
                float energy = 0, s = 0;
                for (int k = 0; k < 64; ++k)
                {
                    energy += std::fabs(cw[k] - mc);
                    s += zero_mean ? std::fabs((cw[k] - mc) - (pw[k] - mp)) : std::fabs(cw[k] - pw[k]);
                }
                const float e = (energy / 64.0f >= 0.0025f) ? std::min(s / energy, 3.0f) : 4.0f;
                const float mw = matched.at(bx, by).w;
                out.px(bx, by) = vec4{ e, mw, 0.0f, 0.0f };
                if (e < 4.0f)
                {
                    se += std::min(e, 2.0f); ++n;
                    if (e > 0.5f) ++bad;
                    sm += (mw < 4.0f) ? std::min(mw, 2.0f) : std::min(e, 2.0f);
                }
            }
        if (ci != nullptr)
        {
            ci->n = (int)n;
            ci->mean_err = n ? (float)(se / (double)n) : 0.0f;
            ci->mean_match = n ? (float)(sm / (double)n) : 0.0f;
            ci->bad_frac = n ? (float)((double)bad / (double)n) : 0.0f;
        }
        return out;
    }

    // Kernel 4.
    inline field smooth(const field &in, bool fill = false, const block_depth *bd = nullptr,
                        bool gm_ok = false, float gmx = 0.0f, float gmy = 0.0f)
    {
        const bool dok = bd != nullptr;
        field out(in.w, in.h);
        for (int y = 0; y < in.h; ++y)
            for (int x = 0; x < in.w; ++x)
            {
                vec4 n[9];
                for (int k = 0; k < 9; ++k) n[k] = in.at(x + k % 3 - 1, y + k / 3 - 1);
                float bc = 1e30f; float bx = n[4].x, byv = n[4].y;
                for (int a = 0; a < 9; ++a)
                {
                    float c = 0;
                    for (int b = 0; b < 9; ++b) c += (n[b].z + 0.05f) * (std::fabs(n[a].x - n[b].x) + std::fabs(n[a].y - n[b].y));
                    if (c < bc) { bc = c; bx = n[a].x; byv = n[a].y; }
                }
                // LR193 kernel 4 fill: an unsure block takes its confident
                // neighbours' motion (5x5, weighted by confidence and depth
                // likeness), else the camera motion; its confidence is kept.
                if (fill && n[4].z < 0.25f)
                {
                    const float zc = dok ? bd->zat(x, y) : 0.0f;
                    float sw = 0, sx = 0, sy = 0;
                    for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i)
                        {
                            const int ux = x + i, uy = y + j;
                            if (ux < 0 || uy < 0 || ux >= in.w || uy >= in.h) continue;
                            const vec4 &e = in.at(ux, uy);
                            if (e.z < 0.25f) continue;
                            const float wv = e.z * (dok ? depth_alike(zc, bd->zat(ux, uy)) * bd->pat(ux, uy) : 1.0f);
                            sw += wv; sx += wv * e.x; sy += wv * e.y;
                        }
                    if (sw > 0.05f) { bx = sx / sw; byv = sy / sw; }
                    else if (gm_ok) { bx = gmx; byv = gmy; }
                }
                out.px(x, y) = vec4{ bx, byv, n[4].z, n[4].w };
            }
        return out;
    }

    // Kernel 9 (LR191): camera motion = the lower median, per component, of
    // the coarsest field's confident blocks (conf >= 0.25; the first 1024
    // blocks at most). Valid with 4 or more.
    struct gmotion { float x = 0, y = 0; int n = 0; bool ok = false; };
    inline gmotion global_motion(const field &f)
    {
        std::vector<float> xs, ys;
        const size_t total = std::min<size_t>(f.v.size(), 1024);
        for (size_t i = 0; i < total; ++i)
            if (f.v[i].z >= 0.25f) { xs.push_back(f.v[i].x); ys.push_back(f.v[i].y); }
        gmotion g; g.n = (int)xs.size();
        if (g.n == 0) return g;
        const size_t m = (xs.size() - 1) / 2;
        std::nth_element(xs.begin(), xs.begin() + m, xs.end());
        std::nth_element(ys.begin(), ys.begin() + m, ys.end());
        g.x = xs[m]; g.y = ys[m]; g.ok = g.n >= 4;
        return g;
    }

    struct result
    {
        int w = 0, h = 0, L = 0;
        std::vector<float> mx, my;   // full-resolution vectors (DLSS convention: previous - current)
        field fin;                   // the smoothed finest field
        cut_info cut;
        check_info check;            // LR201 (MVecEstCheck), when params::check
        plan_t pl;
        gmotion gm;                  // this frame's camera motion (coarsest-level pixels)
    };

    // The whole estimator: previous frame, current frame (full-resolution luma).
    inline result estimate(const img &prev, const img &cur, const params &pr = params{}, state *st = nullptr,
                           const img *depth = nullptr, bool depth_inverted = true)
    {
        result r; r.w = cur.w; r.h = cur.h;
        r.pl = plan(cur.w, cur.h, pr.reach_pct, pr.force_scale);
        const pyramid pc = build(cur, pr.zero_mean, r.pl, pr.binomial), pp = build(prev, pr.zero_mean, r.pl, pr.binomial);
        r.L = pc.L;
        r.mx.assign((size_t)cur.w * cur.h, 0.0f); r.my.assign((size_t)cur.w * cur.h, 0.0f);
        if (pc.L < 2) return r;
        field f[kMaxLevels + 2];
        for (int k = pc.L; k >= 1; --k)
        {
            const bool coarse = (k < pc.L), finest = (k == 1);
            const int radius = coarse ? (finest ? 1 : 2) : r.pl.rc;
            float gc[2] = { 0, 0 }, c2[2] = { 0, 0 };
            const bool use_g = pr.global && coarse && r.gm.ok;
            const bool use_a = use_g && pr.anchor_pct > 0;
            // the camera motion comes from the coarsest level, so it is only
            // good to about half a coarsest pixel: a dead zone a bit wider.
            const float a_tol = 0.75f * (float)(1 << (pc.L - k)) + 1.0f;
            const bool use_c2 = pr.global && !coarse && st != nullptr && st->gm_ok;
            if (use_g) { const float m = (float)(1 << (pc.L - k)); gc[0] = r.gm.x * m; gc[1] = r.gm.y * m; }
            if (use_c2) { c2[0] = st->gx; c2[1] = st->gy; }
            f[k] = match(pc.lv[k], pp.lv[k], pp.mn[k], pr.zero_mean, coarse ? &f[k + 1] : nullptr, radius, finest,
                         pr.new_conf, use_g ? gc : nullptr, use_c2 ? c2 : nullptr, (float)pr.smooth_pct / 100.0f,
                         (st != nullptr && st->prev_ok) ? &st->prev : nullptr, (float)pr.temporal_pct / 100.0f,
                         use_a ? (float)pr.anchor_pct / 100.0f : 0.0f, a_tol);
            if (k == pc.L && pr.global) r.gm = global_motion(f[k]);
        }
        if (st != nullptr) { st->gm_ok = r.gm.ok; st->gx = r.gm.x; st->gy = r.gm.y; }
        r.cut = cut_check(f[1], pr);
        cut_hold(r.cut, pr, st);   // LR201 (MVecEstCutJump)
        depth_in dp; dp.d = depth; dp.inverted = depth_inverted; dp.fw = cur.w; dp.fh = cur.h;
        const bool dok = pr.depth && dp.ok();
        const float scale = (float)cur.w / (float)pc.lv[1].w;
        const float gmul = (float)(1 << (pc.L - 1));   // coarsest-level px -> level-1 px
        block_depth bd;
        if (dok) bd = make_block_depth(dp, f[1].w, f[1].h, scale);
        r.fin = smooth(f[1], pr.fill, dok ? &bd : nullptr, pr.global && r.gm.ok, r.gm.x * gmul, r.gm.y * gmul);
        if (pr.fix)   // LR211 (MVecEstFix)
            r.fin = repair(pc.lv[1], pp.lv[1], r.fin, f[1], pr.zero_mean, pr.global && r.gm.ok, r.gm.x * gmul, r.gm.y * gmul);
        if (st != nullptr) { st->prev_ok = !r.cut.cut; if (!r.cut.cut) st->prev = r.fin; }   // LR194
        if ((pr.check || pr.fix) && !r.cut.cut) (void)self_check(pc.lv[1], pp.lv[1], r.fin, f[1], pr.zero_mean, &r.check);   // LR201
        if (r.cut.cut)   // LR214: a whole-frame cut applies with MVecEstFix too (at fix_cut)
        {
            // kernel 5: zero vectors on a cut, or (LR195) the camera motion
            if (pr.cut_global && r.gm.ok)
            {
                const float m = gmul * scale;
                std::fill(r.mx.begin(), r.mx.end(), r.gm.x * m);
                std::fill(r.my.begin(), r.my.end(), r.gm.y * m);
            }
            return r;
        }
        for (int y = 0; y < cur.h; ++y)
            for (int x = 0; x < cur.w; ++x)
            {
                const float gx = ((x + 0.5f) / scale) / 4.0f - 0.5f, gy = ((y + 0.5f) / scale) / 4.0f - 0.5f;
                const int g0x = (int)std::floor(gx), g0y = (int)std::floor(gy);
                const float tx = gx - g0x, ty = gy - g0y;
                const vec4 &a = r.fin.at(g0x, g0y), &b = r.fin.at(g0x + 1, g0y);
                const vec4 &c = r.fin.at(g0x, g0y + 1), &d = r.fin.at(g0x + 1, g0y + 1);
                float vx = (a.x + (b.x - a.x) * tx) + ((c.x + (d.x - c.x) * tx) - (a.x + (b.x - a.x) * tx)) * ty;
                float vy = (a.y + (b.y - a.y) * tx) + ((c.y + (d.y - c.y) * tx) - (a.y + (b.y - a.y) * tx)) * ty;
                if (dok)
                {
                    // LR193 kernel 5: bilinear weights times depth likeness to
                    // this pixel times the block's purity; plain bilinear when
                    // no block qualifies.
                    const float zp = dp.at_full((float)x + 0.5f, (float)y + 0.5f);
                    const float wa = (1 - tx) * (1 - ty) * depth_alike(zp, bd.zat(g0x, g0y)) * bd.pat(g0x, g0y);
                    const float wb = tx * (1 - ty) * depth_alike(zp, bd.zat(g0x + 1, g0y)) * bd.pat(g0x + 1, g0y);
                    const float wc = (1 - tx) * ty * depth_alike(zp, bd.zat(g0x, g0y + 1)) * bd.pat(g0x, g0y + 1);
                    const float wd = tx * ty * depth_alike(zp, bd.zat(g0x + 1, g0y + 1)) * bd.pat(g0x + 1, g0y + 1);
                    const float ws = wa + wb + wc + wd;
                    if (ws > 1e-4f)
                    {
                        vx = (wa * a.x + wb * b.x + wc * c.x + wd * d.x) / ws;
                        vy = (wa * a.y + wb * b.y + wc * c.y + wd * d.y) / ws;
                    }
                }
                r.mx[(size_t)y * cur.w + x] = vx * scale;
                r.my[(size_t)y * cur.w + x] = vy * scale;
            }
        return r;
    }
}
