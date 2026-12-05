// vfg_hud.cpp - LR144 (VF6): the HUD-keep mask for NVIDIA VFG. See vfg_hud.hpp.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "vfg_hud.hpp"
#include "vfg_hud_hist.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <cstring>
#include <initializer_list>

#include "d3dc.hpp"
#include "diag.hpp"

namespace
{
// One HLSL source, six entry points. Pixels are raw 32-bit words in the
// buffers (row pitch in words: K.pitch); the mask is an R8 texture pair.
const char kHLSL[] = R"HLSL(
cbuffer K : register(b0)
{
    uint  W, H, pitch, fmt;   // fmt 0 RGB10A2, 1 RGBA8, 2 BGRA8
    float t;                  // compose: this in-between frame's time (0..1)
    uint  debug;
    uint  reset;              // LR147: core - the history below is new: start it over
    uint  hold;               // LR147: frames a pixel must stay the same to count as HUD
};
ByteAddressBuffer   P  : register(t0);   // previous real frame
ByteAddressBuffer   C  : register(t1);   // current real frame
ByteAddressBuffer   G  : register(t2);   // VFG's frame
Texture2D<float>    M  : register(t3);   // mask in
RWTexture2D<float>  MO : register(u0);   // mask out
RWTexture2D<float4> O  : register(u1);   // the composed frame
RWTexture2D<uint>   S  : register(u2);   // LR147: per pixel - the colour it was last seen at (8-bit RGB) and for how many frames (top 8 bits)

uint word(ByteAddressBuffer b, uint2 p) { return b.Load((p.y * pitch + p.x) * 4); }
float4 dec(uint v)
{
    if (fmt == 0) return float4(float(v & 1023u), float((v >> 10) & 1023u), float((v >> 20) & 1023u), float(v >> 30) * 341.0) / 1023.0;
    float4 c = float4(float(v & 255u), float((v >> 8) & 255u), float((v >> 16) & 255u), float(v >> 24)) / 255.0;
    return fmt == 2 ? c.bgra : c;   // BGRA8: blue in the low byte
}
float lum255(float4 c) { return (c.r + c.g + c.b) * (255.0 / 3.0); }

// 1. still for `hold` frames AND on a strong edge
//    LR147: "still" is measured against the colour the pixel had when it last
//    changed (its anchor), not just against the frame before - a slow camera
//    drift (under 3 of 255 per frame) adds up and resets it, a HUD does not.
[numthreads(8, 8, 1)]
void core(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    const float4 a = dec(word(P, id.xy)), b = dec(word(C, id.xy));
    const float3 d = abs(a.rgb - b.rgb) * 255.0;
    const bool still = max(d.r, max(d.g, d.b)) <= 3.0;
    const uint3 c8 = uint3(round(saturate(b.rgb) * 255.0));
    const uint st = S[id.xy];
    uint3 a8 = uint3(st & 255u, (st >> 8) & 255u, (st >> 16) & 255u);
    uint age = st >> 24;
    const int3 dd = abs(int3(c8) - int3(a8));
    const bool same = reset == 0u && still && max(dd.r, max(dd.g, dd.b)) <= 3;
    if (same) age = min(age + 1u, 255u);
    else { age = 0u; a8 = c8; }
    S[id.xy] = a8.r | (a8.g << 8) | (a8.b << 16) | (age << 24);
    const float l = lum255(a);
    const float lx = id.x + 1 < W ? lum255(dec(word(P, uint2(id.x + 1, id.y)))) : l;
    const float ly = id.y + 1 < H ? lum255(dec(word(P, uint2(id.x, id.y + 1)))) : l;
    const bool edge = max(abs(lx - l), abs(ly - l)) >= 24.0;
    MO[id.xy] = (age >= hold && edge) ? 1.0 : 0.0;
}
// 2. dilate: the largest value within 5 pixels (11 taps), across then down
[numthreads(8, 8, 1)]
void dilh(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float m = 0.0;
    [unroll] for (int k = -5; k <= 5; ++k) m = max(m, M[uint2(clamp(int(id.x) + k, 0, int(W) - 1), id.y)]);
    MO[id.xy] = m;
}
[numthreads(8, 8, 1)]
void dilv(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float m = 0.0;
    [unroll] for (int k = -5; k <= 5; ++k) m = max(m, M[uint2(id.x, clamp(int(id.y) + k, 0, int(H) - 1))]);
    MO[id.xy] = m;
}
// 3. Gaussian blur, sigma 3.67 (radius 11), across then down
static const float SIG = 11.0 / 3.0;
float gw(int k) { return exp(-0.5 * float(k * k) / (SIG * SIG)); }
[numthreads(8, 8, 1)]
void blurh(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float s = 0.0, n = 0.0;
    [unroll] for (int k = -11; k <= 11; ++k)
    {
        const float w = gw(k);
        s += w * M[uint2(clamp(int(id.x) + k, 0, int(W) - 1), id.y)];
        n += w;
    }
    MO[id.xy] = s / n;
}
[numthreads(8, 8, 1)]
void blurv(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float s = 0.0, n = 0.0;
    [unroll] for (int k = -11; k <= 11; ++k)
    {
        const float w = gw(k);
        s += w * M[uint2(id.x, clamp(int(id.y) + k, 0, int(H) - 1))];
        n += w;
    }
    MO[id.xy] = s / n;
}
// 4. one in-between frame: the blend of the real frames inside the zone, VFG's outside
[numthreads(8, 8, 1)]
void compose(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    const float4 g = dec(word(G, id.xy));
    const float z = saturate(1.5 * M[id.xy]);
    float4 o;
    if (debug != 0u) o = float4(lerp(g.rgb, float3(1.0, 0.0, 1.0), 0.6 * z), g.a);
    else
    {
        const float4 blend = lerp(dec(word(P, id.xy)), dec(word(C, id.xy)), t);
        o = float4(lerp(g.rgb, blend.rgb, z), g.a);
    }
    O[id.xy] = o;
}
)HLSL";

