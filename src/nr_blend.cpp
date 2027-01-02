// BL1 (LR273) - see nr_blend.hpp.
#include <windows.h>
#include <d3d12.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

#include "d3dc.hpp"
#include "diag.hpp"
#include "nr_blend.hpp"

namespace mgpu::nrblend
{
namespace
{
std::atomic<bool> g_on{ false };
std::atomic<int> g_amount{ DEFAULTS.amount }, g_detail{ DEFAULTS.detail }, g_brighten{ DEFAULTS.brighten },
    g_darken{ DEFAULTS.darken };

// What the pass needs. Made by a thread of its own (LR278: the two shaders took the bridge's thread for a moment when
// blending was first switched on), then handed over whole.
struct objects
{
    ID3D12Device *dev = nullptr;     // one reference while it is being made; afterwards only compared
    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *broad = nullptr, *apply = nullptr;
    ID3D12DescriptorHeap *heap = nullptr;
    ID3D12Resource *low = nullptr;   // 1/16 of the picture: (the change, the game's brightness), both in stops. Rests in UNORDERED_ACCESS
    ID3D12QueryHeap *qh = nullptr;   // 2 timestamps per half; optional
    ID3D12Resource *rb = nullptr;    // where they are read, 2 x 16 bytes
    UINT inc = 0, w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    void free_all()
    {
        if (rb != nullptr) rb->Release();
        if (qh != nullptr) qh->Release();
        if (low != nullptr) low->Release();
        if (heap != nullptr) heap->Release();
        if (apply != nullptr) apply->Release();
        if (broad != nullptr) broad->Release();
        if (rs != nullptr) rs->Release();
        *this = objects{};
    }
};
// The hand-over. Whoever comes second (the maker when done, the owner when it no longer wants it) frees it.
enum : int { MAKING = 0, DONE = 1, LEFT = 2 };
struct job { std::atomic<int> st{ MAKING }; objects o; bool ok = false; HMODULE self = nullptr; };

// Everything below: the bridge thread only (it records the list and runs stream_release).
objects b;
job *b_job = nullptr;
bool b_ready = false, b_failed = false;
// What it costs, per kind (0 amount and brighter / darker only, 1 with the neighbourhood for fine detail).
int b_mark[2] = { -1, -1 };   // the kind whose time stands in this half, -1 none
double b_ms[2] = { 0.0, 0.0 }; unsigned b_n[2] = { 0, 0 };
std::atomic<float> a_cost[2] = { { 0.0f }, { 0.0f } };
settings b_logged;            // on = false: nothing logged yet
unsigned b_same = 0;          // frames the settings in use have differed from it
settings b_last;

const UINT BLOCK = 16u;

const char *kCommon =
    "cbuffer C : register(b0) { uint w; uint h; uint lw; uint lh; uint tf; uint fine; float amount; float detail; float up; float down; };\n"
    "Texture2D<float4> game : register(t0);\n"
    "Texture2D<float4> other : register(t1);\n"      // the neural picture (broad) / the 1/16 picture (apply)
    "SamplerState lin : register(s0);\n"
    "float3 dec(float3 c)\n"
    "{\n"
    "    if (tf == 2) return c;\n"                    // scRGB: negative = outside BT.709, kept
    "    c = max(c, 0.0);\n"
    "    if (tf == 1) { float3 p = pow(c, 1.0 / 78.84375);\n"
    "        return pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578); }\n"
    "    return pow(c, 2.2);\n"
    "}\n"
    "float3 enc(float3 c)\n"
    "{\n"
    "    if (tf == 2) return c;\n"
    "    c = max(c, 0.0);\n"
    "    if (tf == 1) { float3 p = pow(c, 0.1593017578);\n"
    "        return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375); }\n"
    "    return pow(c, 1.0 / 2.2);\n"
    "}\n"
    "float lum(float3 c)\n"
    "{\n"
    "    return max(dot(c, tf == 1 ? float3(0.2627, 0.6780, 0.0593) : float3(0.2126, 0.7152, 0.0722)), 0.0);\n"
    "}\n"
    // About 0.02 nits: below it a change counts as an added amount, not as a ratio, so noise in black stays small.
    "float eps() { return tf == 1 ? 2.4e-6 : 2.44e-4; }\n";

// One texel per 16x16 block: 64 bilinear reads at the corners of 2x2 pixels = every pixel once.
const char *kBroad =
    "RWTexture2D<float2> low : register(u0);\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID)\n"
    "{\n"
    "    if (id.x >= lw || id.y >= lh) return;\n"
    "    float2 s = 0;\n"
    "    const float e = eps();\n"
    "    [loop] for (uint y = 0; y < 8; ++y)\n"
    "    [loop] for (uint x = 0; x < 8; ++x)\n"
    "    {\n"
    "        float2 uv = (float2(id.xy) * 16.0 + float2(x, y) * 2.0 + 1.0) / float2(w, h);\n"
    "        float g = log2(lum(dec(game.SampleLevel(lin, uv, 0).rgb)) + e);\n"
    "        float n = log2(lum(dec(other.SampleLevel(lin, uv, 0).rgb)) + e);\n"
    "        s += float2(n - g, g);\n"
    "    }\n"
    "    low[id.xy] = s / 64.0;\n"
    "}\n";

const char *kApply =
    "RWTexture2D<float4> dst : register(u0);\n"
    "float4 bs(float t)\n"                            // cubic B-spline: smooth, no block edges
    "{\n"
    "    float u = 1.0 - t;\n"
    "    return float4(u * u * u, 3.0 * t * t * t - 6.0 * t * t + 4.0, 3.0 * u * u * u - 6.0 * u * u + 4.0, t * t * t) / 6.0;\n"
    "}\n"
    // The broad change here. Blocks of another brightness count less, so light does not leak over an outline.
    "float broad(uint2 p, float g)\n"
    "{\n"
    "    float2 q = (float2(p) + 0.5) / 16.0 - 0.5;\n"
    "    int2 i = int2(floor(q));\n"
    "    float4 wx = bs(q.x - i.x), wy = bs(q.y - i.y);\n"
    "    float s = 0, ws = 0;\n"
    "    [unroll] for (int y = 0; y < 4; ++y)\n"
    "    [unroll] for (int x = 0; x < 4; ++x)\n"
    "    {\n"
    "        float2 v = other.Load(int3(clamp(i + int2(x - 1, y - 1), int2(0, 0), int2(lw, lh) - 1), 0)).rg;\n"
    "        float k = wx[x] * wy[y] * (exp(-0.5 * (v.y - g) * (v.y - g)) + 1e-3);\n"
    "        s += k * v.x; ws += k;\n"
    "    }\n"
    "    return s / max(ws, 1e-9);\n"
    "}\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID)\n"
    "{\n"
    "    if (id.x >= w || id.y >= h) return;\n"
    "    float4 n = dst[id.xy];\n"
    "    float3 gc = game[id.xy].rgb;\n"
    "    if (all(n.rgb == gc)) return;\n"             // DLSS 5 left this pixel alone (also: outside a foveation region)
    "    float3 a = dec(n.rgb), b = dec(gc);\n"
    "    const float e = eps();\n"
    "    float ya = lum(a), yb = lum(b);\n"
    "    float g = log2(yb + e);\n"
    "    float d = log2(ya + e) - g;\n"
    "    float t = d;\n"
    "    if (fine != 0) { float m = broad(id.xy, g); t = m + detail * (d - m); }\n"
    "    t *= amount;\n"
    "    t *= t > 0.0 ? up : down;\n"
    "    float y = max((yb + e) * exp2(t) - e, 0.0);\n"
    "    float3 ca = ya > e ? a / ya : float3(1, 1, 1);\n"
    "    float3 cb = yb > e ? b / yb : ca;\n"
    "    if (!(ya > e)) ca = cb;\n"
    "    float3 r = (ya > e || yb > e) ? lerp(cb, ca, amount) * y : lerp(b, a, amount * (ya > yb ? up : down));\n"   // black: added, no ratio
    "    if (tf != 2)\n"
    "    {\n"
    "        float m = max(r.r, max(r.g, r.b));\n"    // past the top: toward its own grey, so the hue holds
    "        if (m > 1.0 && y < 1.0) r = y + (r - y) * ((1.0 - y) / (m - y));\n"
    "        r = saturate(enc(r));\n"
    "    }\n"
    "    if (any((asuint(r) & 0x7F800000u) == 0x7F800000u)) return;\n"            // never worse than without the blend
    "    dst[id.xy] = float4(r, n.a);\n"
    "}\n";

using compile_fn = HRESULT(WINAPI *)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **,
                                     ID3DBlob **);

bool fail(const char *what, HRESULT hr, const char *more = "")
{
    char l[400];
    snprintf(l, sizeof l, "[MGPU][BL1] %s (0x%08X) %.200s - blending is off for this run, the neural picture is shown as it is.",
             what, (unsigned)hr, more);
    mgpu::diag::warn(l);
    return false;
}

bool pipeline(const objects &o, compile_fn compile, const char *body, const char *name, ID3D12PipelineState **out)
{
    char src[8192];
    const int n = snprintf(src, sizeof src, "%s%s", kCommon, body);
    if (n <= 0 || n >= (int)sizeof src) return fail("shader text too long", E_FAIL);
    ID3DBlob *cs = nullptr, *err = nullptr;
    HRESULT hr = compile(src, (SIZE_T)n, name, nullptr, nullptr, "main", "cs_5_1", 0, 0, &cs, &err);
    if (FAILED(hr) || cs == nullptr)
    {
        const bool r = fail("the shader did not compile", hr, err != nullptr ? (const char *)err->GetBufferPointer() : "");
        if (err != nullptr) err->Release();
        return r;
    }
    if (err != nullptr) err->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = o.rs;
    pd.CS.pShaderBytecode = cs->GetBufferPointer();
    pd.CS.BytecodeLength = cs->GetBufferSize();
    hr = o.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(out));
    cs->Release();
    return SUCCEEDED(hr) ? true : fail("the pipeline could not be made", hr);
}

