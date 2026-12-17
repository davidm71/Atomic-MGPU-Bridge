// OF1 (LR187): MVec=estimated - motion vectors estimated from colour on the
// neural card, for games that give none. This project's own estimator (no
// SDK): a luma pyramid of the frame DLSS-NR is about to evaluate and the
// previous one, coarse-to-fine block matching (4x4 blocks, 8x8 matching
// windows), sub-pixel refinement and a "prefer no motion" snap at the finest
// level, a confidence-weighted 3x3 vector median, then one vector per pixel
// in DLSS's convention (pixels, pointing from the current frame to where the
// pixel was in the previous one) written into the stream's MVec texture -
// the texture every DLSSNR.MVec bind site already uses for modes 1 and 2.
//
// Stage 1 of the plan: estimator + debug view (MVecEstView=1). Feeding the
// frame generators, and NVIDIA's optical-flow hardware as the preferred
// estimator with this one as the fallback, are later stages - and the frame
// generators only once the vectors are shown to help NR.
//
// LR188: background build, zero-mean matching (MVecEstZeroMean), detail-aware
// confidence (MVecEstConf), scene-cut detection (MVecEstCut); recorded only on
// frames NR evaluates. Each has its own mgpu.ini key; all three keys at 0
// give LR187's estimator exactly. CPU twin for tests: flow_ref.hpp.
#pragma once

#include <d3d12.h>

namespace mgpu::flowest
{
    // Recorded into the neural card's frame list before the NR pass chain.
    //   tex_in   the frame NR evaluates, in NON_PIXEL_SHADER_RESOURCE
    //   in_fmt   the SRV format to read it with
    //   tf       0 gamma (UNORM / sRGB), 1 PQ, 2 linear float
    //   mvec     R32G32_FLOAT, w x h, created with ALLOW_UNORDERED_ACCESS
    //   mvec_before  its state now; it is left in NON_PIXEL_SHADER_RESOURCE
    //   ts_freq  the queue's timestamp frequency (0 = no GPU timing)
    //   depth    LR193: this frame's game depth on the neural card, in
    //            NON_PIXEL_SHADER_RESOURCE, any size; nullptr when this frame
    //            has none (the estimator then runs without depth guidance)
    //   depth_inverted  reversed-Z (DepthInverted)
    // Call ONLY on frames DLSS-NR evaluates, so the previous frame is the one
    // NR saw last. Returns 1 when tex_mvec was written; 0 while the shaders
    // are still building in the background (tex_mvec untouched - leave MVec
    // unbound); -1 when the estimator cannot run (the reason is logged once;
    // the caller then unbinds MVec for the run).
    int record(ID3D12Device *dev, ID3D12GraphicsCommandList *cl, ID3D12Resource *tex_in, DXGI_FORMAT in_fmt,
                unsigned tf, ID3D12Resource *mvec, D3D12_RESOURCE_STATES mvec_before, unsigned long long ts_freq,
                ID3D12Resource *depth, bool depth_inverted);

    // Starts the background build early (when the stream arms). Optional:
    // record() starts it too. Never blocks.
    void prepare(ID3D12Device *dev);

    // MVecEstView=1: paints the estimated motion over dst (the final neural
    // output, in UNORDERED_ACCESS): colour = direction, brightness = speed,
    // grey = low confidence, dark red = scene cut. Only after record() ran in
    // the same list.
    void draw_view(ID3D12GraphicsCommandList *cl, ID3D12Resource *dst);

    // The next frame has no usable previous frame (scene cut, NR reset).
    void forget_previous();

    // Stream release. keep = true leaves the objects alive (the caller's
    // "the GPU may still use them" path) and only forgets them. Waits for a
    // background build that is still running.
    void release(bool keep);

    bool view_wanted();      // MVecEstView, read when the estimator is built
}
