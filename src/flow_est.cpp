// OF1 (LR187; LR188 refinements): MVec=estimated. See flow_est.hpp.
// CPU twin: src/flow_ref.hpp (tests/flow_ref_test.cpp runs it on synthetic
// frames). KEEP THE TWO IN STEP - a change here goes there too.
//
// THE ALGORITHM, PER FRAME (all on the neural card, in its frame list):
//   1 LUMA    the frame NR evaluates -> luma at half resolution (level 1).
//             Linear float input is compressed (y/(1+y), then sqrt) so HDR
//             highlights do not dominate the match.
//   2 DOWN    levels 2..L by 2x2 averaging (L up to 8).
//   2b MEAN   (LR188) per level, the average over each 8x8 matching window,
//             so matching can compare detail, not brightness (MVecEstZeroMean).
//   3 MATCH   coarsest level first. Each 4x4 block is matched with an 8x8
//             window (the block plus a 2-pixel border) by sum of absolute
//             differences against the PREVIOUS frame's pyramid. The coarsest
//             level searches +-4 pixels around zero; every finer level takes
//             the coarser field (x2) at its own block and its four neighbours
//             as predictors, keeps the best, and searches +-2 (+-1 at the
//             finest) around it. At the finest level: a "prefer no motion"
//             snap (zero motion wins when it is within 3% of the best - keeps
//             static HUD, flat walls and sky still) and a parabolic sub-pixel
//             refinement in x and y. Confidence (LR188, MVecEstConf=1) =
//             detail x match: a flat window has nothing to match and gets low
//             confidence however small its difference is.
//             LR191: the plan (flow_ref.hpp plan(), shared with the tests)
//             picks the working scale (level 1 at 1/2, or 1/4 above 5.5 MP,
//             1/8 above 20 MP), the level count and the coarsest radius
//             (+-4..+-16) so the coarsest search alone covers MVecEstReach
//             (default 20) % of the width per frame: +-634 px at 2560x1440,
//             +-1012 at 3840x2160. The setup line prints it.
//             LR192 (MVecEstSmooth, default 2): candidates are ranked by
//             SAD + a small penalty for distance from the expected motion
//             (the median of the coarse predictors, or last frame's camera
//             motion at the coarsest level), capped at 4 px so it only breaks
//             near-ties - repeating patterns pick the look-alike that agrees
//             with its surroundings. Coarse levels then refine to sub-pixel so
//             the expectation is not rounded halfway between two look-alikes.
//             A block whose best and second-best (2+ px apart) are within 5%
//             of its detail is ambiguous and loses confidence.
//   3c BDEP   (LR193, MVecEstDepth=1, with the game's depth on the neural
//             card) per level-1 block: the depth at its centre and its purity
//             (how alike its centre and corners are - an edge block is impure).
//   4 SMOOTH  LR193 (MVecEstFill=1): a block with confidence under 0.25 takes
//             the confidence-weighted motion of the confident blocks in its
//             5x5 neighbourhood (weighted by depth likeness x purity when depth
//             is there), else this frame's camera motion.
//   5 OUT     LR193: with depth, each pixel weighs its 4 blocks by bilinear
//             weight x depth likeness to the pixel x purity, so motion edges
//             follow object outlines, not the block grid.
//   3a GM     (LR191, MVecEstGlobal=1) camera motion: the median of the
//             coarsest level's confident vectors. Finer levels try it as one
//             more predictor; next frame's coarsest level searches around it
//             as a second centre, so a pan that keeps speeding up is followed
//             past the single-frame reach.
//   3b CUT    (LR188) one 64-thread group reads the finest field: when most of
//             the picture's detail cannot be explained by any motion in reach
//             (MVecEstCut), it is a scene cut and OUT writes zero vectors.
//             LR201 (MVecEstCutJump): only when that is also a jump above the
//             running level kept in texel (1,0) - near-limit scenes stay uncut.
//   4 SMOOTH  a confidence-weighted 3x3 vector median over the finest field,
//             which removes isolated wrong blocks without blurring edges.
//   4b ERR/ESUM (LR201, MVecEstCheck) the self-check: how much of each
//             block's detail the final vector leaves unexplained, summed for the
//             log and painted by MVecEstView=2. Reads only.
//   5 OUT     one vector per full-resolution pixel (bilinear between block
//             centres, x2 to full-resolution pixels) into the stream's MVec
//             texture.
// The current frame's pyramid is kept for the next frame (two pyramids, by
// parity), so the previous frame is never read from the ring - the copy
// queue may already be writing the next frame into it. The caller records
// this only on frames DLSS-NR evaluates (LR188), so "previous" is always the
// previous frame NR saw - never a dropped or reused one.
//
// START-UP (LR188): the shaders and pipelines are built on a background
// thread (prepare(), or the first record()); record() returns 0 until they
// are ready and the caller leaves MVec unbound meanwhile. LR187 built them on
// the first frame, which stalled the game for about a second.
//
// CONVENTION: DLSS's. A vector is where the pixel WAS in the previous frame,
// minus where it is now, in pixels. MVecScaleX/Y still apply at the bind
// sites (default 1.0); MVecScaleX=-1 flips the sign if a test says so.
//
// All internal textures live in UNORDERED_ACCESS and are read as typed UAV
// loads (R32_FLOAT, always supported; R32G32B32A32_FLOAT, which needs
// TypedUAVLoadAdditionalFormats - checked). Every descriptor except the debug
// view's target is written once, when the estimator is built, so no frame
// rewrites a descriptor an earlier, still-running frame reads.

#include "flow_est.hpp"
#include "flow_ref.hpp"   // LR191: plan() - the level/scale/radius plan, shared with the CPU twin
#include "shader_cache.hpp"   // SHC (LR220)
#include "d3dc.hpp"
#include "diag.hpp"

#include <windows.h>
#include <d3d12.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cmath>