bool make(objects &b)
{
    ID3D12Device *const dev = b.dev;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{};
    fs.Format = b.fmt;
    HRESULT hr = dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs);
    if (FAILED(hr) || (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) == 0)
        return fail("the neural card cannot read and write this picture format in place", hr);
    HMODULE dc = mgpu::sys_d3dcompiler_module();   // SC1
    const compile_fn compile = dc != nullptr ? (compile_fn)(void *)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (compile == nullptr) return fail("no D3DCompile", E_FAIL);

    D3D12_DESCRIPTOR_RANGE rng[2] = {};
    rng[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rng[0].NumDescriptors = 2;
    rng[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; rng[1].NumDescriptors = 1;
    rng[1].OffsetInDescriptorsFromTableStart = 2;
    D3D12_ROOT_PARAMETER rp[2] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[0].DescriptorTable.NumDescriptorRanges = 2; rp[0].DescriptorTable.pDescriptorRanges = rng;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[1].Constants.Num32BitValues = 10;
    D3D12_STATIC_SAMPLER_DESC sd{};
    sd.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sd.MaxLOD = D3D12_FLOAT32_MAX;
    sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 2; rsd.pParameters = rp;
    rsd.NumStaticSamplers = 1; rsd.pStaticSamplers = &sd;
    ID3DBlob *sig = nullptr, *err = nullptr;
    hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err);
    if (err != nullptr) err->Release();
    if (SUCCEEDED(hr)) hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&b.rs));
    if (sig != nullptr) sig->Release();
    if (FAILED(hr)) return fail("the root signature could not be made", hr);

    if (!pipeline(b, compile, kBroad, "nrblend_broad", &b.broad)) return false;
    if (!pipeline(b, compile, kApply, "nrblend_apply", &b.apply)) return false;

    // 3 descriptors per dispatch, 2 dispatches, per half of the input pair: a frame never rewrites one that an earlier frame reads.
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 12;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&b.heap));
    if (FAILED(hr)) return fail("no descriptor heap", hr);
    b.inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = (b.w + BLOCK - 1u) / BLOCK; td.Height = (b.h + BLOCK - 1u) / BLOCK;
    td.DepthOrArraySize = 1; td.MipLevels = 1; td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R16G16_FLOAT;
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                      IID_PPV_ARGS(&b.low));
    if (FAILED(hr)) return fail("no memory for the small picture", hr);
    // Timing is optional: without it the pass runs the same.
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 4;
    td = D3D12_RESOURCE_DESC{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; td.Width = 64; td.Height = 1; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.SampleDesc.Count = 1; td.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    if (FAILED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&b.qh)))) b.qh = nullptr;
    else if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&b.rb))))
    { b.rb = nullptr; b.qh->Release(); b.qh = nullptr; }
    return true;
}