enum { K_CORE, K_DILH, K_DILV, K_BLURH, K_BLURV, K_COMPOSE, K_N };
const char *kEntry[K_N] = { "core", "dilh", "dilv", "blurh", "blurv", "compose" };
constexpr unsigned kSlotsPerSet = 7;   // t0..t3, u0..u2
constexpr unsigned kHoldFrames = 10;   // LR147: a pixel must stay the same this many frames (~0.25 s at 40 fps)
constexpr unsigned kMaxSets = 5 + 3;   // core, 4 mask passes, up to 3 compose passes

ID3D12Device *g_dev = nullptr;   // not owned: what the objects below were made on
ID3D12RootSignature *g_rs = nullptr;
ID3D12PipelineState *g_pso[K_N] = {};
ID3D12DescriptorHeap *g_heap = nullptr;
UINT g_inc = 0;
ID3D12Resource *g_mask[2] = {};
ID3D12Resource *g_state = nullptr;   // LR147: R32_UINT anchor colour + age per pixel, always UNORDERED_ACCESS
mgpu::vfg_hud::history g_hist;       // LR149: when the per-pixel history may be trusted
D3D12_RESOURCE_STATES g_mask_st[2] = { D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS };
unsigned g_w = 0, g_h = 0;
bool g_failed = false;
std::atomic<unsigned long long> g_groups{ 0 };
std::mutex g_why_mx;                 // LR149: why() is read by the log thread
char g_why[300] = "";

bool fail(const char *what, HRESULT hr)
{
    char w[300];
    snprintf(w, sizeof w, "%s (0x%08X)", what, (unsigned)hr);
    {
        std::lock_guard<std::mutex> g(g_why_mx);
        memcpy(g_why, w, sizeof g_why);
    }
    char l[400];
    snprintf(l, sizeof l, "[MGPU][VFG] the HUD-keep mask is not available: %s - VFG's frames are used as they come.", w);
    mgpu::diag::warn(l);
    g_failed = true;
    return false;
}