namespace mgpu::flowest
{
namespace
{
    // ---- the shaders, one source, a kernel per KERNEL value ----
    const char kHLSL[] =
        "cbuffer C : register(b0) { uint4 p0; uint4 p1; float4 f0; };\n"
        // LR193 (MVecEstDepth): t1 = the game's depth on the neural card (any
        // size), p1.z bit 4 = reversed-Z, p1.w = its size (w << 16 | h), f0.yz =
        // depth size / frame size. Mirrors flow_ref.hpp nearness/depth_alike/depth_in.
        "#if KERNEL == 4 || KERNEL == 5 || KERNEL == 10\n"
        "Texture2D<float> dep : register(t1);\n"
        "float alike(float a, float b) { float t = abs(a - b) / max(max(a, b), 1e-6) * 20.0; return 1.0 / (1.0 + t * t); }\n"
        "float dz(float2 fpos)\n"
        "{\n"
        "    int2 dmax = int2((int)(p1.w >> 16), (int)(p1.w & 0xFFFFu)) - 1;\n"
        "    float z = dep.Load(int3(clamp(int2(floor(fpos * f0.yz)), int2(0, 0), dmax), 0));\n"
        "    return ((p1.z & 4u) != 0u) ? z : 1.0 - z;\n"
        "}\n"
        "#endif\n"
        "#if KERNEL == 1\n"   // LUMA: t0 frame -> u0 level 1
        "Texture2D<float4> src : register(t0);\n"
        "RWTexture2D<float> dstL : register(u0);\n"
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.x || id.y >= p0.y) return;\n"
        // LR191: p1.y = ds, the working scale (2, 4 or 8): the average of a ds x ds patch
        "    int ds = (int)p1.y; int2 s0 = int2(id.xy) * ds; int2 smax = int2(p0.zw) - 1; float l = 0;\n"
        "    [loop] for (int j = 0; j < ds; ++j) [loop] for (int i = 0; i < ds; ++i)\n"
        "    {\n"
        "        float3 c = max(src.Load(int3(min(s0 + int2(i, j), smax), 0)).rgb, 0.0);\n"
        "        float y = dot(c, float3(0.2126, 0.7152, 0.0722));\n"
        "        if (p1.x == 2) y = sqrt(y / (1.0 + y));\n"
        "        l += y;\n"
        "    }\n"
        "    dstL[id.xy] = l / (float)(ds * ds);\n"
        "}\n"
        "#elif KERNEL == 2\n"   // DOWN: u0 level k -> u1 level k+1
        "RWTexture2D<float> srcL : register(u0);\n"
        "RWTexture2D<float> dstL : register(u1);\n"
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.x || id.y >= p0.y) return;\n"
        "    int2 s0 = int2(id.xy) * 2; int2 smax = int2(p0.zw) - 1;\n"
        // LR194 (MVecEstPyramid=1, p1.x = 1): separable binomial [1 3 3 1] / 8
        // around the same centre (flow_ref.hpp half_binomial)
        "    if (p1.x != 0u)\n"
        "    {\n"
        "        const float k4[4] = { 0.125, 0.375, 0.375, 0.125 };\n"
        "        float v = 0;\n"
        "        [unroll] for (int j = 0; j < 4; ++j)\n"
        "        {\n"
        "            int yy = clamp(s0.y - 1 + j, 0, smax.y); float r = 0;\n"
        "            [unroll] for (int i = 0; i < 4; ++i) r += k4[i] * srcL[int2(clamp(s0.x - 1 + i, 0, smax.x), yy)];\n"
        "            v += k4[j] * r;\n"
        "        }\n"
        "        dstL[id.xy] = v;\n"
        "        return;\n"
        "    }\n"
        "    dstL[id.xy] = 0.25 * (srcL[min(s0, smax)] + srcL[min(s0 + int2(1, 0), smax)] +\n"
        "                          srcL[min(s0 + int2(0, 1), smax)] + srcL[min(s0 + int2(1, 1), smax)]);\n"
        "}\n"
        "#elif KERNEL == 3\n"   // MATCH
        "RWTexture2D<float> cur : register(u0);\n"
        "RWTexture2D<float> prv : register(u1);\n"
        "RWTexture2D<float4> coarse : register(u2);\n"
        "RWTexture2D<float4> outv : register(u3);\n"
        "RWTexture2D<float> prvm : register(u4);\n"   // LR188: the previous level's window means
        "RWTexture2D<float4> gmt : register(u5);\n"   // LR191: camera motion (coarsest-level px, n, valid)
        "RWTexture2D<float4> tpv : register(u6);\n"   // LR194: last frame's final level-1 field (w < -0.5 = a cut)
        "static float cw[64];\n"
        "static float mc;\n"
        "float sad(int2 c, int2 d, int2 lmax)\n"
        "{\n"
        "    float mp = ((p1.w & 4u) != 0u) ? prvm[clamp(c + d, int2(0, 0), lmax)] : 0.0;\n"
        "    float s = 0;\n"
        "    [loop] for (int j = 0; j < 8; ++j)\n"
        "        [unroll] for (int i = 0; i < 8; ++i)\n"
        "            s += abs((cw[j * 8 + i] - mc) - (prv[clamp(c + int2(i - 4, j - 4) + d, int2(0, 0), lmax)] - mp));\n"
        "    return s;\n"
        "}\n"
        // LR192 (MVecEstSmooth, f0.y = smooth% / 100; 0 = off): selection by
        // cost = SAD + lam * min(|d - pred|_1, 4), lam = f0.y x the window's
        // detail. pred = the median of the 5 coarse vectors x 2 (finer levels)
        // or last frame's camera motion (coarsest, when valid). g_c2 = the best
        // cost 2+ px (Chebyshev) from the current best - the ambiguity signal.
        // Mirrors flow_ref.hpp match() exactly.
        "static float g_lam; static float2 g_pred; static bool g_hp;\n"
        "static float g_lt; static float2 g_pt; static bool g_ht;\n"   // LR194 MVecEstTemporal
        "static float g_la; static float2 g_ga; static float g_at; static bool g_ha;\n"   // LR197 MVecEstAnchor
        "static int2 g_best; static float g_bs; static float g_bc; static float g_c2;\n"
        "float cost_of(int2 d, float s)\n"
        "{\n"
        "    float cv = g_hp ? s + g_lam * min(abs(float(d.x) - g_pred.x) + abs(float(d.y) - g_pred.y), 4.0) : s;\n"
        "    if (g_ht) cv += g_lt * min(abs(float(d.x) - g_pt.x) + abs(float(d.y) - g_pt.y), 4.0);\n"
        "    if (g_ha) cv += g_la * clamp(abs(float(d.x) - g_ga.x) + abs(float(d.y) - g_ga.y) - g_at, 0.0, 4.0);\n"
        "    return cv;\n"
        "}\n"
        "void consider(int2 c, int2 d, int2 lmax)\n"
        "{\n"
        "    float s = sad(c, d, lmax); float cv = cost_of(d, s);\n"
        "    int2 q = abs(d - g_best); bool far_ = max(q.x, q.y) >= 2;\n"
        "    if (cv < g_bc) { if (far_) g_c2 = g_bc; g_bc = cv; g_bs = s; g_best = d; }\n"
        "    else if (far_ && cv < g_c2) g_c2 = cv;\n"
        "}\n"
        "float med5(float a, float b, float c, float d, float e)\n"
        "{\n"
        "    float t[5] = { a, b, c, d, e };\n"
        "    [unroll] for (int i = 1; i < 5; ++i)\n"
        "        [unroll] for (int j = i; j > 0; --j)\n"
        "            if (t[j] < t[j - 1]) { float q = t[j]; t[j] = t[j - 1]; t[j - 1] = q; }\n"
        "    return t[2];\n"
        "}\n"
        "float2 subpix(int2 c, int2 best, float bs, int2 lmax)\n"
        "{\n"
        "    float2 v = float2(best);\n"
        "    float sxm = sad(c, best + int2(-1, 0), lmax), sxp = sad(c, best + int2(1, 0), lmax);\n"
        "    float sym = sad(c, best + int2(0, -1), lmax), syp = sad(c, best + int2(0, 1), lmax);\n"
        "    float ax = sxm - 2.0 * bs + sxp, ay = sym - 2.0 * bs + syp;\n"
        "    if (ax > 1e-5) v.x += clamp(0.5 * (sxm - sxp) / ax, -0.5, 0.5);\n"
        "    if (ay > 1e-5) v.y += clamp(0.5 * (sym - syp) / ay, -0.5, 0.5);\n"
        "    return v;\n"
        "}\n"
        // p0.xy level size, p0.zw block grid, p1.xy coarse grid, p1.z radius,
        // p1.w flags (1 coarse, 2 finest, 4 zero-mean, 8 LR188 confidence,
        // 16 LR191 last frame's camera motion = 2nd centre (coarsest), 32 LR191
        // this frame's camera motion x f0.x = one more predictor (finer levels),
        // 64 LR194 last frame's final field in u6 is usable (finest), f0.z = MVecEstTemporal / 100,
        // 128 LR197 MVecEstAnchor: this frame's camera motion x f0.x as a capped
        // preference with a dead zone of 0.75 x f0.x + 1 px, weight f0.w x detail)
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.z || id.y >= p0.w) return;\n"
        "    int2 lmax = int2(p0.xy) - 1;\n"
        "    int2 c = int2(id.xy) * 4 + 2;\n"
        "    float mean = 0;\n"
        "    [loop] for (int j = 0; j < 8; ++j)\n"
        "        [unroll] for (int i = 0; i < 8; ++i)\n"
        "        { float v = cur[clamp(c + int2(i - 4, j - 4), int2(0, 0), lmax)]; cw[j * 8 + i] = v; mean += v; }\n"
        "    mean *= (1.0 / 64.0);\n"
        "    float energy = 0;\n"
        "    [unroll] for (int k = 0; k < 64; ++k) energy += abs(cw[k] - mean);\n"
        "    mc = ((p1.w & 4u) != 0u) ? mean : 0.0;\n"
        "    g_lam = f0.y * energy; g_hp = false; g_pred = float2(0, 0);\n"
        "    if ((p1.w & 1u) != 0u)\n"
        "    {\n"
        "        int2 cb = int2(id.xy >> 1u); int2 cmax = int2(p1.xy) - 1;\n"   // LR207: unsigned halving (X3556) - id is never negative, same value
        "        float2 a = coarse[clamp(cb, int2(0, 0), cmax)].xy, b = coarse[clamp(cb + int2(1, 0), int2(0, 0), cmax)].xy;\n"
        "        float2 e = coarse[clamp(cb + int2(-1, 0), int2(0, 0), cmax)].xy, f = coarse[clamp(cb + int2(0, 1), int2(0, 0), cmax)].xy;\n"
        "        float2 h = coarse[clamp(cb + int2(0, -1), int2(0, 0), cmax)].xy;\n"
        "        g_pred = float2(med5(a.x, b.x, e.x, f.x, h.x), med5(a.y, b.y, e.y, f.y, h.y)) * 2.0; g_hp = true;\n"
        "    }\n"
        "    else if ((p1.w & 16u) != 0u)\n"
        "    {\n"
        "        float4 gv = gmt[int2(0, 0)];\n"
        "        if (gv.w > 0.5) { g_pred = gv.xy; g_hp = true; }\n"
        "    }\n"
        "    g_ht = false; g_pt = float2(0, 0); g_lt = f0.z * energy;\n"
        "    if ((p1.w & 64u) != 0u && f0.z > 0.0)\n"
        "    {\n"
        "        int2 gmx = int2(p0.zw) - 1;\n"
        "        float4 t0 = tpv[int2(id.xy)];\n"
        "        if (t0.w > -0.5)\n"
        "        {\n"
        "            g_pt = tpv[clamp(int2(id.xy) + int2(round(t0.xy * 0.25)), int2(0, 0), gmx)].xy; g_ht = true;\n"
        "        }\n"
        "    }\n"
        "    g_ha = false; g_ga = float2(0, 0); g_la = f0.w * energy; g_at = 0.75 * f0.x + 1.0;\n"
        "    if ((p1.w & 160u) == 160u && f0.w > 0.0)\n"
        "    {\n"
        "        float4 gv = gmt[int2(0, 0)];\n"
        "        if (gv.w > 0.5) { g_ga = gv.xy * f0.x; g_ha = true; }\n"
        "    }\n"
        "    g_best = int2(0, 0); g_bs = sad(c, g_best, lmax); const float s0 = g_bs;\n"
        "    g_bc = cost_of(g_best, g_bs); g_c2 = 3.0e38;\n"
        "    if ((p1.w & 1u) != 0u)\n"
        "    {\n"
        "        int2 cb = int2(id.xy >> 1u); int2 cmax = int2(p1.xy) - 1;\n"   // LR207: unsigned halving (X3556) - id is never negative, same value
        "        const int2 o[5] = { int2(0, 0), int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };\n"
        "        [unroll] for (int k = 0; k < 5; ++k)\n"
        "            consider(c, int2(round(coarse[clamp(cb + o[k], int2(0, 0), cmax)].xy * 2.0)), lmax);\n"
        "        if ((p1.w & 32u) != 0u)\n"
        "        {\n"
        "            float4 gv = gmt[int2(0, 0)];\n"
        "            if (gv.w > 0.5) consider(c, int2(round(gv.xy * f0.x)), lmax);\n"
        "        }\n"
        "        if (g_ht) consider(c, int2(round(g_pt)), lmax);\n"   // LR194
        "    }\n"
        "    int R = (int)p1.z; int2 ctr = g_best;\n"
        "    [loop] for (int dy = -R; dy <= R; ++dy)\n"
        "        [loop] for (int dx = -R; dx <= R; ++dx)\n"
        "        {\n"
        "            if (dx == 0 && dy == 0) continue;\n"
        "            consider(c, ctr + int2(dx, dy), lmax);\n"
        "        }\n"
        "    if ((p1.w & 16u) != 0u)\n"
        "    {\n"
        "        float4 gv = gmt[int2(0, 0)];\n"
        "        int2 c2 = int2(round(gv.xy));\n"
        "        if (gv.w > 0.5 && (c2.x != 0 || c2.y != 0))\n"
        "            [loop] for (int ey = -R; ey <= R; ++ey)\n"
        "                [loop] for (int ex = -R; ex <= R; ++ex)\n"
        "                    consider(c, c2 + int2(ex, ey), lmax);\n"
        "    }\n"
        "    float2 v = float2(g_best); float bs = g_bs;\n"
        "    if ((p1.w & 2u) == 0u && f0.y > 0.0) v = subpix(c, g_best, bs, lmax);\n"   // LR192: sub-pixel coarse vectors feed the prediction
        "    if ((p1.w & 2u) != 0u)\n"
        "    {\n"
        "        float c0 = cost_of(int2(0, 0), s0);\n"
        "        if (c0 <= g_bc * 1.03 + 0.02) { v = float2(0, 0); bs = s0; g_bc = c0; }\n"
        "        else v = subpix(c, g_best, bs, lmax);\n"
        "    }\n"
        "    float conf;\n"
        "    if ((p1.w & 8u) != 0u)\n"
        "        conf = saturate((energy / 64.0) / 0.01) * saturate(1.0 - bs / (energy + 1e-4));\n"
        "    else\n"
        "        conf = saturate(1.0 - bs / (energy + 0.32));\n"
        // w: the share of the window's detail the best match leaves unexplained
        // (the scene-cut signal); 4 = no detail to judge
        "    if (f0.y > 0.0 && g_c2 < 1.0e38)\n"   // LR192: ambiguous - another offset 2+ px away within 5% of the detail
        "    {\n"
        "        float amb = (g_c2 - g_bc) / (energy + 1e-4);\n"
        "        if (amb < 0.05) conf *= max(amb, 0.0) / 0.05;\n"
        "    }\n"
        "    float w = (energy / 64.0 >= 0.0025) ? min(bs / energy, 3.0) : 4.0;\n"
        "    outv[id.xy] = float4(v, conf, w);\n"
        "}\n"
        "#elif KERNEL == 4\n"   // SMOOTH: confidence-weighted 3x3 vector median (+ LR193 fill)
        "RWTexture2D<float4> vin : register(u0);\n"
        "RWTexture2D<float4> vout : register(u1);\n"
        "RWTexture2D<float4> bdep : register(u2);\n"   // LR193: block depth (x nearness, y purity)
        "RWTexture2D<float4> gmt : register(u5);\n"    // LR193: this frame's camera motion
        "RWTexture2D<float4> cutf : register(u3);\n"   // LR194: this frame's cut result
        // p1.z: 1 fill (MVecEstFill), 2 depth valid, 8 camera motion usable,
        // 16 LR194 cut result valid (a cut writes w = -1 so next frame's
        // MVecEstTemporal ignores this field); f0.w coarsest -> level-1 px
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.z || id.y >= p0.w) return;\n"
        "    int2 gmax = int2(p0.zw) - 1;\n"
        "    float4 n[9];\n"
        "    [unroll] for (int k = 0; k < 9; ++k)\n"
        "        n[k] = vin[clamp(int2(id.xy) + int2(k % 3 - 1, k / 3 - 1), int2(0, 0), gmax)];\n"
        "    float bc = 1e30; float2 bv = n[4].xy;\n"
        "    [unroll] for (int a = 0; a < 9; ++a)\n"
        "    {\n"
        "        float cst = 0;\n"
        "        [unroll] for (int b = 0; b < 9; ++b)\n"
        "            cst += (n[b].z + 0.05) * (abs(n[a].x - n[b].x) + abs(n[a].y - n[b].y));\n"
        "        if (cst < bc) { bc = cst; bv = n[a].xy; }\n"
        "    }\n"
        "    if ((p1.z & 1u) != 0u && n[4].z < 0.25)\n"
        "    {\n"
        "        bool dk = (p1.z & 2u) != 0u;\n"
        "        float zc = dk ? bdep[int2(id.xy)].x : 0.0;\n"
        "        float sw = 0; float2 sv = float2(0, 0);\n"
        "        [loop] for (int j = -2; j <= 2; ++j)\n"
        "            [loop] for (int i = -2; i <= 2; ++i)\n"
        "            {\n"
        "                int2 u = int2(id.xy) + int2(i, j);\n"
        "                if (u.x < 0 || u.y < 0 || u.x > gmax.x || u.y > gmax.y) continue;\n"
        "                float4 e = vin[u];\n"
        "                if (e.z < 0.25) continue;\n"
        "                float wv = e.z;\n"
        "                if (dk) { float4 q = bdep[u]; wv *= alike(zc, q.x) * q.y; }\n"
        "                sw += wv; sv += wv * e.xy;\n"
        "            }\n"
        "        if (sw > 0.05) bv = sv / sw;\n"
        "        else if ((p1.z & 8u) != 0u)\n"
        "        {\n"
        "            float4 gv = gmt[int2(0, 0)];\n"
        "            if (gv.w > 0.5) bv = gv.xy * f0.w;\n"
        "        }\n"
        "    }\n"
        "    bool cutnow = (p1.z & 16u) != 0u && cutf[int2(0, 0)].x > 0.5;\n"
        "    vout[id.xy] = float4(bv, n[4].z, cutnow ? -1.0 : n[4].w);\n"
        "}\n"
        "#elif KERNEL == 5\n"   // OUT: block field -> one vector per full-resolution pixel
        "RWTexture2D<float4> vf : register(u0);\n"
        "RWTexture2D<float2> mv : register(u1);\n"
        "RWTexture2D<float4> bdep : register(u2);\n"   // LR193
        "RWTexture2D<float4> cutf : register(u5);\n"
        "RWTexture2D<float4> gmo : register(u3);\n"   // LR195: this frame's camera motion (coarsest-level px, n, valid)
        // p0.xy full size, p0.zw grid, p1.x 1 = write zero, f0.x full/level-1 scale; LR193 p1.z bit 2 = depth;
        // LR195 p1.z bit 64 = on a cut write the camera motion x f0.w (coarsest -> full px) when it is valid
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.x || id.y >= p0.y) return;\n"
        "    if (p1.x != 0u) { mv[id.xy] = float2(0, 0); return; }\n"
        "    if (p1.y != 0u && cutf[int2(0, 0)].x > 0.5)\n"
        "    {\n"
        "        float4 gv = gmo[int2(0, 0)];\n"
        "        mv[id.xy] = ((p1.z & 64u) != 0u && gv.w > 0.5) ? gv.xy * f0.w : float2(0, 0);\n"
        "        return;\n"
        "    }\n"
        "    float2 g = ((float2(id.xy) + 0.5) / f0.x) / 4.0 - 0.5;\n"
        "    int2 g0 = int2(floor(g)); float2 t = g - float2(g0); int2 gmax = int2(p0.zw) - 1;\n"
        "    float2 a = vf[clamp(g0, int2(0, 0), gmax)].xy, b = vf[clamp(g0 + int2(1, 0), int2(0, 0), gmax)].xy;\n"
        "    float2 c = vf[clamp(g0 + int2(0, 1), int2(0, 0), gmax)].xy, d = vf[clamp(g0 + int2(1, 1), int2(0, 0), gmax)].xy;\n"
        "    float2 v = lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);\n"
        "    if ((p1.z & 2u) != 0u)\n"
        "    {\n"
        "        float zp = dz(float2(id.xy) + 0.5);\n"
        "        float4 qa = bdep[clamp(g0, int2(0, 0), gmax)], qb = bdep[clamp(g0 + int2(1, 0), int2(0, 0), gmax)];\n"
        "        float4 qc = bdep[clamp(g0 + int2(0, 1), int2(0, 0), gmax)], qd = bdep[clamp(g0 + int2(1, 1), int2(0, 0), gmax)];\n"
        "        float wa = (1.0 - t.x) * (1.0 - t.y) * alike(zp, qa.x) * qa.y;\n"
        "        float wb = t.x * (1.0 - t.y) * alike(zp, qb.x) * qb.y;\n"
        "        float wc = (1.0 - t.x) * t.y * alike(zp, qc.x) * qc.y;\n"
        "        float wd = t.x * t.y * alike(zp, qd.x) * qd.y;\n"
        "        float ws = wa + wb + wc + wd;\n"
        "        if (ws > 1e-4) v = (wa * a + wb * b + wc * c + wd * d) / ws;\n"
        "    }\n"
        "    mv[id.xy] = v * f0.x;\n"
        "}\n"
        "#elif KERNEL == 6\n"   // VIEW: direction = hue, speed = saturation, low confidence = grey
        "RWTexture2D<float4> vf : register(u0);\n"
        "RWTexture2D<float4> dst : register(u1);\n"
        "RWTexture2D<float4> errm : register(u2);\n"   // LR201: the self-check (p1.x = 2)
        "RWTexture2D<float4> cutf : register(u5);\n"
        "float3 hue(float h) { return saturate(abs(frac(h + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0); }\n"
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.x || id.y >= p0.y) return;\n"
        "    float2 g = ((float2(id.xy) + 0.5) / f0.x) / 4.0;\n"
        "    float4 e = vf[clamp(int2(g), int2(0, 0), int2(p0.zw) - 1)];\n"
        "    float2 v = e.xy * f0.x;\n"
        "    float m = length(v);\n"
        "    float3 col = lerp(float3(1, 1, 1), hue(atan2(v.y, v.x) / 6.2831853 + 0.5), saturate(m / 24.0));\n"
        "    col = lerp(float3(0.35, 0.35, 0.35), col, e.z);\n"
        // LR201 (MVecEstView=2): the self-check - green = the motion sent on
        // explains the block, yellow = half, red = it does not; grey = nothing to judge.
        "    if (p1.x == 2u)\n"
        "    {\n"
        "        float er = errm[clamp(int2(g), int2(0, 0), int2(p0.zw) - 1)].x;\n"
        "        float t = saturate(er / 0.8);\n"
        "        col = (er >= 3.5) ? float3(0.35, 0.35, 0.35) : float3(saturate(2.0 * t), saturate(2.0 - 2.0 * t) * 0.8, 0.0);\n"
        "    }\n"
        "    if (p1.y != 0u && cutf[int2(0, 0)].x > 0.5) col = float3(0.55, 0.0, 0.0);\n"   // LR188: a scene cut paints dark red

        "    float4 o = dst[id.xy];\n"
        "    o.rgb = lerp(o.rgb, col * f0.y, 0.65);\n"
        "    dst[id.xy] = o;\n"
        "}\n"
        "#elif KERNEL == 7\n"   // CUT (LR188): one group of 64 reads the finest field
        "RWTexture2D<float4> vin : register(u3);\n"
        "RWTexture2D<float4> cutf : register(u5);\n"
        "groupshared float gs_r[1024]; groupshared float gs_k[1024]; groupshared uint gs_n[1024];\n"
        // p0.zw grid, f0.x MVecEstCut. LR189: one group of 1024 (was 64), so
        // each thread reads ~56 blocks at 2560x1440 instead of ~900.
        "[numthreads(1024,1,1)] void main(uint3 t : SV_GroupThreadID)\n"
        "{\n"
        "    uint total = p0.z * p0.w; float r = 0, k = 0; uint n = 0;\n"
        "    [loop] for (uint i = t.x; i < total; i += 1024u)\n"
        "    {\n"
        "        float4 e = vin[int2(i % p0.z, i / p0.z)];\n"
        "        k += e.z;\n"
        "        if (e.w < 4.0) { r += min(e.w, 2.0); ++n; }\n"
        "    }\n"
        "    gs_r[t.x] = r; gs_k[t.x] = k; gs_n[t.x] = n;\n"
        "    GroupMemoryBarrierWithGroupSync();\n"
        "    [unroll] for (uint s = 512u; s > 0u; s >>= 1)\n"
        "    {\n"
        "        if (t.x < s) { gs_r[t.x] += gs_r[t.x + s]; gs_k[t.x] += gs_k[t.x + s]; gs_n[t.x] += gs_n[t.x + s]; }\n"
        "        GroupMemoryBarrierWithGroupSync();\n"
        "    }\n"
        "    if (t.x == 0u)\n"
        "    {\n"
        "        float mr = gs_n[0] > 0u ? gs_r[0] / (float)gs_n[0] : 0.0;\n"
        "        bool cut = f0.x > 0.0 && gs_n[0] * 4u >= total && mr > f0.x;\n"
        // LR201 (MVecEstCutJump, f0.y; 0 = off): texel (1,0) keeps the running
        // level of mr (x; p1.x = 1 when it is valid). A cut that is not a jump
        // of more than f0.y above that level is held back (z = 1). Mirrors
        // flow_ref.hpp cut_hold().
        "        float4 cs = cutf[int2(1, 0)];\n"
        "        float lvl = (p1.x != 0u) ? cs.x : mr;\n"
        "        bool held = cut && f0.y > 0.0 && mr - lvl <= f0.y;\n"
        "        if (held) cut = false;\n"
        "        cutf[int2(0, 0)] = float4(cut ? 1.0 : 0.0, mr, gs_k[0] / (float)max(total, 1u), (float)gs_n[0] / (float)max(total, 1u));\n"
        "        cutf[int2(1, 0)] = float4((p1.x != 0u) ? lvl + 0.25 * (mr - lvl) : mr, 1.0, held ? 1.0 : 0.0, lvl);\n"
        "    }\n"
        "}\n"
        "#elif KERNEL == 8\n"   // MEAN (LR188): the 8x8 window average (offsets -4..+3) per pixel
        "RWTexture2D<float> srcL : register(u0);\n"
        "RWTexture2D<float> dstM : register(u1);\n"
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.x || id.y >= p0.y) return;\n"
        "    int2 lmax = int2(p0.xy) - 1; float m = 0;\n"
        "    [loop] for (int j = -4; j < 4; ++j)\n"
        "        [unroll] for (int i = -4; i < 4; ++i) m += srcL[clamp(int2(id.xy) + int2(i, j), int2(0, 0), lmax)];\n"
        "    dstM[id.xy] = m * (1.0 / 64.0);\n"
        "}\n"
        "#elif KERNEL == 9\n"   // GM (LR191): camera motion = per-component lower median of confident coarsest blocks
        "RWTexture2D<float4> vin : register(u3);\n"
        "RWTexture2D<float4> gmt : register(u5);\n"
        "groupshared float gx[1024]; groupshared float gy[1024]; groupshared uint gn; groupshared float rx; groupshared float ry;\n"
        // p0.zw coarsest grid. The first 1024 blocks at most (as the CPU twin).
        "[numthreads(1024,1,1)] void main(uint3 t : SV_GroupThreadID)\n"
        "{\n"
        "    uint total = min(p0.z * p0.w, 1024u);\n"
        "    if (t.x == 0u) { gn = 0u; rx = 0.0; ry = 0.0; }\n"
        "    GroupMemoryBarrierWithGroupSync();\n"
        "    if (t.x < total)\n"
        "    {\n"
        "        float4 e = vin[int2(t.x % p0.z, t.x / p0.z)];\n"
        "        if (e.z >= 0.25) { uint i; InterlockedAdd(gn, 1u, i); gx[i] = e.x; gy[i] = e.y; }\n"
        "    }\n"
        "    GroupMemoryBarrierWithGroupSync();\n"
        "    uint n = gn;\n"
        "    if (n > 0u && t.x < n)\n"
        "    {\n"
        "        uint m = (n - 1u) / 2u; float vx = gx[t.x], vy = gy[t.x];\n"
        "        uint lx = 0u, ex = 0u, ly = 0u, ey = 0u;\n"
        "        [loop] for (uint j = 0u; j < n; ++j)\n"
        "        {\n"
        "            lx += (gx[j] < vx) ? 1u : 0u; ex += (gx[j] == vx) ? 1u : 0u;\n"
        "            ly += (gy[j] < vy) ? 1u : 0u; ey += (gy[j] == vy) ? 1u : 0u;\n"
        "        }\n"
        "        if (lx <= m && m < lx + ex) rx = vx;\n"
        "        if (ly <= m && m < ly + ey) ry = vy;\n"
        "    }\n"
        "    GroupMemoryBarrierWithGroupSync();\n"
        "    if (t.x == 0u) gmt[int2(0, 0)] = float4(rx, ry, (float)n, n >= 4u ? 1.0 : 0.0);\n"
        "}\n"
        "#elif KERNEL == 10\n"   // BDEP (LR193): per level-1 block, depth at the centre and purity
        "RWTexture2D<float4> bdep : register(u2);\n"
        // p0.zw grid, f0.x full/level-1 scale (+ the depth constants above)
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.z || id.y >= p0.w) return;\n"
        "    float2 b = float2(id.xy) * 4.0;\n"
        "    float c = dz((b + 2.0) * f0.x);\n"
        "    float a0 = dz((b + float2(0.5, 0.5)) * f0.x), a1 = dz((b + float2(3.5, 0.5)) * f0.x);\n"
        "    float a2 = dz((b + float2(0.5, 3.5)) * f0.x), a3 = dz((b + float2(3.5, 3.5)) * f0.x);\n"
        "    float lo = min(min(min(a0, a1), min(a2, a3)), c), hi = max(max(max(a0, a1), max(a2, a3)), c);\n"
        "    bdep[int2(id.xy)] = float4(c, alike(lo, hi), 0, 0);\n"
        "}\n"
        "#elif KERNEL == 11\n"   // ERR (LR201, MVecEstCheck): the self-check per level-1 block
        "RWTexture2D<float> cur : register(u0);\n"
        "RWTexture2D<float> prv : register(u1);\n"
        "RWTexture2D<float4> vfin : register(u2);\n"   // the final level-1 field (SMOOTH's output; w = -1 on a cut)
        "RWTexture2D<float4> errm : register(u3);\n"
        "RWTexture2D<float4> vmat : register(u5);\n"   // the matcher's finest field (w = its unexplained share)
        "float bil(float2 q, int2 lmax)\n"
        "{\n"
        "    int2 a = int2(floor(q)); float2 t = q - float2(a);\n"
        "    float v00 = prv[clamp(a, int2(0, 0), lmax)], v10 = prv[clamp(a + int2(1, 0), int2(0, 0), lmax)];\n"
        "    float v01 = prv[clamp(a + int2(0, 1), int2(0, 0), lmax)], v11 = prv[clamp(a + int2(1, 1), int2(0, 0), lmax)];\n"
        "    float top = v00 + (v10 - v00) * t.x, bot = v01 + (v11 - v01) * t.x;\n"
        "    return top + (bot - top) * t.y;\n"
        "}\n"
        // p0.xy level-1 size, p0.zw grid, p1.w bit 4 zero-mean. Mirrors flow_ref.hpp self_check().
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.z || id.y >= p0.w) return;\n"
        "    float4 fv = vfin[int2(id.xy)];\n"
        "    float mw = vmat[int2(id.xy)].w;\n"
        "    if (fv.w < -0.5) { errm[int2(id.xy)] = float4(4.0, mw, 0, 0); return; }\n"   // a cut: not judged
        "    int2 lmax = int2(p0.xy) - 1; int2 c = int2(id.xy) * 4 + 2;\n"
        "    float cw[64], pw[64]; float mc = 0, mp = 0;\n"
        "    [loop] for (int j = 0; j < 8; ++j)\n"
        "        [unroll] for (int i = 0; i < 8; ++i)\n"
        "        {\n"
        "            float a = cur[clamp(c + int2(i - 4, j - 4), int2(0, 0), lmax)];\n"
        "            float b = bil(float2(c + int2(i - 4, j - 4)) + fv.xy, lmax);\n"
        "            cw[j * 8 + i] = a; pw[j * 8 + i] = b; mc += a; mp += b;\n"
        "        }\n"
        "    mc *= (1.0 / 64.0); mp *= (1.0 / 64.0);\n"
        "    bool zm = (p1.w & 4u) != 0u; float energy = 0, s = 0;\n"
        "    [unroll] for (int k = 0; k < 64; ++k)\n"
        "    {\n"
        "        energy += abs(cw[k] - mc);\n"
        "        s += zm ? abs((cw[k] - mc) - (pw[k] - mp)) : abs(cw[k] - pw[k]);\n"
        "    }\n"
        "    float e = (energy / 64.0 >= 0.0025) ? min(s / energy, 3.0) : 4.0;\n"
        "    errm[int2(id.xy)] = float4(e, mw, 0, 0);\n"
        "}\n"
        "#elif KERNEL == 12\n"   // ESUM (LR201): one group of 1024 sums the self-check
        "RWTexture2D<float4> errm : register(u3);\n"
        "RWTexture2D<float4> errs : register(u5);\n"
        "groupshared float gs_e[1024]; groupshared float gs_m[1024]; groupshared uint gs_n[1024]; groupshared uint gs_b[1024];\n"
        "[numthreads(1024,1,1)] void main(uint3 t : SV_GroupThreadID)\n"
        "{\n"
        "    uint total = p0.z * p0.w; float e = 0, m = 0; uint n = 0, b = 0;\n"
        "    [loop] for (uint i = t.x; i < total; i += 1024u)\n"
        "    {\n"
        "        float4 q = errm[int2(i % p0.z, i / p0.z)];\n"
        "        if (q.x < 4.0) { e += min(q.x, 2.0); m += (q.y < 4.0) ? min(q.y, 2.0) : min(q.x, 2.0); ++n; if (q.x > 0.5) ++b; }\n"
        "    }\n"
        "    gs_e[t.x] = e; gs_m[t.x] = m; gs_n[t.x] = n; gs_b[t.x] = b;\n"
        "    GroupMemoryBarrierWithGroupSync();\n"
        "    [unroll] for (uint s = 512u; s > 0u; s >>= 1)\n"
        "    {\n"
        "        if (t.x < s) { gs_e[t.x] += gs_e[t.x + s]; gs_m[t.x] += gs_m[t.x + s]; gs_n[t.x] += gs_n[t.x + s]; gs_b[t.x] += gs_b[t.x + s]; }\n"
        "        GroupMemoryBarrierWithGroupSync();\n"
        "    }\n"
        "    if (t.x == 0u)\n"
        "    {\n"
        "        float nn = (float)max(gs_n[0], 1u);\n"
        "        errs[int2(0, 0)] = float4(gs_e[0] / nn, (float)gs_b[0] / nn, gs_m[0] / nn, (float)gs_n[0]);\n"
        "    }\n"
        "}\n"
        "#elif KERNEL == 13\n"   // FIX (LR211, MVecEstFix): per-area repair of the final level-1 field
        "RWTexture2D<float> cur : register(u0);\n"
        "RWTexture2D<float> prv : register(u1);\n"
        "RWTexture2D<float4> vfin : register(u2);\n"   // SMOOTH's output (w = -1 on a cut frame)
        "RWTexture2D<float4> vfx : register(u3);\n"    // the repaired field, copied back over vfin afterwards
        "RWTexture2D<float4> gmt : register(u5);\n"    // this frame's camera motion (coarsest-level px, n, valid)
        "RWTexture2D<float4> vraw : register(u6);\n"   // the matcher's finest field, before smoothing
        "float bil(float2 q, int2 lmax)\n"
        "{\n"
        "    int2 a = int2(floor(q)); float2 t = q - float2(a);\n"
        "    float v00 = prv[clamp(a, int2(0, 0), lmax)], v10 = prv[clamp(a + int2(1, 0), int2(0, 0), lmax)];\n"
        "    float v01 = prv[clamp(a + int2(0, 1), int2(0, 0), lmax)], v11 = prv[clamp(a + int2(1, 1), int2(0, 0), lmax)];\n"
        "    float top = v00 + (v10 - v00) * t.x, bot = v01 + (v11 - v01) * t.x;\n"
        "    return top + (bot - top) * t.y;\n"
        "}\n"
        // the self-check's measure (kernel 11) for one block and one vector:
        // the share of the block's detail the vector leaves unexplained; 4 = no detail.
        "float blk_err(int2 c, float2 v, int2 lmax, bool zm)\n"
        "{\n"
        "    float mc = 0, mp = 0;\n"
        "    [loop] for (int j = 0; j < 8; ++j)\n"
        "        [unroll] for (int i = 0; i < 8; ++i)\n"
        "        {\n"
        "            mc += cur[clamp(c + int2(i - 4, j - 4), int2(0, 0), lmax)];\n"
        "            mp += bil(float2(c + int2(i - 4, j - 4)) + v, lmax);\n"
        "        }\n"
        "    mc *= (1.0 / 64.0); mp *= (1.0 / 64.0);\n"
        "    float energy = 0, s = 0;\n"
        "    [loop] for (int j2 = 0; j2 < 8; ++j2)\n"
        "        [unroll] for (int i2 = 0; i2 < 8; ++i2)\n"
        "        {\n"
        "            float a = cur[clamp(c + int2(i2 - 4, j2 - 4), int2(0, 0), lmax)];\n"
        "            float b = bil(float2(c + int2(i2 - 4, j2 - 4)) + v, lmax);\n"
        "            energy += abs(a - mc);\n"
        "            s += zm ? abs((a - mc) - (b - mp)) : abs(a - b);\n"
        "        }\n"
        "    return (energy / 64.0 >= 0.0025) ? min(s / energy, 3.0) : 4.0;\n"
        "}\n"
        // lower median (rank 3 of 8)
        "float med8(float x[8])\n"
        "{\n"
        "    float r = x[0];\n"
        "    [unroll] for (int i = 0; i < 8; ++i)\n"
        "    {\n"
        "        int lt = 0, le = 0;\n"
        "        [unroll] for (int k = 0; k < 8; ++k) { lt += (x[k] < x[i]) ? 1 : 0; le += (x[k] <= x[i]) ? 1 : 0; }\n"
        "        if (lt <= 3 && le > 3) r = x[i];\n"
        "    }\n"
        "    return r;\n"
        "}\n"
        // p0.xy level-1 size, p0.zw grid; p1.z bit 4 zero-mean, bit 8 camera motion usable;
        // f0.x badly off (0.5), f0.y nothing explains it (1.0), f0.z keep a candidate only
        // below this share of the block's own error (0.8), f0.w coarsest -> level-1 px.
        // Mirrors flow_ref.hpp repair().
        "[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    if (id.x >= p0.z || id.y >= p0.w) return;\n"
        "    float4 fv = vfin[int2(id.xy)];\n"
        "    int2 lmax = int2(p0.xy) - 1; int2 gmax = int2(p0.zw) - 1; int2 c = int2(id.xy) * 4 + 2;\n"
        "    bool zm = (p1.z & 4u) != 0u;\n"
        "    float2 w0 = float2(c - 4), w1 = w0 + 8.0, lm = float2(lmax);\n"
        // a window that leaves the frame (here or where its vector points) samples clamped
        // edge pixels: its error says nothing, so it is left alone (as flow_ref.hpp)
        "    bool inside = all(w0 >= 0.0) && all(w1 <= lm) && all(w0 + fv.xy >= 0.0) && all(w1 + fv.xy <= lm);\n"
        "    float e0 = inside ? blk_err(c, fv.xy, lmax, zm) : 0.0;\n"
        "    float2 best = fv.xy;\n"
        "    if (inside && e0 > f0.x && e0 < 3.5)\n"
        "    {\n"
        "        float4 gv = gmt[int2(0, 0)];\n"
        "        bool gok = (p1.z & 8u) != 0u && gv.w > 0.5;\n"
        "        float2 gvec = gv.xy * f0.w;\n"
        "        float nx[8], ny[8];\n"
        "        [unroll] for (int k = 0; k < 8; ++k)\n"
        "        {\n"
        "            int kk = (k < 4) ? k : k + 1;\n"   // skip the centre (index 4 of the 3x3)
        "            float4 e = vfin[clamp(int2(id.xy) + int2(kk % 3 - 1, kk / 3 - 1), int2(0, 0), gmax)];\n"
        "            nx[k] = e.x; ny[k] = e.y;\n"
        "        }\n"
        "        float2 med = float2(med8(nx), med8(ny));\n"
        "        float2 raw = vraw[int2(id.xy)].xy;\n"
        "        float be = 1e30; float2 bv = fv.xy;\n"
        "        if (gok) { float e = blk_err(c, gvec, lmax, zm); if (e < be) { be = e; bv = gvec; } }\n"
        "        { float e = blk_err(c, med, lmax, zm); if (e < be) { be = e; bv = med; } }\n"
        "        { float e = blk_err(c, raw, lmax, zm); if (e < be) { be = e; bv = raw; } }\n"
        "        if (be < e0 * f0.z) best = bv;\n"
        "        if (min(be, e0) >= f0.y && gok) best = gvec;\n"   // nothing explains it: the camera motion (a per-area cut)
        "    }\n"
        "    vfx[int2(id.xy)] = float4(best, fv.z, fv.w);\n"
        "}\n"
        "#endif\n";

    enum { K_LUMA = 0, K_DOWN, K_MATCH, K_SMOOTH, K_OUT, K_VIEW, K_CUT, K_MEAN, K_GM, K_BDEP, K_ERR, K_ESUM, K_FIX, K_N };   // LR211: K_FIX = kernel 13
    constexpr int kMaxLevels = mgpu::flow_ref::kMaxLevels;   // LR191: 8
    constexpr UINT kGroupDesc = 7;   // UAVs per dispatch table (u0..u6; LR194: u6 = last frame's field)
    constexpr UINT kViewTables = 4;  // debug-view targets remembered (LR188: 2 -> 4, see draw_view)

    // mgpu.ini keys, read when the estimator is built.
    struct keys
    {
        int view = 0;              // MVecEstView
        bool zero_mean = true;     // MVecEstZeroMean (LR188)
        bool new_conf = true;      // MVecEstConf (LR188)
        float cut = 0.6f;          // MVecEstCut (LR188), 0 = off
        int reach = 20;            // MVecEstReach (LR191): % of the width per frame, 5..50
        int scale = 0;             // MVecEstScale (LR191): 0 auto, 2/4/8
        bool global = true;        // MVecEstGlobal (LR191): camera-motion candidate + 2nd search centre
        int smooth = 2;            // MVecEstSmooth (LR192, percent, 0..20): prefer the expected motion among look-alikes; 0 = off
        bool fill = true;          // MVecEstFill (LR193): unsure blocks take their confident neighbours' motion
        bool depth = true;         // MVecEstDepth (LR193): depth guides the fill and the per-pixel upsample
        // LR196: the defaults are David's best RoboCop settings (MVec=2 itself stays off by default)
        int temporal = 20;         // MVecEstTemporal (LR194, percent; LR196 0..25): prefer last frame's motion; 0 = off
        bool cut_global = true;    // MVecEstCutGlobal (LR195): on a scene cut use the camera motion, not zero
        bool pyramid = true;       // MVecEstPyramid (LR194): 1 = binomial downsampling, 0 = 2x2 average (LR196 default 1)
        int anchor = 20;           // MVecEstAnchor (LR197, percent 0..50): hold repeating patterns to the camera turn; 0 = off (LR198 default 20)
        float cut_jump = 0.0f;     // MVecEstCutJump (LR201, 0..1): a cut must also jump this much above the recent level; 0 = off
        bool check = false;        // MVecEstCheck (LR201): the self-check (log + MVecEstView=2); changes no vector
        bool fix = false;          // MVecEstFix (LR211): per-area repair of badly-off blocks; per-area scene cuts
        float fix_cut = 0.0f;      // MVecEstFixCut (LR214): with MVecEstFix, a higher whole-frame cut threshold; 0 = MVecEstCut
    };

    // Background build (LR188): compile + root signature + pipelines.
    struct prep
    {
        HANDLE th = nullptr;
        ID3D12Device *dev = nullptr;          // AddRef'd while the thread runs
        ID3D12RootSignature *rs = nullptr;
        ID3D12PipelineState *pso[K_N] = {};
        bool ok = false;
        char err[600] = {};
        unsigned long long ms = 0;
    };
    prep gp;

    struct ctx
    {
        bool built = false, failed = false;
        ID3D12Device *dev = nullptr;
        ID3D12Resource *mvec = nullptr;
        UINT w = 0, h = 0;
        int L = 0;
        UINT lw[kMaxLevels + 1] = {}, lh[kMaxLevels + 1] = {};   // level sizes, index 1..L
        UINT bw[kMaxLevels + 1] = {}, bh[kMaxLevels + 1] = {};   // block grids
        ID3D12Resource *lum[2][kMaxLevels + 1] = {};
        ID3D12Resource *vec[kMaxLevels + 1] = {};
        ID3D12Resource *vsm = nullptr;
        ID3D12RootSignature *rs = nullptr;
        ID3D12PipelineState *pso[K_N] = {};
        ID3D12DescriptorHeap *heap = nullptr;
        UINT inc = 0;
        // Descriptor layout: see kUavBase
        ID3D12Resource *srv_res[4] = {};
        UINT srv_next = 0;
        UINT g_luma[2] = {}, g_down[2][kMaxLevels + 1] = {}, g_match[2][kMaxLevels + 1] = {};
        UINT g_smooth = 0, g_out = 0, g_view[kViewTables] = {};
        ID3D12Resource *view_res[kViewTables] = {};
        UINT view_next = 0;
        bool view_fmt_ok = false; DXGI_FORMAT view_fmt = DXGI_FORMAT_UNKNOWN; bool view_fmt_known = false;
        int view = 0;   // MVecEstView
        keys k;
        ID3D12Resource *mn[2][kMaxLevels + 1] = {};   // LR188: window means, per pyramid and level
        ID3D12Resource *cutf = nullptr;               // LR188: 1x1 scene-cut result
        ID3D12Resource *crb = nullptr;                // its readback ring (4 x 256 bytes)
        UINT g_mean[2][kMaxLevels + 1] = {}, g_cut = 0;
        bool cut_rec[4] = {};                         // ring slot holds a result
        bool ts_rec[4] = {};                          // ring slot holds a timestamp pair (LR188)
        unsigned long long cuts_win = 0, cuts_all = 0, cut_lines = 0;
        // LR201: MVecEstCutJump state + MVecEstCheck
        bool cut_st_ok = false;                       // cutf texel (1,0) holds a valid running level
        unsigned long long held_win = 0, held_all = 0;
        ID3D12Resource *errm = nullptr;               // the self-check per level-1 block
        ID3D12Resource *errs = nullptr;               // 1x1 summary
        ID3D12Resource *erb = nullptr;                // its readback ring (4 x 512 bytes)
        UINT g_errp[2] = {}, g_esum = 0;
        bool err_rec[4] = {};
        ID3D12Resource *vfx = nullptr;                // LR211 (MVecEstFix): the repaired level-1 field
        UINT g_fix[2] = {};
        double chk_e = 0.0, chk_m = 0.0, chk_b = 0.0; unsigned chk_n = 0;
        double resid_sum = 0.0; unsigned resid_n = 0;
        unsigned parity = 0;
        bool primed = false;      // the other pyramid holds a usable previous frame
        bool have_field = false;  // the last record() produced a real field (view can draw)
        bool gm_ok = false;       // LR191: gm holds last frame's camera motion
        mgpu::flow_ref::plan_t pl;   // LR191: scale, levels, coarsest radius
        ID3D12Resource *gm = nullptr;   // LR191: 1x1 camera motion (coarsest-level px, n, valid)
        ID3D12Resource *bdep = nullptr; // LR193: level-1 block depth (x nearness, y purity)
        UINT g_bdep = 0;
        ID3D12Resource *dep_res[3] = {};   // LR193: depth SRVs in slots kDepthSlot+1..+3
        UINT dep_next = 0;
        bool dep_said = false, dep_bad_said = false;
        unsigned long long dep_frames = 0;
        UINT g_gm = 0;
        // GPU timing
        ID3D12QueryHeap *qh = nullptr;
        ID3D12Resource *qrb = nullptr;
        unsigned long long freq = 0, recs = 0;
        double ms_sum = 0.0, ms_max = 0.0; unsigned ms_n = 0;
        unsigned long long frames_win = 0, t_win = 0, frames_all = 0;
    };
    ctx g;
    // Descriptor layout (LR193): [input SRVs 0..3][null depth 4][depth SRVs 5..7][UAV groups from kUavBase]
    constexpr UINT kInputSlots = 4;
    constexpr UINT kDepthSlot = 4;
    constexpr UINT kUavBase = 8;

    template <class T> void rel(T *&p, bool keep) { if (p != nullptr) { if (!keep) p->Release(); p = nullptr; } }

    void say(bool warn, const char *fmt, ...)
    {
        char line[700];
        int n = snprintf(line, sizeof line, "[MGPU][OF1] ");
        va_list ap; va_start(ap, fmt);
        vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
        va_end(ap);
        if (warn) mgpu::diag::warn(line); else mgpu::diag::info(line);
    }

    keys read_keys()
    {
        keys k;
        // mgpu.ini beside this module.
        HMODULE h = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&read_keys), &h))
            return k;
        wchar_t p[MAX_PATH * 2] = {};
        const DWORD n = GetModuleFileNameW(h, p, MAX_PATH * 2);
        if (n == 0 || n >= MAX_PATH * 2) return k;
        wchar_t *s = wcsrchr(p, L'\\');
        if (s == nullptr) return k;
        wcscpy_s(s + 1, (size_t)(MAX_PATH * 2 - (s + 1 - p)), L"mgpu.ini");
        {   // LR201: 2 = the self-check heat map (turns MVecEstCheck on)
            const int vw = (int)GetPrivateProfileIntW(L"MGPU", L"MVecEstView", 0, p);
            k.view = (vw == 1 || vw == 2) ? vw : 0;
        }
        k.check = GetPrivateProfileIntW(L"MGPU", L"MVecEstCheck", 0, p) != 0 || k.view == 2;
        k.zero_mean = GetPrivateProfileIntW(L"MGPU", L"MVecEstZeroMean", 1, p) != 0;
        k.new_conf = GetPrivateProfileIntW(L"MGPU", L"MVecEstConf", 1, p) != 0;
        k.reach = std::clamp((int)GetPrivateProfileIntW(L"MGPU", L"MVecEstReach", 20, p), 5, 50);
        {
            const int sc = (int)GetPrivateProfileIntW(L"MGPU", L"MVecEstScale", 0, p);
            k.scale = (sc == 2 || sc == 4 || sc == 8) ? sc : 0;
        }
        k.global = GetPrivateProfileIntW(L"MGPU", L"MVecEstGlobal", 1, p) != 0;
        {
            const int sm = (int)GetPrivateProfileIntW(L"MGPU", L"MVecEstSmooth", 2, p);
            k.smooth = std::clamp(sm, 0, 20);
        }
        k.fill = GetPrivateProfileIntW(L"MGPU", L"MVecEstFill", 1, p) != 0;
        k.depth = GetPrivateProfileIntW(L"MGPU", L"MVecEstDepth", 1, p) != 0;
        k.temporal = std::clamp((int)GetPrivateProfileIntW(L"MGPU", L"MVecEstTemporal", 20, p), 0, 25);
        k.cut_global = GetPrivateProfileIntW(L"MGPU", L"MVecEstCutGlobal", 1, p) != 0;
        k.anchor = std::clamp((int)GetPrivateProfileIntW(L"MGPU", L"MVecEstAnchor", 20, p), 0, 50);
        k.pyramid = GetPrivateProfileIntW(L"MGPU", L"MVecEstPyramid", 1, p) != 0;
        k.fix = GetPrivateProfileIntW(L"MGPU", L"MVecEstFix", 0, p) != 0;   // LR211
        if (k.fix) k.check = true;   // LR211: the self-check's log line shows what the repair achieved
        wchar_t v[32] = {};
        GetPrivateProfileStringW(L"MGPU", L"MVecEstCut", L"", v, 32, p);
        if (v[0] != L'\0')
        {
            const double d = _wtof(v);
            if (d >= 0.0 && d <= 3.0) k.cut = (float)d;
        }
        v[0] = L'\0';
        GetPrivateProfileStringW(L"MGPU", L"MVecEstCutJump", L"", v, 32, p);   // LR201
        if (v[0] != L'\0')
        {
            const double d = _wtof(v);
            if (d >= 0.0 && d <= 1.0) k.cut_jump = (float)d;
        }
        v[0] = L'\0';
        GetPrivateProfileStringW(L"MGPU", L"MVecEstFixCut", L"", v, 32, p);   // LR214
        if (v[0] != L'\0')
        {
            const double d = _wtof(v);
            if (d >= 0.0 && d <= 3.0) k.fix_cut = (float)d;
        }
        return k;
    }

    HRESULT make_tex(UINT w, UINT h, DXGI_FORMAT f, ID3D12Resource **out)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = f; d.SampleDesc.Count = 1;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              nullptr, IID_PPV_ARGS(out));
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(UINT i)
    {
        D3D12_CPU_DESCRIPTOR_HANDLE h = g.heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)i * g.inc;
        return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_at(UINT i)
    {
        D3D12_GPU_DESCRIPTOR_HANDLE h = g.heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += (UINT64)i * g.inc;
        return h;
    }

    void uav_at(UINT slot, ID3D12Resource *r, DXGI_FORMAT nullfmt)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        u.Format = (r != nullptr) ? r->GetDesc().Format : nullfmt;
        g.dev->CreateUnorderedAccessView(r, nullptr, &u, cpu_at(slot));
    }

    // A dispatch table of 6 UAVs; unused entries are null descriptors.
    UINT group(UINT &next, ID3D12Resource *a, ID3D12Resource *b, ID3D12Resource *c, ID3D12Resource *d,
               ID3D12Resource *e = nullptr, ID3D12Resource *f = nullptr, ID3D12Resource *h = nullptr)
    {
        const UINT base = next;
        uav_at(base + 0, a, DXGI_FORMAT_R32_FLOAT);
        uav_at(base + 1, b, DXGI_FORMAT_R32_FLOAT);
        uav_at(base + 2, c, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 3, d, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 4, e, DXGI_FORMAT_R32_FLOAT);
        uav_at(base + 5, f, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 6, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
        next += kGroupDesc;
        return base;
    }

    void release_all(bool keep)
    {
        for (int p = 0; p < 2; ++p) for (int k = 0; k <= kMaxLevels; ++k) rel(g.lum[p][k], keep);
        for (int p = 0; p < 2; ++p) for (int k = 0; k <= kMaxLevels; ++k) rel(g.mn[p][k], keep);
        for (int k = 0; k <= kMaxLevels; ++k) rel(g.vec[k], keep);
        rel(g.vsm, keep);
        rel(g.cutf, keep);
        rel(g.gm, keep);
        rel(g.bdep, keep);
        rel(g.crb, keep);
        rel(g.errm, keep); rel(g.errs, keep); rel(g.erb, keep);   // LR201
        rel(g.vfx, keep);   // LR211
        for (int k = 0; k < K_N; ++k) rel(g.pso[k], keep);
        rel(g.rs, keep);
        rel(g.heap, keep);
        rel(g.qh, keep);
        rel(g.qrb, keep);
        g = ctx{};
    }

    // ---- background build (LR188) ----
    // Runs on its own thread: D3DCompile is CPU only, and ID3D12Device object
    // creation is free-threaded. Touches nothing but gp, which the render
    // thread reads only after the thread has ended.
    DWORD WINAPI prep_main(LPVOID)
    {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG t1 = t0;                     // SHC (LR220): shaders ready, pipelines next
        mgpu::shcache::counts cc;
        ID3D12Device *dev = gp.dev;
        pfn_d3dcompile_t compile = mgpu::d3dcompile();
        if (compile == nullptr) { snprintf(gp.err, sizeof gp.err, "no D3DCompile"); return 0; }
        ID3DBlob *cs[K_N] = {};
        bool ok = true;
        // SHC (LR220): fresh = compile it again although the cache had it (the driver refused that one).
        auto make_cs = [&](int k, bool fresh) -> bool
        {
            if (cs[k] != nullptr) { cs[k]->Release(); cs[k] = nullptr; }
            char kv[4]; snprintf(kv, sizeof kv, "%d", k + 1);
            const D3D_SHADER_MACRO defs[2] = { { "KERNEL", kv }, { nullptr, nullptr } };
            ID3DBlob *err = nullptr;
            const HRESULT hr = mgpu::shcache::compile(compile, kHLSL, sizeof kHLSL - 1, "flow_est", defs, nullptr, 0ull, "main",
                                                      "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, &cs[k], &err, cc, fresh);
            const bool made = SUCCEEDED(hr) && cs[k] != nullptr;
            if (!made)
            {
                snprintf(gp.err, sizeof gp.err, "shader %d failed to compile (0x%08X): %.480s", k + 1, (unsigned)hr,
                         err != nullptr ? (const char *)err->GetBufferPointer() : "");
            }
            if (err != nullptr) err->Release();
            return made;
        };
        bool cached[K_N] = {};
        for (int k = 0; k < K_N && ok; ++k)
        {
            const unsigned before = cc.loaded;
            ok = make_cs(k, false);
            cached[k] = cc.loaded != before;
        }
        HRESULT hr = ok ? S_OK : E_FAIL;
        t1 = GetTickCount64();
        if (ok)
        {
            // Root signature: t0 table, u0..u6 table (LR194: 7), 12 constants (b0), t1 table (LR193 depth).
            D3D12_DESCRIPTOR_RANGE r0{}, r1{}, r3{};
            r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1;
            r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r1.NumDescriptors = kGroupDesc;
            r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r3.NumDescriptors = 1; r3.BaseShaderRegister = 1;
            D3D12_ROOT_PARAMETER rp[4] = {};
            rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            rp[0].DescriptorTable.NumDescriptorRanges = 1; rp[0].DescriptorTable.pDescriptorRanges = &r0;
            rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            rp[1].DescriptorTable.NumDescriptorRanges = 1; rp[1].DescriptorTable.pDescriptorRanges = &r1;
            rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            rp[2].Constants.ShaderRegister = 0; rp[2].Constants.Num32BitValues = 12;
            rp[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            rp[3].DescriptorTable.NumDescriptorRanges = 1; rp[3].DescriptorTable.pDescriptorRanges = &r3;
            D3D12_ROOT_SIGNATURE_DESC rsd{}; rsd.NumParameters = 4; rsd.pParameters = rp;
            ID3DBlob *sig = nullptr, *err = nullptr;
            hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err);
            if (err != nullptr) err->Release();
            if (SUCCEEDED(hr))
            {
                hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&gp.rs));
                sig->Release();
            }
            for (int k = 0; k < K_N && SUCCEEDED(hr); ++k)
            {
                D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
                pd.pRootSignature = gp.rs;
                pd.CS.pShaderBytecode = cs[k]->GetBufferPointer();
                pd.CS.BytecodeLength = cs[k]->GetBufferSize();
                hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&gp.pso[k]));
                if (FAILED(hr) && cached[k] && make_cs(k, true))   // SHC: not the cached one, then - a new one, once
                {
                    ++cc.refused;
                    pd.CS.pShaderBytecode = cs[k]->GetBufferPointer();
                    pd.CS.BytecodeLength = cs[k]->GetBufferSize();
                    hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&gp.pso[k]));
                }
            }
            if (FAILED(hr)) snprintf(gp.err, sizeof gp.err, "pipeline setup failed (0x%08X)", (unsigned)hr);
        }
        for (int k = 0; k < K_N; ++k) if (cs[k] != nullptr) cs[k]->Release();
        gp.ms = GetTickCount64() - t0;
        gp.ok = ok && SUCCEEDED(hr);
        if (gp.ok)
        {
            char l[300];
            snprintf(l, sizeof l, "[MGPU][SHC] motion estimator: %u shader(s) from the disk cache, %u compiled (%u stored, %u replaced after the driver "
                     "refused the stored one) in %llu ms, pipelines in %llu ms (ShaderCache=%d).", cc.loaded, cc.compiled, cc.stored, cc.refused, (unsigned long long)(t1 - t0),
                     (unsigned long long)(gp.ms - (t1 - t0)), mgpu::shcache::on() ? 1 : 0);
            mgpu::diag::info(l);
        }
        return 0;
    }

    void prep_drop(bool keep)
    {
        for (int k = 0; k < K_N; ++k) rel(gp.pso[k], keep);
        rel(gp.rs, keep);
        if (gp.dev != nullptr) gp.dev->Release();   // our own reference: always ours to drop
        gp = prep{};
    }

    // Wait for the thread (release, a device change). Never on a frame.
    void prep_join()
    {
        if (gp.th == nullptr) return;
        WaitForSingleObject(gp.th, INFINITE);
        CloseHandle(gp.th);
        gp.th = nullptr;
    }

    bool prep_start(ID3D12Device *dev)
    {
        if (gp.th != nullptr || gp.dev != nullptr) return true;
        gp.dev = dev; dev->AddRef();
        gp.th = CreateThread(nullptr, 0, &prep_main, nullptr, CREATE_SUSPENDED, nullptr);
        if (gp.th != nullptr)
        {
            // LR189: below the game's threads - it has seconds to finish, the
            // game's frames have milliseconds.
            SetThreadPriority(gp.th, THREAD_PRIORITY_LOWEST);
            ResumeThread(gp.th);
        }
        if (gp.th == nullptr)
        {
            say(true, "could not start the build thread (%lu) - MVec=estimated is off.", GetLastError());
            prep_drop(false);
            return false;
        }
        return true;
    }

    // 1 ready, 0 still building, -1 failed.
    int prep_poll()
    {
        if (gp.th == nullptr) return gp.ok ? 1 : -1;
        if (WaitForSingleObject(gp.th, 0) == WAIT_TIMEOUT) return 0;
        CloseHandle(gp.th);
        gp.th = nullptr;
        if (!gp.ok) say(true, "%s - MVec=estimated is off.", gp.err);
        return gp.ok ? 1 : -1;
    }

    bool build(ID3D12Device *dev, ID3D12Resource *mvec, unsigned long long freq)
    {
        g.dev = dev;
        g.mvec = mvec;
        g.freq = freq;
        g.failed = true;   // until proven otherwise
        const D3D12_RESOURCE_DESC md = mvec->GetDesc();
        g.w = (UINT)md.Width; g.h = md.Height;
        if (md.Format != DXGI_FORMAT_R32G32_FLOAT || (md.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0)
        {
            say(true, "the MVec texture cannot be written by a shader (format %d, flags 0x%X) - MVec=estimated is "
                      "off for this run.", (int)md.Format, (unsigned)md.Flags);
            return false;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
        if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o)) ||
            !o.TypedUAVLoadAdditionalFormats)
        {
            say(true, "the neural card has no typed UAV loads for R32G32B32A32_FLOAT - MVec=estimated is off.");
            return false;
        }
        const ULONGLONG t0 = GetTickCount64();
        // The pipelines built in the background move into the estimator.
        g.rs = gp.rs; gp.rs = nullptr;
        for (int k = 0; k < K_N; ++k) { g.pso[k] = gp.pso[k]; gp.pso[k] = nullptr; }
        HRESULT hr = S_OK;

        // Pyramid (LR191): the plan - level 1 at 1/2, 1/4 or 1/8 of the frame,
        // as many levels and as wide a coarsest search as reach MVecEstReach %
        // of the width per frame (flow_ref.hpp, shared with the tests).
        g.k = read_keys();
        g.view = g.k.view;
        g.pl = mgpu::flow_ref::plan((int)g.w, (int)g.h, g.k.reach, g.k.scale);
        g.L = g.pl.L;
        for (int k = 1; k <= g.L; ++k)
        {
            g.lw[k] = (UINT)g.pl.lw[k]; g.lh[k] = (UINT)g.pl.lh[k];
            g.bw[k] = (g.lw[k] + 3u) / 4u; g.bh[k] = (g.lh[k] + 3u) / 4u;
        }
        if (g.L < 2) { say(true, "the frame (%ux%u) is too small to estimate motion - off.", g.w, g.h); return false; }
        for (int p = 0; p < 2 && SUCCEEDED(hr); ++p)
            for (int k = 1; k <= g.L && SUCCEEDED(hr); ++k)
                hr = make_tex(g.lw[k], g.lh[k], DXGI_FORMAT_R32_FLOAT, &g.lum[p][k]);
        for (int k = 1; k <= g.L && SUCCEEDED(hr); ++k)
            hr = make_tex(g.bw[k], g.bh[k], DXGI_FORMAT_R32G32B32A32_FLOAT, &g.vec[k]);
        if (SUCCEEDED(hr)) hr = make_tex(g.bw[1], g.bh[1], DXGI_FORMAT_R32G32B32A32_FLOAT, &g.vsm);
        for (int p = 0; p < 2 && SUCCEEDED(hr); ++p)
            for (int k = 1; k <= g.L && SUCCEEDED(hr); ++k)
                hr = make_tex(g.lw[k], g.lh[k], DXGI_FORMAT_R32_FLOAT, &g.mn[p][k]);
        if (SUCCEEDED(hr)) hr = make_tex(2, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, &g.cutf);   // LR201: + texel (1,0) MVecEstCutJump state
        if (SUCCEEDED(hr) && g.k.check) hr = make_tex(g.bw[1], g.bh[1], DXGI_FORMAT_R32G32B32A32_FLOAT, &g.errm);
        if (SUCCEEDED(hr) && g.k.check) hr = make_tex(1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, &g.errs);
        if (SUCCEEDED(hr) && g.k.fix) hr = make_tex(g.bw[1], g.bh[1], DXGI_FORMAT_R32G32B32A32_FLOAT, &g.vfx);   // LR211
        if (SUCCEEDED(hr)) hr = make_tex(1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, &g.gm);
        if (SUCCEEDED(hr)) hr = make_tex(g.bw[1], g.bh[1], DXGI_FORMAT_R32G32B32A32_FLOAT, &g.bdep);
        if (SUCCEEDED(hr))
        {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC bd{};
            // LR201: 4 x 512 (was 4 x 256): a texture-to-buffer copy's offset must
            // be a multiple of D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT (512).
            bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 4 * 512; bd.Height = 1;
            bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
            bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                    nullptr, IID_PPV_ARGS(&g.crb))))
                g.crb = nullptr;   // no cut statistics in the log; the cut itself still works
            if (g.k.check && FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                                 nullptr, IID_PPV_ARGS(&g.erb))))
                g.erb = nullptr;   // LR201: no self-check numbers in the log; the heat map still works
        }

        // Descriptors: 8 SRV slots + groups (luma 2, down 2*(L-1), mean 2*L, match 2*L, gm, cut, smooth, out,
        // bdep (LR193), views).
        const UINT groups = 2u + 2u * (UINT)g.L + 2u * (UINT)g.L + 2u * (UINT)g.L + 1u + 1u + 1u + 1u + 1u + kViewTables
                            + 2u * 2u    // LR201: ERR per parity + ESUM
                            + 2u;        // LR211: FIX per parity
        if (SUCCEEDED(hr))
        {
            D3D12_DESCRIPTOR_HEAP_DESC hd{};
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            hd.NumDescriptors = kUavBase + groups * kGroupDesc;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.heap));
            g.inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        if (SUCCEEDED(hr) && freq != 0)
        {
            D3D12_QUERY_HEAP_DESC qd{}; qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 8;
            if (FAILED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&g.qh)))) g.qh = nullptr;
            if (g.qh != nullptr)
            {
                D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
                D3D12_RESOURCE_DESC bd{};
                bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 64; bd.Height = 1;
                bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
                bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        nullptr, IID_PPV_ARGS(&g.qrb))))
                { g.qh->Release(); g.qh = nullptr; }
            }
        }
        if (FAILED(hr)) { say(true, "resource setup failed (0x%08X) - MVec=estimated is off.", (unsigned)hr); return false; }

        UINT next = kUavBase;
        for (int p = 0; p < 2; ++p)
        {
            g.g_luma[p] = group(next, g.lum[p][1], nullptr, nullptr, nullptr);
            for (int k = 1; k < g.L; ++k) g.g_down[p][k] = group(next, g.lum[p][k], g.lum[p][k + 1], nullptr, nullptr);
            for (int k = 1; k <= g.L; ++k) g.g_mean[p][k] = group(next, g.lum[p][k], g.mn[p][k], nullptr, nullptr);
            for (int k = 1; k <= g.L; ++k)
                g.g_match[p][k] = group(next, g.lum[p][k], g.lum[1 - p][k], (k < g.L) ? g.vec[k + 1] : nullptr, g.vec[k],
                                        g.mn[1 - p][k], g.gm, (k == 1) ? g.vsm : nullptr);
        }
        g.g_gm = group(next, nullptr, nullptr, nullptr, g.vec[g.L], nullptr, g.gm);   // LR191: kernel 9
        g.g_cut = group(next, nullptr, nullptr, nullptr, g.vec[1], nullptr, g.cutf);
        g.g_smooth = group(next, g.vec[1], g.vsm, g.bdep, g.cutf, nullptr, g.gm);   // LR193: + block depth, camera motion; LR194: + cut
        g.g_bdep = group(next, nullptr, nullptr, g.bdep, nullptr);                  // LR193: kernel 10
        if (g.k.check)
        {   // LR201: kernel 11 per parity (this frame's pyramid vs the other), kernel 12
            for (int p = 0; p < 2; ++p)
                g.g_errp[p] = group(next, g.lum[p][1], g.lum[1 - p][1], g.vsm, g.errm, nullptr, g.vec[1]);
            g.g_esum = group(next, nullptr, nullptr, nullptr, g.errm, nullptr, g.errs);
        }
        if (g.k.fix)
        {   // LR211: kernel 13 per parity - this frame's level-1 luma vs the other's
            for (int p = 0; p < 2; ++p)
                g.g_fix[p] = group(next, g.lum[p][1], g.lum[1 - p][1], g.vsm, g.vfx, nullptr, g.gm, g.vec[1]);
        }
        {   // OUT: u1 is the R32G32_FLOAT MVec texture
            g.g_out = next;
            uav_at(next + 0, g.vsm, DXGI_FORMAT_R32G32B32A32_FLOAT);
            uav_at(next + 1, mvec, DXGI_FORMAT_R32G32_FLOAT);
            uav_at(next + 2, g.bdep, DXGI_FORMAT_R32G32B32A32_FLOAT);   // LR193
            uav_at(next + 3, g.gm, DXGI_FORMAT_R32G32B32A32_FLOAT);     // LR195: camera motion for MVecEstCutGlobal
            uav_at(next + 4, nullptr, DXGI_FORMAT_R32_FLOAT);
            uav_at(next + 5, g.cutf, DXGI_FORMAT_R32G32B32A32_FLOAT);
            uav_at(next + 6, nullptr, DXGI_FORMAT_R32G32B32A32_FLOAT);
            next += kGroupDesc;
        }
        for (UINT i = 0; i < kViewTables; ++i) { g.g_view[i] = next; next += kGroupDesc; }
        for (UINT i = 0; i < kUavBase; ++i)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Format = (i < kInputSlots) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R32_FLOAT;
            sv.Texture2D.MipLevels = 1;
            dev->CreateShaderResourceView(nullptr, &sv, cpu_at(i));
        }

        g.failed = false;
        g.built = true;
        say(false, "estimated motion ready on the neural card: %ux%u, working at 1/%d (%ux%u, %ux%u blocks of 4x4), "
                   "%d pyramid levels, coarsest search +-%d - reach +-%d pixels per frame (%d%% of the width; "
                   "MVecEstReach=%d), camera motion (MVecEstGlobal) %s, look-alike preference (MVecEstSmooth) %d%%, unsure blocks "
                   "filled from their neighbours (MVecEstFill) %s, depth-guided edges (MVecEstDepth) %s, last-frame motion (MVecEstTemporal) %d%%, coarse levels (MVecEstPyramid) %s, "
                   "on a scene cut (MVecEstCutGlobal) %s, camera-turn anchor (MVecEstAnchor) %d%%%s; shaders built in the background in %llu ms, "
                   "resources in %llu ms. MVecEstZeroMean=%d MVecEstConf=%d MVecEstCut=%.2f%s, MVecEstCutJump %.2f%s, "
                   "self-check (MVecEstCheck) %s, per-area repair (MVecEstFix) %s. Debug view (MVecEstView): %s.",
            g.w, g.h, g.pl.s, g.lw[1], g.lh[1], g.bw[1], g.bh[1], g.L, g.pl.rc, g.pl.reach,
            (int)(100ll * g.pl.reach / (long long)g.w), g.k.reach, g.k.global ? "on" : "off", g.k.smooth,
            g.k.fill ? "on" : "off", g.k.depth ? "on when the game's depth reaches the neural card" : "off",
            g.k.temporal, g.k.pyramid ? "binomial [1 3 3 1]" : "2x2 average",
            (g.k.cut_global && g.k.global) ? "camera motion" : "zero vectors", g.k.anchor,
            (g.k.anchor > 0 && !g.k.global) ? " (needs MVecEstGlobal=1)" : "", gp.ms,
            (unsigned long long)(GetTickCount64() - t0), g.k.zero_mean ? 1 : 0, g.k.new_conf ? 1 : 0, g.k.cut,
            g.k.cut > 0.0f ? "" : " (off)", g.k.cut_jump, g.k.cut_jump > 0.0f ? "" : " (off)",
            g.k.check ? (g.erb != nullptr ? "on" : "on (no log numbers: readback not made)") : "off",
            g.k.fix ? "ON (badly-off blocks re-tested per area; whole-frame scene cuts as usual, MVecEstFixCut can raise their threshold)" : "off",
            g.view == 2 ? "self-check heat map (green explained, yellow half, red not; scene cuts dark red)"
                        : (g.view ? "ON (scene cuts paint dark red)" : "off"));
        return true;
    }

    UINT srv_for(ID3D12Resource *r, DXGI_FORMAT fmt)
    {
        for (UINT i = 0; i < kInputSlots; ++i) if (g.srv_res[i] == r) return i;
        const UINT i = g.srv_next % kInputSlots;   // 2 inputs per stream in practice; 4 slots
        ++g.srv_next;
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Format = fmt;
        sv.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(r, &sv, cpu_at(i));
        g.srv_res[i] = r;
        return i;
    }

    // LR193: the SRV format that reads a depth resource as one float (0 = cannot).
    DXGI_FORMAT depth_srv_format(DXGI_FORMAT f)
    {
        switch (f)
        {
        case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM:
            return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R16_FLOAT:
            return DXGI_FORMAT_R16_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default:
            return DXGI_FORMAT_UNKNOWN;
        }
    }

    // LR193: the descriptor slot holding an SRV of the depth (kDepthSlot = none).
    UINT depth_for(ID3D12Resource *r)
    {
        if (r == nullptr) return kDepthSlot;
        for (UINT i = 0; i < 3; ++i) if (g.dep_res[i] == r) return kDepthSlot + 1 + i;
        const DXGI_FORMAT f = depth_srv_format(r->GetDesc().Format);
        if (f == DXGI_FORMAT_UNKNOWN) return kDepthSlot;
        const UINT i = g.dep_next % 3u;   // 2 depth textures per stream in practice
        ++g.dep_next;
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Format = f;
        sv.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(r, &sv, cpu_at(kDepthSlot + 1 + i));
        g.dep_res[i] = r;
        return kDepthSlot + 1 + i;
    }

    void uav_barrier(ID3D12GraphicsCommandList *cl)
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.UAV.pResource = nullptr;
        cl->ResourceBarrier(1, &b);
    }

    void transition(ID3D12GraphicsCommandList *cl, ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
    {
        if (a == b) return;
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition.pResource = r;
        t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        t.Transition.StateBefore = a;
        t.Transition.StateAfter = b;
        cl->ResourceBarrier(1, &t);
    }

    void dispatch(ID3D12GraphicsCommandList *cl, int k, UINT uav_group, const UINT c[12], UINT tx, UINT ty)
    {
        cl->SetPipelineState(g.pso[k]);
        cl->SetComputeRootDescriptorTable(1, gpu_at(uav_group));
        cl->SetComputeRoot32BitConstants(2, 12, c, 0);
        cl->Dispatch((tx + 7u) / 8u, (ty + 7u) / 8u, 1);
    }

    void read_timing()
    {
        if (g.qh == nullptr || g.qrb == nullptr || g.freq == 0 || g.recs < 4) return;
        // Three records ago. This list has not been submitted yet and the
        // bridge keeps at most two frames in flight, so that one has ended;
        // the sanity checks below drop a pair that does not look finished.
        const UINT slot = (UINT)((g.recs - 3) & 3u);
        if (!g.ts_rec[slot]) return;
        g.ts_rec[slot] = false;
        unsigned long long *p = nullptr;
        D3D12_RANGE rr{ slot * 16u, slot * 16u + 16u };
        if (FAILED(g.qrb->Map(0, &rr, reinterpret_cast<void **>(&p))) || p == nullptr) return;
        const unsigned long long a = p[slot * 2], b = p[slot * 2 + 1];
        D3D12_RANGE none{ 0, 0 };
        g.qrb->Unmap(0, &none);
        if (a != 0 && b > a)
        {
            const double ms = (double)(b - a) * 1000.0 / (double)g.freq;
            if (ms < 1000.0) { g.ms_sum += ms; ++g.ms_n; if (ms > g.ms_max) g.ms_max = ms; }
        }
    }

    // The scene-cut result three records ago (same reasoning as read_timing).
    void read_cuts()
    {
        if (g.crb == nullptr || g.recs < 4) return;
        const UINT slot = (UINT)((g.recs - 3) & 3u);
        if (!g.cut_rec[slot]) return;
        g.cut_rec[slot] = false;
        float *p = nullptr;
        D3D12_RANGE rr{ slot * 512u, slot * 512u + 32u };   // LR201: 512 stride, + texel (1,0)
        if (FAILED(g.crb->Map(0, &rr, reinterpret_cast<void **>(&p))) || p == nullptr) return;
        const float cut = p[slot * 128 + 0], resid = p[slot * 128 + 1], conf = p[slot * 128 + 2], detail = p[slot * 128 + 3];
        const float held = p[slot * 128 + 6];   // LR201: MVecEstCutJump held a cut back
        D3D12_RANGE none{ 0, 0 };
        g.crb->Unmap(0, &none);
        if (!(resid >= 0.0f && resid <= 3.0f)) return;   // not a finished result
        g.resid_sum += resid; ++g.resid_n;
        if (held > 0.5f) { ++g.held_win; ++g.held_all; }
        if (cut > 0.5f)
        {
            ++g.cuts_win; ++g.cuts_all;
            if (g.cut_lines < 20)
            {
                ++g.cut_lines;
                say(false, "scene cut detected near frame %llu: %.0f%% of the picture's detail could not be explained "
                           "by any motion in reach (limit MVecEstCut=%.2f), confidence %.2f, detail in %.0f%% of blocks - "
                           "zero vectors for that frame.%s", g.frames_all, 100.0 * resid, g.k.cut, conf, 100.0 * detail,
                    g.cut_lines == 20 ? " (No more of these lines; the 30-second summary keeps counting.)" : "");
            }
        }
    }

    // LR201: the self-check summary three records ago.
    void read_check()
    {
        if (g.erb == nullptr || g.recs < 4) return;
        const UINT slot = (UINT)((g.recs - 3) & 3u);
        if (!g.err_rec[slot]) return;
        g.err_rec[slot] = false;
        float *p = nullptr;
        D3D12_RANGE rr{ slot * 512u, slot * 512u + 16u };
        if (FAILED(g.erb->Map(0, &rr, reinterpret_cast<void **>(&p))) || p == nullptr) return;
        const float e = p[slot * 128 + 0], b = p[slot * 128 + 1], m = p[slot * 128 + 2], n = p[slot * 128 + 3];
        D3D12_RANGE none{ 0, 0 };
        g.erb->Unmap(0, &none);
        if (!(n >= 1.0f) || !(e >= 0.0f && e <= 2.0f)) return;   // nothing judged (a cut, a flat picture)
        g.chk_e += e; g.chk_b += b; g.chk_m += m; ++g.chk_n;
    }

    void periodic()
    {
        const unsigned long long now = GetTickCount64();
        if (g.t_win == 0) { g.t_win = now; return; }
        if (now - g.t_win < 30000ull) return;
        char cuts[520] = "";
        if (g.resid_n > 0)
        {
            int at = snprintf(cuts, sizeof cuts, "; unexplained detail %.0f%% average; scene cuts %llu (%llu in all)",
                              100.0 * g.resid_sum / g.resid_n, g.cuts_win, g.cuts_all);
            if (g.k.cut_jump > 0.0f && at > 0 && at < (int)sizeof cuts)   // LR201
                at += snprintf(cuts + at, sizeof cuts - at, ", near-limit cuts held back (MVecEstCutJump) %llu (%llu in all)",
                               g.held_win, g.held_all);
            if (g.chk_n > 0 && at > 0 && at < (int)sizeof cuts)            // LR201
                snprintf(cuts + at, sizeof cuts - at, "; self-check (MVecEstCheck): the motion sent on leaves %.0f%% of the "
                         "detail unexplained (best matches alone %.0f%%), %.0f%% of blocks badly off (over half)",
                         100.0 * g.chk_e / g.chk_n, 100.0 * g.chk_m / g.chk_n, 100.0 * g.chk_b / g.chk_n);
        }
        if (g.ms_n > 0)
            say(false, "estimated motion: %llu frames in the last %llu s (%llu in all); estimator GPU time %.2f ms "
                       "average, %.2f ms worst%s.", g.frames_win, (now - g.t_win) / 1000ull, g.frames_all,
                g.ms_sum / g.ms_n, g.ms_max, cuts);
        else
            say(false, "estimated motion: %llu frames in the last %llu s (%llu in all); no GPU timing%s.",
                g.frames_win, (now - g.t_win) / 1000ull, g.frames_all, cuts);
        g.t_win = now; g.frames_win = 0; g.ms_sum = 0.0; g.ms_max = 0.0; g.ms_n = 0;
        g.cuts_win = 0; g.resid_sum = 0.0; g.resid_n = 0;
        g.held_win = 0; g.chk_e = 0.0; g.chk_m = 0.0; g.chk_b = 0.0; g.chk_n = 0;   // LR201
    }
}