// The thread keeps this DLL loaded until its last act.
DWORD WINAPI maker(LPVOID p)
{
    job *j = (job *)p;
    const HMODULE self = j->self;
    ID3D12Device *const dev = j->o.dev;
    j->ok = make(j->o);
    if (!j->ok) j->o.free_all();
    if (j->st.exchange(DONE, std::memory_order_acq_rel) == LEFT) { j->o.free_all(); delete j; }
    dev->Release();
    FreeLibraryAndExitThread(self, 0);
    return 0;
}

// Starts it, or looks whether it is done. True: `b` can be used.
bool ready(ID3D12Device *dev, const D3D12_RESOURCE_DESC &od)
{
    if (b_ready) return true;
    if (b_job == nullptr)
    {
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&maker, &self)) { b_failed = true; return fail("no module handle", E_FAIL); }
        job *j = new (std::nothrow) job;
        if (j == nullptr) { FreeLibrary(self); return false; }
        j->self = self;
        j->o.dev = dev; j->o.w = (UINT)od.Width; j->o.h = od.Height; j->o.fmt = od.Format;
        dev->AddRef();
        HANDLE th = CreateThread(nullptr, 0, &maker, j, 0, nullptr);
        if (th == nullptr) { dev->Release(); delete j; FreeLibrary(self); b_failed = true; return fail("no thread", E_FAIL); }
        CloseHandle(th);
        b_job = j;
        return false;
    }
    if (b_job->st.load(std::memory_order_acquire) != DONE) return false;
    b_ready = b_job->ok; b_failed = !b_job->ok;
    b = b_job->o;
    delete b_job; b_job = nullptr;
    return b_ready;
}