void drop(bool keep)
{
    auto rel = [keep](auto *&p) { if (p != nullptr && !keep) p->Release(); p = nullptr; };
    for (auto *&m : g_mask) rel(m);
    rel(g_state);
    g_hist.drop();
    for (auto *&p : g_pso) rel(p);
    rel(g_heap);
    rel(g_rs);
    g_dev = nullptr;
    g_w = g_h = 0;
    g_mask_st[0] = g_mask_st[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}

bool build_pipelines(ID3D12Device *dev)
{
    typedef HRESULT(WINAPI * pfn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT,
                                  UINT, ID3DBlob **, ID3DBlob **);
    pfn compile = (pfn)mgpu::d3dcompile();
    if (compile == nullptr) return fail("D3DCompile is not available", E_NOINTERFACE);

    D3D12_DESCRIPTOR_RANGE rng[2] = {};
    rng[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rng[0].NumDescriptors = 4;
    rng[0].BaseShaderRegister = 0; rng[0].OffsetInDescriptorsFromTableStart = 0;
    rng[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; rng[1].NumDescriptors = 3;
    rng[1].BaseShaderRegister = 0; rng[1].OffsetInDescriptorsFromTableStart = 4;
    D3D12_ROOT_PARAMETER rp[2] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[0].DescriptorTable.NumDescriptorRanges = 2; rp[0].DescriptorTable.pDescriptorRanges = rng;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[1].Constants.ShaderRegister = 0; rp[1].Constants.Num32BitValues = 8;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 2; rsd.pParameters = rp;
    ID3DBlob *sig = nullptr, *err = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err);
    if (err != nullptr) { err->Release(); err = nullptr; }
    if (SUCCEEDED(hr)) { hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_rs)); sig->Release(); }
    if (FAILED(hr)) return fail("root signature", hr);

    for (int k = 0; k < K_N; ++k)
    {
        ID3DBlob *cs = nullptr;
        hr = compile(kHLSL, sizeof kHLSL - 1, "vfg_hud", nullptr, nullptr, kEntry[k], "cs_5_1",
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err);
        if (FAILED(hr) || cs == nullptr)
        {
            char l[900];
            snprintf(l, sizeof l, "[MGPU][VFG] HUD-keep kernel '%s' failed to compile: 0x%08X %s", kEntry[k], (unsigned)hr,
                     err != nullptr ? (const char *)err->GetBufferPointer() : "");
            mgpu::diag::error(l);
            if (err != nullptr) err->Release();
            return fail("kernel compile", hr);
        }
        if (err != nullptr) { err->Release(); err = nullptr; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = g_rs;
        pd.CS.pShaderBytecode = cs->GetBufferPointer();
        pd.CS.BytecodeLength = cs->GetBufferSize();
        hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_pso[k]));
        cs->Release();
        if (FAILED(hr)) return fail("pipeline", hr);
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kSlotsPerSet * kMaxSets;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_heap));
    if (FAILED(hr)) return fail("descriptor heap", hr);
    g_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}

bool build_masks(ID3D12Device *dev, unsigned w, unsigned h)
{
    for (auto *&m : g_mask) if (m != nullptr) { m->Release(); m = nullptr; }
    if (g_state != nullptr) { g_state->Release(); g_state = nullptr; }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8_UNORM; d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (int i = 0; i < 2; ++i)
    {
        const HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                        nullptr, IID_PPV_ARGS(&g_mask[i]));
        if (FAILED(hr)) { g_mask[i] = nullptr; return fail("mask textures", hr); }
        g_mask_st[i] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    d.Format = DXGI_FORMAT_R32_UINT;   // LR147: R32_UINT - loads and stores from a shader on every D3D12 card
    const HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                    nullptr, IID_PPV_ARGS(&g_state));
    if (FAILED(hr)) { g_state = nullptr; return fail("history texture", hr); }
    g_hist.drop();
    g_w = w; g_h = h;
    return true;
}