void prepare(ID3D12Device *dev)
{
    if (dev == nullptr || g.built || g.failed) return;
    prep_start(dev);
}

int record(ID3D12Device *dev, ID3D12GraphicsCommandList *cl, ID3D12Resource *tex_in, DXGI_FORMAT in_fmt,
           unsigned tf, ID3D12Resource *mvec, D3D12_RESOURCE_STATES mvec_before, unsigned long long ts_freq,
           ID3D12Resource *depth, bool depth_inverted)
{
    if (dev == nullptr || cl == nullptr || tex_in == nullptr || mvec == nullptr) return -1;
    if (g.built && (g.dev != dev || g.mvec != mvec))
        release_all(true);   // a new stream without a release first (should not happen): forget, never free in-flight objects
    if (g.failed) return -1;
    if (!g.built)
    {
        if (gp.dev != nullptr && gp.dev != dev)
        {   // built for another device (should not happen): wait it out and start again
            prep_join();
            prep_drop(true);
        }
        if (gp.dev == nullptr && gp.th == nullptr && !prep_start(dev)) { g.failed = true; return -1; }
        const int st = prep_poll();
        if (st == 0) return 0;   // still building in the background - MVec stays unbound
        if (st < 0) { g.failed = true; prep_drop(false); return -1; }
        const bool ok = build(dev, mvec, ts_freq);
        prep_drop(false);        // the pipelines moved into g (or failed with g, which releases them)
        if (!ok) return -1;
    }

    read_timing();
    read_cuts();
    read_check();   // LR201
    const UINT slot = (UINT)(g.recs & 3u);
    if (g.qh != nullptr) cl->EndQuery(g.qh, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u);

    ID3D12DescriptorHeap *hs[1] = { g.heap };
    cl->SetDescriptorHeaps(1, hs);
    cl->SetComputeRootSignature(g.rs);
    const UINT si = srv_for(tex_in, in_fmt);
    cl->SetComputeRootDescriptorTable(0, gpu_at(si));
    // LR193: the game's depth (this frame's), when it reached the neural card.
    UINT dslot = kDepthSlot;
    if (g.k.depth && depth != nullptr)
    {
        dslot = depth_for(depth);
        if (dslot == kDepthSlot && !g.dep_bad_said)
        {
            g.dep_bad_said = true;
            say(true, "the game's depth is in a format the estimator cannot read (%d) - depth-guided edges are off.",
                (int)depth->GetDesc().Format);
        }
    }
    cl->SetComputeRootDescriptorTable(3, gpu_at(dslot));
    const bool dep_on = dslot != kDepthSlot;
    UINT dep_dims = 0; float dep_rx = 1.0f, dep_ry = 1.0f;
    if (dep_on)
    {
        const D3D12_RESOURCE_DESC dd = depth->GetDesc();
        dep_dims = ((UINT)dd.Width << 16) | (UINT)(dd.Height & 0xFFFFu);
        dep_rx = (float)dd.Width / (float)g.w; dep_ry = (float)dd.Height / (float)g.h;
        ++g.dep_frames;
        if (!g.dep_said)
        {
            g.dep_said = true;
            say(false, "the game's depth (%llux%u, %s) now guides the fill and the motion edges (MVecEstDepth=1).",
                (unsigned long long)dd.Width, dd.Height, depth_inverted ? "reversed-Z" : "standard");
        }
    }
    const UINT dflags = (dep_on ? 2u : 0u) | (depth_inverted ? 4u : 0u);
    const D3D12_RESOURCE_DESC id = tex_in->GetDesc();
    const unsigned p = g.parity;

    // 1 LUMA (level 1 of the current pyramid)
    {
        UINT c[12] = { g.lw[1], g.lh[1], (UINT)id.Width, id.Height, tf, (UINT)g.pl.s, 0, 0, 0, 0, 0, 0 };
        dispatch(cl, K_LUMA, g.g_luma[p], c, g.lw[1], g.lh[1]);
        uav_barrier(cl);
    }
    // 2 DOWN
    for (int k = 1; k < g.L; ++k)
    {
        UINT c[12] = { g.lw[k + 1], g.lh[k + 1], g.lw[k], g.lh[k], g.k.pyramid ? 1u : 0u, 0, 0, 0, 0, 0, 0, 0 };
        dispatch(cl, K_DOWN, g.g_down[p][k], c, g.lw[k + 1], g.lh[k + 1]);
        uav_barrier(cl);
    }
    // 2b MEAN (LR188): this frame's window means, read as "previous" by the next frame
    if (g.k.zero_mean)
    {
        for (int k = 1; k <= g.L; ++k)
        {
            UINT c[12] = { g.lw[k], g.lh[k], 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
            dispatch(cl, K_MEAN, g.g_mean[p][k], c, g.lw[k], g.lh[k]);
        }
        uav_barrier(cl);
    }
    const bool match = g.primed;
    if (match)
    {
        // 3 MATCH, coarsest first
        for (int k = g.L; k >= 1; --k)
        {
            const bool coarse = (k < g.L), finest = (k == 1);
            const UINT radius = coarse ? (finest ? 1u : 2u) : (UINT)g.pl.rc;
            UINT flags = (coarse ? 1u : 0u) | (finest ? 2u : 0u) | (g.k.zero_mean ? 4u : 0u) | (g.k.new_conf ? 8u : 0u);
            if (g.k.global && !coarse && g.gm_ok) flags |= 16u;   // last frame's camera motion
            if (g.k.global && coarse) flags |= 32u;               // this frame's (gm.w says if it is valid)
            if (finest && g.k.temporal > 0 && g.have_field) flags |= 64u;   // LR194: last frame's final field (vsm)
            if (g.k.global && coarse && g.k.anchor > 0) flags |= 128u;     // LR197: MVecEstAnchor (with flag 32)
            UINT c[12] = { g.lw[k], g.lh[k], g.bw[k], g.bh[k],
                           coarse ? g.bw[k + 1] : 1u, coarse ? g.bh[k + 1] : 1u, radius, flags, 0, 0, 0, 0 };
            const float gmul = (float)(1u << (g.L - k));   // coarsest-level px -> this level's px
            memcpy(&c[8], &gmul, sizeof gmul);
            const float smf = (float)g.k.smooth / 100.0f;   // LR192: f0.y, MVecEstSmooth
            memcpy(&c[9], &smf, sizeof smf);
            const float tmf = (float)g.k.temporal / 100.0f;  // LR194: f0.z, MVecEstTemporal
            memcpy(&c[10], &tmf, sizeof tmf);
            const float anf = (float)g.k.anchor / 100.0f;   // LR197: f0.w, MVecEstAnchor
            memcpy(&c[11], &anf, sizeof anf);
            dispatch(cl, K_MATCH, g.g_match[p][k], c, g.bw[k], g.bh[k]);
            uav_barrier(cl);
            if (k == g.L && g.k.global)
            {
                // 3a GM (LR191): this frame's camera motion, after the coarsest
                // level read last frame's from the same texture.
                UINT gc[12] = { 0, 0, g.bw[k], g.bh[k], 0, 0, 0, 0, 0, 0, 0, 0 };
                cl->SetPipelineState(g.pso[K_GM]);
                cl->SetComputeRootDescriptorTable(1, gpu_at(g.g_gm));
                cl->SetComputeRoot32BitConstants(2, 12, gc, 0);
                cl->Dispatch(1, 1, 1);
                uav_barrier(cl);
            }
        }
        // 3b CUT (LR188): skipped when MVecEstCut=0 (LR189); OUT and VIEW then
        // do not read its result (p1.y = 0).
        if (g.k.cut > 0.0f)
        {
            UINT c[12] = { 0, 0, g.bw[1], g.bh[1], g.cut_st_ok ? 1u : 0u, 0, 0, 0, 0, 0, 0, 0 };
            // LR214: MVecEstFixCut can raise the whole-frame cut threshold while MVecEstFix is on (same rule as flow_ref.hpp)
            const float cut_thr = (g.k.fix && g.k.fix_cut > g.k.cut) ? g.k.fix_cut : g.k.cut;
            memcpy(&c[8], &cut_thr, sizeof cut_thr);
            memcpy(&c[9], &g.k.cut_jump, sizeof g.k.cut_jump);   // LR201: f0.y MVecEstCutJump
            g.cut_st_ok = true;                                  // texel (1,0) is written from here on
            cl->SetPipelineState(g.pso[K_CUT]);
            cl->SetComputeRootDescriptorTable(1, gpu_at(g.g_cut));
            cl->SetComputeRoot32BitConstants(2, 12, c, 0);
            cl->Dispatch(1, 1, 1);
        }
        const float scale1 = (float)g.w / (float)g.lw[1];
        // 3c BDEP (LR193): the depth of each level-1 block, for SMOOTH's fill and OUT
        if (dep_on)
        {
            UINT c[12] = { 0, 0, g.bw[1], g.bh[1], 0, 0, dflags, dep_dims, 0, 0, 0, 0 };
            memcpy(&c[8], &scale1, sizeof scale1);
            memcpy(&c[9], &dep_rx, sizeof dep_rx);
            memcpy(&c[10], &dep_ry, sizeof dep_ry);
            dispatch(cl, K_BDEP, g.g_bdep, c, g.bw[1], g.bh[1]);
        }
        // 4 SMOOTH (does not touch the cut result; one barrier covers both)
        uav_barrier(cl);
        UINT c[12] = { 0, 0, g.bw[1], g.bh[1], 0, 0,
                       (g.k.fill ? 1u : 0u) | dflags | (g.k.global ? 8u : 0u) | (g.k.cut > 0.0f ? 16u : 0u), dep_dims, 0, 0, 0, 0 };
        const float gmul = (float)(1u << (g.L - 1));   // coarsest-level px -> level-1 px
        memcpy(&c[8], &scale1, sizeof scale1);
        memcpy(&c[9], &dep_rx, sizeof dep_rx);
        memcpy(&c[10], &dep_ry, sizeof dep_ry);
        memcpy(&c[11], &gmul, sizeof gmul);
        dispatch(cl, K_SMOOTH, g.g_smooth, c, g.bw[1], g.bh[1]);
        uav_barrier(cl);
        // 4a FIX (LR211, MVecEstFix): re-test the blocks the final field leaves badly
        // off against the camera motion, the neighbours' median and the matcher's own
        // vector; keep a clearly better one. A block nothing explains gets the camera
        // motion - the scene cut decided per area. Written to vfx, copied back over vsm
        // so OUT, the self-check and next frame's MVecEstTemporal all see the repair.
        if (g.k.fix && g.vfx != nullptr)
        {
            UINT fc[12] = { g.lw[1], g.lh[1], g.bw[1], g.bh[1], 0, 0,
                            (g.k.zero_mean ? 4u : 0u) | (g.k.global ? 8u : 0u), 0, 0, 0, 0, 0 };
            const float fbad = 0.5f, fnone = 1.0f, fkeep = 0.8f;
            memcpy(&fc[8], &fbad, sizeof fbad);
            memcpy(&fc[9], &fnone, sizeof fnone);
            memcpy(&fc[10], &fkeep, sizeof fkeep);
            memcpy(&fc[11], &gmul, sizeof gmul);
            dispatch(cl, K_FIX, g.g_fix[p], fc, g.bw[1], g.bh[1]);
            uav_barrier(cl);
            transition(cl, g.vfx, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(cl, g.vsm, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
            cl->CopyResource(g.vsm, g.vfx);
            transition(cl, g.vsm, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition(cl, g.vfx, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        // 4b ERR + ESUM (LR201, MVecEstCheck): how much of each block's detail
        // the final field leaves unexplained. Reads only; changes no vector.
        if (g.k.check && g.errm != nullptr)
        {
            UINT ec[12] = { g.lw[1], g.lh[1], g.bw[1], g.bh[1], 0, 0, 0, g.k.zero_mean ? 4u : 0u, 0, 0, 0, 0 };
            dispatch(cl, K_ERR, g.g_errp[p], ec, g.bw[1], g.bh[1]);
            uav_barrier(cl);
            UINT sc[12] = { 0, 0, g.bw[1], g.bh[1], 0, 0, 0, 0, 0, 0, 0, 0 };
            cl->SetPipelineState(g.pso[K_ESUM]);
            cl->SetComputeRootDescriptorTable(1, gpu_at(g.g_esum));
            cl->SetComputeRoot32BitConstants(2, 12, sc, 0);
            cl->Dispatch(1, 1, 1);
            uav_barrier(cl);
        }
    }
    // 5 OUT (zero vectors when there was no previous frame to match, or on a scene cut)
    transition(cl, mvec, mvec_before, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    {
        const float scale = (float)g.w / (float)g.lw[1];   // 2, or a hair less for odd sizes
        UINT c[12] = { g.w, g.h, g.bw[1], g.bh[1], match ? 0u : 1u, g.k.cut > 0.0f ? 1u : 0u,   // LR214: whole-frame cuts again with MVecEstFix (at MVecEstFixCut)
                       match ? (dflags | (g.k.cut_global && g.k.global ? 64u : 0u)) : 0u, dep_dims, 0, 0, 0, 0 };
        memcpy(&c[8], &scale, sizeof scale);
        const float gfull = (float)(1u << (g.L - 1)) * scale;   // LR195: coarsest-level px -> full px
        memcpy(&c[11], &gfull, sizeof gfull);
        memcpy(&c[9], &dep_rx, sizeof dep_rx);
        memcpy(&c[10], &dep_ry, sizeof dep_ry);
        dispatch(cl, K_OUT, g.g_out, c, g.w, g.h);
    }
    transition(cl, mvec, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // The cut result, for the log (read three frames later, like the timing).
    g.cut_rec[slot] = false;
    if (match && g.crb != nullptr && g.k.cut > 0.0f)
    {
        transition(cl, g.cutf, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = g.cutf; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        dst.pResource = g.crb; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = (UINT64)slot * 512u;   // LR201: 512 (the placement alignment)
        dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        dst.PlacedFootprint.Footprint.Width = 2; dst.PlacedFootprint.Footprint.Height = 1;   // LR201: + the cut-jump state
        dst.PlacedFootprint.Footprint.Depth = 1; dst.PlacedFootprint.Footprint.RowPitch = 256;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(cl, g.cutf, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.cut_rec[slot] = true;
    }
    // LR201: the self-check summary, read three frames later like the cut.
    g.err_rec[slot] = false;
    if (match && g.k.check && g.errs != nullptr && g.erb != nullptr)
    {
        transition(cl, g.errs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = g.errs; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
        dst.pResource = g.erb; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = (UINT64)slot * 512u;
        dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        dst.PlacedFootprint.Footprint.Width = 1; dst.PlacedFootprint.Footprint.Height = 1;
        dst.PlacedFootprint.Footprint.Depth = 1; dst.PlacedFootprint.Footprint.RowPitch = 256;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(cl, g.errs, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.err_rec[slot] = true;
    }

    if (g.qh != nullptr)
    {
        cl->EndQuery(g.qh, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u + 1u);
        cl->ResolveQueryData(g.qh, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u, 2, g.qrb, (UINT64)slot * 16u);
    }
    g.ts_rec[slot] = (g.qh != nullptr);
    ++g.recs;
    g.have_field = match;
    g.gm_ok = match && g.k.global;   // LR191: gm now holds this frame's camera motion
    g.parity ^= 1u;
    g.primed = true;
    ++g.frames_win; ++g.frames_all;
    periodic();
    return 1;
}

void draw_view(ID3D12GraphicsCommandList *cl, ID3D12Resource *dst)
{
    if (!g.built || g.view == 0 || !g.have_field || cl == nullptr || dst == nullptr) return;
    const D3D12_RESOURCE_DESC dd = dst->GetDesc();
    if ((UINT)dd.Width != g.w || dd.Height != g.h) return;
    if (!g.view_fmt_known || g.view_fmt != dd.Format)
    {
        g.view_fmt_known = true; g.view_fmt = dd.Format;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{}; fs.Format = dd.Format;
        g.view_fmt_ok = SUCCEEDED(g.dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs)) &&
                        (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
        if (!g.view_fmt_ok)
            say(true, "the debug view cannot read the output format %d on this card - no view.", (int)dd.Format);
    }
    if (!g.view_fmt_ok) return;
    // Four view tables, one per target, written once. LR188 audit: LR187 had
    // two and reused the older one for a third target, which could rewrite a
    // table a frame still in flight reads. A fifth target is not painted.
    UINT vi = kViewTables;
    for (UINT i = 0; i < kViewTables; ++i) if (g.view_res[i] == dst) vi = i;
    if (vi == kViewTables)
    {
        if (g.view_next >= kViewTables)
        {
            if (g.view_next++ == kViewTables) say(true, "the debug view saw more than %u output textures - "
                                                        "the new ones are not painted.", kViewTables);
            return;
        }
        vi = g.view_next++;
        const UINT base = g.g_view[vi];
        uav_at(base + 0, g.vsm, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 1, dst, dd.Format);
        uav_at(base + 2, g.errm, DXGI_FORMAT_R32G32B32A32_FLOAT);   // LR201: the self-check (null without it)
        uav_at(base + 3, nullptr, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 4, nullptr, DXGI_FORMAT_R32_FLOAT);
        uav_at(base + 5, g.cutf, DXGI_FORMAT_R32G32B32A32_FLOAT);
        uav_at(base + 6, nullptr, DXGI_FORMAT_R32G32B32A32_FLOAT);
        g.view_res[vi] = dst;
    }
    ID3D12DescriptorHeap *hs[1] = { g.heap };
    cl->SetDescriptorHeaps(1, hs);
    cl->SetComputeRootSignature(g.rs);
    cl->SetComputeRootDescriptorTable(0, gpu_at(0));
    cl->SetComputeRootDescriptorTable(3, gpu_at(kDepthSlot));   // LR193: unused by the view, set for completeness
    const float scale = (float)g.w / (float)g.lw[1];
    // Brightness of the paint: 1.0 for SDR; float (HDR) outputs get the same 1.0 - it is a debug view.
    const float bright = 1.0f;
    UINT c[12] = { g.w, g.h, g.bw[1], g.bh[1], (g.view == 2 && g.errm != nullptr) ? 2u : 1u, g.k.cut > 0.0f ? 1u : 0u,
                   0, 0, 0, 0, 0, 0 };   // LR201: p1.x 2 = the self-check heat map
    memcpy(&c[8], &scale, sizeof scale);
    memcpy(&c[9], &bright, sizeof bright);
    dispatch(cl, K_VIEW, g.g_view[vi], c, g.w, g.h);
    uav_barrier(cl);
}

void forget_previous()
{
    g.primed = false;
    g.have_field = false;
    g.gm_ok = false;
    g.cut_st_ok = false;   // LR201: the running level starts again
}

void release(bool keep)
{
    prep_join();          // a background build still running finishes first (at most about a second)
    prep_drop(keep);
    if (g.built || g.failed || g.heap != nullptr)
    {
        if (g.frames_all > 0)
            say(false, "estimated motion stopped after %llu frames (%llu scene cuts).", g.frames_all, g.cuts_all);
        release_all(keep);
    }
}

bool view_wanted() { return g.built && g.view != 0; }
}