void move(ID3D12GraphicsCommandList *cl, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from; b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b);
}

const D3D12_RESOURCE_STATES READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, WRITE = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}   // namespace

settings get()
{
    settings s;
    s.on = g_on.load(std::memory_order_relaxed);
    s.amount = g_amount.load(std::memory_order_relaxed);
    s.detail = g_detail.load(std::memory_order_relaxed);
    s.brighten = g_brighten.load(std::memory_order_relaxed);
    s.darken = g_darken.load(std::memory_order_relaxed);
    return s;
}

void set(const settings &in)
{
    const settings s = clamped(in);
    g_amount.store(s.amount, std::memory_order_relaxed);
    g_detail.store(s.detail, std::memory_order_relaxed);
    g_brighten.store(s.brighten, std::memory_order_relaxed);
    g_darken.store(s.darken, std::memory_order_relaxed);
    g_on.store(s.on, std::memory_order_relaxed);
}

bool apply(ID3D12Device *dev, ID3D12GraphicsCommandList *cl, ID3D12Resource *game, int game_fmt, ID3D12Resource *out,
           unsigned transfer, unsigned parity, ID3D12CommandQueue *queue)
{
    if (!g_on.load(std::memory_order_relaxed)) return false;
    const settings s = get();
    if (!runs(s) || b_failed) return false;
    if (dev == nullptr || cl == nullptr || game == nullptr || out == nullptr || parity > 1u) return false;
    const D3D12_RESOURCE_DESC od = out->GetDesc(), gd = game->GetDesc();
    if (od.Width != gd.Width || od.Height != gd.Height) return false;
    if (!ready(dev, od)) return false;   // LR278: until then the neural picture is shown as it is
    if (b.dev != dev || b.w != (UINT)od.Width || b.h != od.Height || b.fmt != od.Format) return false;   // a new size comes with a new stream (release)

    const bool fine = needs_broad(s);
    D3D12_CPU_DESCRIPTOR_HANDLE c = b.heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE g = b.heap->GetGPUDescriptorHandleForHeapStart();
    c.ptr += (SIZE_T)parity * 6u * b.inc; g.ptr += (UINT64)parity * 6u * b.inc;
    auto srv = [&](ID3D12Resource *r, DXGI_FORMAT f)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipLevels = 1;
        v.Format = f;
        dev->CreateShaderResourceView(r, &v, c); c.ptr += b.inc;
    };
    auto uav = [&](ID3D12Resource *r, DXGI_FORMAT f)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        v.Format = f;
        dev->CreateUnorderedAccessView(r, nullptr, &v, c); c.ptr += b.inc;
    };
    srv(game, (DXGI_FORMAT)game_fmt); srv(out, od.Format); uav(b.low, DXGI_FORMAT_R16G16_FLOAT);
    srv(game, (DXGI_FORMAT)game_fmt); srv(b.low, DXGI_FORMAT_R16G16_FLOAT); uav(out, od.Format);

    struct { UINT w, h, lw, lh, tf, fine; float amount, detail, up, down; } k{};
    static_assert(sizeof k == 40, "10 root constants");
    k.w = b.w; k.h = b.h; k.lw = (b.w + BLOCK - 1u) / BLOCK; k.lh = (b.h + BLOCK - 1u) / BLOCK;
    k.tf = transfer; k.fine = fine ? 1u : 0u;
    k.amount = (float)s.amount * 0.01f; k.detail = (float)s.detail * 0.01f;
    k.up = (float)s.brighten * 0.01f; k.down = (float)s.darken * 0.01f;

    // The list that used this half before has finished (its allocator was reset for this one): its time can be read.
    if (b.qh != nullptr)
    {
        unsigned long long *m = nullptr;
        const D3D12_RANGE rr{ parity * 16u, parity * 16u + 16u }, none{ 0, 0 };
        UINT64 fq = 0;
        if (b_mark[parity] >= 0 && queue != nullptr && SUCCEEDED(queue->GetTimestampFrequency(&fq)) && fq != 0 &&
            SUCCEEDED(b.rb->Map(0, &rr, reinterpret_cast<void **>(&m))) && m != nullptr)
        {
            const unsigned long long t0 = m[parity * 2u], t1 = m[parity * 2u + 1u];
            b.rb->Unmap(0, &none);
            const int kd = b_mark[parity];
            const double ms = t1 > t0 ? (double)(t1 - t0) * 1000.0 / (double)fq : -1.0;
            if (ms >= 0.0 && ms < 100.0) { b_ms[kd] += ms; ++b_n[kd]; }
            if (b_n[kd] >= 300u)
            {
                const float mean = (float)(b_ms[kd] / b_n[kd]), before = a_cost[kd].exchange((float)(b_ms[kd] / b_n[kd]), std::memory_order_relaxed);
                b_ms[kd] = 0.0; b_n[kd] = 0;
                if (before == 0.0f)   // once per kind and stream; the panel shows it live
                {
                    char l[220];
                    snprintf(l, sizeof l, "[MGPU][BL1] blending costs %.3f ms on the neural card %s (%ux%u, mean of 300 frames).", mean,
                             kd == 1 ? "with the fine detail share" : "without the fine detail share", b.w, b.h);
                    mgpu::diag::info(l);
                }
            }
        }
        b_mark[parity] = fine ? 1 : 0;
        cl->EndQuery(b.qh, D3D12_QUERY_TYPE_TIMESTAMP, parity * 2u);
    }

    ID3D12DescriptorHeap *hs[1] = { b.heap };
    cl->SetDescriptorHeaps(1, hs);
    cl->SetComputeRootSignature(b.rs);
    cl->SetComputeRoot32BitConstants(1, 10, &k, 0);
    // The small picture is read-only in the second step even when it was not written: it is bound either way.
    if (fine)
    {
        move(cl, out, WRITE, READ);
        cl->SetPipelineState(b.broad);
        cl->SetComputeRootDescriptorTable(0, g);
        cl->Dispatch((k.lw + 7u) / 8u, (k.lh + 7u) / 8u, 1u);
        move(cl, out, READ, WRITE);
    }
    move(cl, b.low, WRITE, READ);
    g.ptr += (UINT64)3u * b.inc;
    cl->SetPipelineState(b.apply);
    cl->SetComputeRootDescriptorTable(0, g);
    cl->Dispatch((b.w + 7u) / 8u, (b.h + 7u) / 8u, 1u);
    D3D12_RESOURCE_BARRIER ub{};
    ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ub.UAV.pResource = out;
    cl->ResourceBarrier(1, &ub);
    move(cl, b.low, READ, WRITE);
    if (b.qh != nullptr)
    {
        cl->EndQuery(b.qh, D3D12_QUERY_TYPE_TIMESTAMP, parity * 2u + 1u);
        cl->ResolveQueryData(b.qh, D3D12_QUERY_TYPE_TIMESTAMP, parity * 2u, 2, b.rb, (UINT64)parity * 16u);
    }
    // Said once the settings have stood still for a moment, not on every step of a slider.
    auto same = [](const settings &x, const settings &y)
    { return x.on == y.on && x.amount == y.amount && x.detail == y.detail && x.brighten == y.brighten && x.darken == y.darken; };
    b_same = same(s, b_last) ? b_same + 1u : 0u;
    b_last = s;
    if (!same(s, b_logged) && b_same >= 60u)
    {
        b_logged = s;
        char l[300];
        snprintf(l, sizeof l, "[MGPU][BL1] blending runs: %u%% of DLSS 5's change is added to the game's picture, fine detail %u%%, "
                 "brighter %u%%, darker %u%% (%ux%u, %s). NrBlend=0 turns it off.", (unsigned)s.amount, (unsigned)s.detail,
                 (unsigned)s.brighten, (unsigned)s.darken, b.w, b.h, transfer == 2u ? "linear" : transfer == 1u ? "HDR10" : "SDR");
        mgpu::diag::info(l);
    }
    return true;
}

float cost_ms(bool fine) { return a_cost[fine ? 1 : 0].load(std::memory_order_relaxed); }

void release(bool keep)
{
    if (b_job != nullptr)   // still being made, or made and never used: no list knows it, whatever `keep` says
    {
        if (b_job->st.exchange(LEFT, std::memory_order_acq_rel) == DONE) { b_job->o.free_all(); delete b_job; }
        b_job = nullptr;
    }
    if (keep) b = objects{}; else b.free_all();
    b_ready = b_failed = false;
    b_mark[0] = b_mark[1] = -1; b_ms[0] = b_ms[1] = 0.0; b_n[0] = b_n[1] = 0;
    a_cost[0].store(0.0f, std::memory_order_relaxed); a_cost[1].store(0.0f, std::memory_order_relaxed);
    b_logged = b_last = settings{}; b_same = 0;
}
}   // namespace mgpu::nrblend