// A typed view format the composed frame can be written through (UAVs take no
// sRGB or typeless formats; the bits are written as they are).
DXGI_FORMAT uav_format(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void transition(ID3D12GraphicsCommandList *cl, int i, D3D12_RESOURCE_STATES to)
{
    if (g_mask_st[i] == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = g_mask[i];
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = g_mask_st[i];
    b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b);
    g_mask_st[i] = to;
}
void uav_barrier(ID3D12GraphicsCommandList *cl, ID3D12Resource *r)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    cl->ResourceBarrier(1, &b);
}
}  // namespace

namespace mgpu
{
namespace vfg_hud
{
bool record(const params &p)
{
    if (p.dev == nullptr || p.cl == nullptr || p.prev == nullptr || p.cur == nullptr || p.gen == nullptr || p.dst == nullptr ||
        p.n == 0 || p.n > 3 || p.w == 0 || p.h == 0 || (p.pitch_bytes & 3u) != 0)
        return false;
    if (g_failed && g_dev == p.dev) return false;   // said once; plain copies from now on
    if (g_dev != p.dev)
    {
        drop(false);
        g_failed = false;
        { std::lock_guard<std::mutex> g(g_why_mx); g_why[0] = '\0'; }
        if (!build_pipelines(p.dev)) { g_dev = p.dev; return false; }
        g_dev = p.dev;
        mgpu::diag::info("[MGPU][VFG] HUD-keep mask ready: sharp-edged parts of the picture that stay the same for 10 frames - "
                         "HUD text and icons - come from the real frames instead of VFG's guess.");
    }
    if ((g_w != p.w || g_h != p.h) && !build_masks(p.dev, p.w, p.h)) return false;
    DXGI_FORMAT of[3] = {};
    for (unsigned i = 0; i < p.n; ++i)
    {
        if (p.dst[i] == nullptr || p.gen[i] == nullptr) return false;
        of[i] = uav_format(p.dst[i]->GetDesc().Format);
        if (of[i] == DXGI_FORMAT_UNKNOWN) return false;
        if ((p.dst[i]->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) return false;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{};
        fs.Format = of[i];
        if (FAILED(p.dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs)) ||
            (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0)
            return false;   // this card cannot write the frame's format from a shader: plain copies
    }

    // Descriptors: one set per dispatch (the copy list is waited for before the next group).
    ID3D12Device *dev = p.dev;
    // The buffers hold a copy footprint: rows at pitch_bytes, the last row unpadded - so a
    // view covers the buffer's own size, and pixel (x, y) is word y * pitch + x within it.
    const UINT64 need = ((UINT64)p.pitch_bytes * (p.h - 1u) + (UINT64)p.w * 4u) / 4u;
    for (ID3D12Resource *b : { p.prev, p.cur })
        if (b->GetDesc().Width / 4u < need) return false;
    for (unsigned i = 0; i < p.n; ++i)
        if (p.gen[i]->GetDesc().Width / 4u < need) return false;
    auto set_base = [&](unsigned s) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = g_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)s * kSlotsPerSet * g_inc;
        return h;
    };
    auto raw_srv = [&](ID3D12Resource *b, D3D12_CPU_DESCRIPTOR_HANDLE h) {
        if (b == nullptr) b = p.prev;   // an unused slot: any valid view (the kernel does not read it)
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.Buffer.NumElements = (UINT)(b->GetDesc().Width / 4u);
        v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        dev->CreateShaderResourceView(b, &v, h);
    };
    auto mask_srv = [&](ID3D12Resource *t, D3D12_CPU_DESCRIPTOR_HANDLE h) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Format = DXGI_FORMAT_R8_UNORM;
        v.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(t, &v, h);
    };
    auto tex_uav = [&](ID3D12Resource *t, DXGI_FORMAT f, D3D12_CPU_DESCRIPTOR_HANDLE h) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        v.Format = f;
        dev->CreateUnorderedAccessView(t, nullptr, &v, h);
    };
    // set: t0 prev, t1 cur, t2 gen, t3 mask-in, u0 mask-out, u1 frame-out (null where unused)
    auto fill = [&](unsigned s, ID3D12Resource *gen, ID3D12Resource *min, ID3D12Resource *mout, ID3D12Resource *dst, DXGI_FORMAT df) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = set_base(s);
        raw_srv(p.prev, h); h.ptr += g_inc;
        raw_srv(p.cur, h); h.ptr += g_inc;
        raw_srv(gen, h); h.ptr += g_inc;
        mask_srv(min, h); h.ptr += g_inc;               // null allowed
        tex_uav(mout, DXGI_FORMAT_R8_UNORM, h); h.ptr += g_inc;
        tex_uav(dst, dst != nullptr ? df : DXGI_FORMAT_R8G8B8A8_UNORM, h); h.ptr += g_inc;
        tex_uav(g_state, DXGI_FORMAT_R32_UINT, h);   // LR147: read and written by the core pass only
    };
    ID3D12DescriptorHeap *hs[1] = { g_heap };
    p.cl->SetDescriptorHeaps(1, hs);
    p.cl->SetComputeRootSignature(g_rs);
    UINT k[8] = { p.w, p.h, p.pitch_bytes / 4u, (UINT)p.fmt, 0, p.debug ? 1u : 0u, 0u, kHoldFrames };
    const UINT gx = (p.w + 7u) / 8u, gy = (p.h + 7u) / 8u;
    auto run = [&](int kernel, unsigned s, float t) {
        D3D12_GPU_DESCRIPTOR_HANDLE gh = g_heap->GetGPUDescriptorHandleForHeapStart();
        gh.ptr += (UINT64)s * kSlotsPerSet * g_inc;
        std::memcpy(&k[4], &t, 4);
        p.cl->SetPipelineState(g_pso[kernel]);
        p.cl->SetComputeRootDescriptorTable(0, gh);
        p.cl->SetComputeRoot32BitConstants(1, 8, k, 0);
        p.cl->Dispatch(gx, gy, 1);
    };
    // The mask: A = core; B = dilate across; A = dilate down; B = blur across; A = blur down.
    transition(p.cl, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(p.cl, 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    fill(0, nullptr, nullptr, g_mask[0], nullptr, DXGI_FORMAT_UNKNOWN);
    // LR149: the history counts as started only once confirm(true) says this list ran.
    k[6] = g_hist.begin_pass(p.frame) ? 1u : 0u;
    run(K_CORE, 0, 0.0f);
    k[6] = 0u;
    const int order[4] = { K_DILH, K_DILV, K_BLURH, K_BLURV };
    for (int i = 0; i < 4; ++i)
    {
        const int from = i & 1, to = from ^ 1;   // 0->1, 1->0, 0->1, 1->0
        transition(p.cl, from, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(p.cl, to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        fill(1u + (unsigned)i, nullptr, g_mask[from], g_mask[to], nullptr, DXGI_FORMAT_UNKNOWN);
        run(order[i], 1u + (unsigned)i, 0.0f);
    }
    // The final mask is in A (index 0): read it for every in-between frame.
    transition(p.cl, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (unsigned i = 0; i < p.n; ++i)
    {
        fill(5u + i, p.gen[i], g_mask[0], nullptr, p.dst[i], of[i]);
        run(K_COMPOSE, 5u + i, (float)(i + 1u) / (float)(p.n + 1u));
        uav_barrier(p.cl, p.dst[i]);
    }
    // LR145: both masks end where they started (UNORDERED_ACCESS), so the states tracked
    // here stay true even if a recorded list is never executed (its Close failed).
    transition(p.cl, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(p.cl, 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    g_groups.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void confirm(bool ok)
{
    if (!g_hist.confirm(ok)) g_hist.missed();   // LR150: no pass this time - the observation was missed
}

void reset_history() { g_hist.reset(); }

void release(bool keep)
{
    drop(keep);
    g_failed = false;
    std::lock_guard<std::mutex> g(g_why_mx);
    g_why[0] = '\0';
}

std::string why()
{
    std::lock_guard<std::mutex> g(g_why_mx);
    return std::string(g_why);
}

unsigned long long take_groups() { return g_groups.exchange(0, std::memory_order_relaxed); }
}  // namespace vfg_hud
}  // namespace mgpu
