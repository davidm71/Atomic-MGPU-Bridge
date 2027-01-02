#pragma once

// BL1 (LR273) - Blend: how much of DLSS 5's change is added to the game's picture, and which part of it.
//
//   change = the finished neural picture compared with the game's own, in stops of brightness, plus its colour
//   broad  = that change averaged over the neighbourhood (the lighting); fine = the rest (detail, sharpening)
//   shown  = the game's picture + amount * (broad + detail * fine), brighter and darker parts each times their own share
//
// NrBlend=0 (default): one relaxed load per frame, no GPU work, no memory. All shares at 100: the picture is DLSS 5's, and
// nothing is recorded either. Works on the last picture of the neural stage, whatever made it (1 or 2 passes, the residual
// rebuild, foveation), on the neural card, in the list that is already being recorded: no wait, no copy between the cards.
//
// The idea of editing the neural CHANGE instead of the neural picture is GITC Uplift's (Hussain Abdullah, MIT). None of its
// code is used. The maths below is the C++ twin of the shader in nr_blend.cpp; tests/nr_blend_test.cpp checks it.

#include <cmath>

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct ID3D12CommandQueue;

namespace mgpu::nrblend
{
struct settings
{
    bool on = false;
    int amount = 100;     // 0..100  % of the whole change
    int detail = 60;      // 0..150  % of its fine part
    int brighten = 100;   // 0..100  % of what gets brighter
    int darken = 100;     // 0..100  % of what gets darker
};
constexpr settings DEFAULTS{};

inline settings clamped(settings s)
{
    auto c = [](int v, int hi) { return v < 0 ? 0 : v > hi ? hi : v; };
    s.amount = c(s.amount, 100); s.detail = c(s.detail, 150); s.brighten = c(s.brighten, 100); s.darken = c(s.darken, 100);
    return s;
}
// Something to do: on, and not "all of everything", which is the neural picture itself.
inline bool runs(const settings &s)
{
    return s.on && !(s.amount == 100 && s.detail == 100 && s.brighten == 100 && s.darken == 100);
}
// The neighbourhood average is needed only when the fine part has a share of its own.
inline bool needs_broad(const settings &s) { return s.detail != 100 && s.amount != 0; }

// What is added, in stops. `change` and `broad` in stops too.
inline float shaped(const settings &s, float change, float broad)
{
    float t = (broad + (float)s.detail * 0.01f * (change - broad)) * ((float)s.amount * 0.01f);
    return t * ((t > 0.0f ? (float)s.brighten : (float)s.darken) * 0.01f);
}

// Live settings (panel, mgpu.ini).
settings get();
void set(const settings &s);

// Records the blend into `cl`. `game` (the picture the neural stage read) in NON_PIXEL_SHADER_RESOURCE, `out` (the finished
// neural picture, rewritten in place) in UNORDERED_ACCESS; both are left in the state they came in. `game_fmt`: the format to
// read `game` with. `transfer`: 0 gamma, 1 PQ, 2 linear. `parity` 0/1: the half of the input pair. `queue`: where `cl` goes, for
// the timing. False: nothing recorded - also while the shaders are being made on their own thread (LR278).
bool apply(ID3D12Device *dev, ID3D12GraphicsCommandList *cl, ID3D12Resource *game, int game_fmt, ID3D12Resource *out,
           unsigned transfer, unsigned parity, ID3D12CommandQueue *queue);
// Its time on the neural card, mean of the last 300 frames; 0: not known yet. fine: with the fine detail share, or without.
float cost_ms(bool fine);

// From stream_release, when the GPU no longer uses the stream's objects. keep: leave them allocated instead (SF1).
void release(bool keep);
}   // namespace mgpu::nrblend
