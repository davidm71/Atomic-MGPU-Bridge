// depth_grab.cpp - GD1 (LR277). See depth_grab.hpp for what and why.
//
// Threads. on_evaluate: the game's render thread (or a worker of its). pick: the game's thread that ends the frame,
// under the stream's lock. release: teardown. The builder: a thread of ours that compiles the shader and makes the
// objects, so the game never waits for that. One mutex; the two frame paths only ever try it.

#include "d3dc.hpp"
#include "depth_grab.hpp"
#include "depth_source.hpp"
#include "depth_small.hpp"
#include "diag.hpp"
#include "gpu1_context.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace mgpu::depth_grab
{
namespace
{
namespace ds = mgpu::depth_source;
namespace sm = mgpu::depth_small;

const UINT SETS = 64u;                    // descriptor sets, one per map: far more than frames under way
const UINT PROBES = 5u;                   // pixels read for the log
const float PX[PROBES] = { 0.5f, 0.25f, 0.5f, 0.75f, 0.5f }, PY[PROBES] = { 0.1f, 0.5f, 0.5f, 0.5f, 0.9f };
const UINT LINES = 8u;                    // LR281: lines of each map looked at in automatic mode
const UINT ROW_MAX = 1024u;               // places looked at in a line, at most
const UINT TAIL = PROBES * 512u;          // in rb behind the pixels: 2 timestamps, then the 32 x 32 marks
const UINT MARKS = 32u * 32u;
const unsigned long long KEEP = 300ull;   // frames an old size's objects live on

struct objects
{
    ID3D12Device *dev = nullptr;
    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *pso = nullptr;
    ID3D12DescriptorHeap *heap = nullptr;
    ID3D12Resource *tex = nullptr;        // rests in COPY_SOURCE
    ID3D12Resource *rb = nullptr;         // LR279: a few pixels of it, now and then, for the log. Optional
    ID3D12Resource *look = nullptr;       // LR281: lines of both maps, read by the CPU. Optional
    ID3D12QueryHeap *qh = nullptr;        // and two timestamps. Optional
    ID3D12Resource *count = nullptr;      // LR282: 32 x 32 places of the game's own texture: 1 = no usable value there
    UINT64 freq = 0;
    UINT inc = 0, set = 0;
    unsigned w = 0, h = 0;
    unsigned long long retired = 0;
    void free_all()
    {
        if (tex != nullptr) tex->Release();
        if (rb != nullptr) rb->Release();
        if (look != nullptr) look->Release();
        if (qh != nullptr) qh->Release();
        if (count != nullptr) count->Release();
        if (heap != nullptr) heap->Release();
        if (pso != nullptr) pso->Release();
        if (rs != nullptr) rs->Release();
        if (dev != nullptr) dev->Release();
        *this = objects{};
    }
};

std::atomic<int> g_mode{ -1 };
std::mutex g_cs;
// under g_cs
objects g_o;
std::vector<objects> g_old;
ds::chooser g_choose;
unsigned g_gen = 0;                       // a builder that started before a release keeps nothing
bool g_building = false, g_failed = false;
unsigned g_fail_w = 0, g_fail_h = 0;
unsigned long long g_frames = 0, g_taken_at_pick = 0, g_used = 0, g_tapped = 0;
unsigned long long g_said_ms = 0, g_probe_at = 0;   // the map the pixels were read from, 0 none
int g_kind_said = -1;
// LR281
ds::decider g_decide;
unsigned long long g_look_at = 0, g_look_next = 30;   // the lines are there once this many frames are done, 0 none; when next (g_frames)
progress g_prog;                                      // as of the last frame handed over
std::atomic<bool> g_inverted{ true };
std::atomic<bool> g_rejudge{ false };                 // the mode was changed: start over
float g_invalid = -1.0f;                              // share of unusable values in the game's texture, < 0 not known
ds::reason g_reason = ds::reason::none;
float g_cover[2] = { -1.0f, -1.0f };                  // how much of the picture each map shows something in
unsigned long long g_src_ms[2] = { 0, 0 }, g_src_tick = 0; int g_src_now = -1;
std::atomic<unsigned> g_changes{ 0 };
float g_sample[2][LINES][ROW_MAX];
unsigned g_look_w = 0, g_look_h = 0; bool g_look_tap = false;
unsigned long long g_time_at = 0;
double g_ms = 0.0; unsigned g_ms_n = 0;
bool g_said_first = false;
// any thread
std::atomic<bool> g_ready{ false };
std::atomic<unsigned long long> g_want{ 0 };    // LR280: the picture's size (width << 32 | height), 0 until the first frame
std::atomic<unsigned long long> g_card{ 0 };    // and the card it is on (LUID)
std::atomic<unsigned long long> g_taken{ 0 };   // maps drawn into g_o.tex; written under g_cs
std::atomic<bool> g_was_off{ false };           // LR278: switched off since the last pick: what the texture holds is old
std::atomic<unsigned> g_region{ 0 }, g_drawn{ 0 }, g_src_size{ 0 }, g_src_fmt{ 0 };
std::atomic<bool> g_nearest{ false };
std::atomic<int> g_why{ 0 };                    // 0 none, 2 format / kind, 1 other card, 3 does not fit, 4 other kind of queue
std::atomic<int> g_state{ 0 };                  // 0 off, 1 waiting, 2 in use, 3 cannot (g_why), 4 objects failed

const char kHLSL[] = R"(
Texture2D<float> D : register(t0);
RWTexture2D<float> O : register(u0);
RWBuffer<uint> N : register(u1);
cbuffer C : register(b0) { uint2 org; uint2 part; uint2 dst; uint nearest; uint dist; float4 lens; float sgn; };
float at(int2 p)
{
    float v = D.Load(int3(int2(org) + clamp(p, int2(0, 0), int2(part) - 1), 0));
    if (dist != 0)
    {
        const float a = abs(v);
        const bool none = (asuint(v) & 0x7F800000u) == 0x7F800000u || !(a > 1e-6) || !(a < 1e30);
        return none ? saturate(lens.x / lens.z) : saturate((lens.x * sgn * a + lens.y) / (lens.z * sgn * a + lens.w));
    }
    return ((asuint(v) & 0x7F800000u) == 0x7F800000u) ? 0.0 : v;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dst.x || id.y >= dst.y) return;
    const float2 s = (float2(id.xy) + 0.5) * float2(part) / float2(dst);
    const uint2 cell = id.xy * 32u / dst;     // what the texture really held, before at() tidies it: one place in each of 32 x 32 cells
    if (id.x == cell.x * dst.x / 32u + dst.x / 64u && id.y == cell.y * dst.y / 32u + dst.y / 64u)
    {
        const float r = D.Load(int3(int2(org) + int2(s), 0));
        const uint e = asuint(r) & 0x7FFFFFFFu;
        const bool no = dist != 0 ? e > 0x7F800000u : (e >= 0x7F800000u || r < -0.001 || r > 1.001);
        N[cell.y * 32u + cell.x] = no ? 1u : 0u;
    }
    if (nearest != 0 || (part.x == dst.x && part.y == dst.y)) { O[id.xy] = at(int2(s)); return; }
    const float2 t = s - 0.5;
    const int2 a = int2(floor(t));
    const float2 f = t - float2(a);
    O[id.xy] = lerp(lerp(at(a), at(a + int2(1, 0)), f.x), lerp(at(a + int2(0, 1)), at(a + int2(1, 1)), f.x), f.y);
}
)";

inline UINT line_pitch(unsigned w) { return (w * 4u + 255u) & ~255u; }

HRESULT make(objects &o)
{
    pfn_d3dcompile_t cmp = mgpu::d3dcompile();
    ID3DBlob *cs = nullptr, *err = nullptr, *sig = nullptr;
    HRESULT hr = cmp != nullptr ? cmp(kHLSL, strlen(kHLSL), "gd1", nullptr, nullptr, "main", "cs_5_0", 0, 0, &cs, &err) : E_NOINTERFACE;
    if (FAILED(hr) && err != nullptr)
    {
        char l[400];
        snprintf(l, sizeof l, "[MGPU][GD1] shader: %.300s", (const char *)err->GetBufferPointer());
        mgpu::diag::warn(l);
    }
    if (err != nullptr) { err->Release(); err = nullptr; }
    if (SUCCEEDED(hr) && cs == nullptr) hr = E_FAIL;
    if (SUCCEEDED(hr))
    {
        D3D12_DESCRIPTOR_RANGE rng[2] = {};
        rng[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rng[0].NumDescriptors = 1;
        rng[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; rng[1].NumDescriptors = 2; rng[1].OffsetInDescriptorsFromTableStart = 1;
        D3D12_ROOT_PARAMETER rp[2] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[0].DescriptorTable.NumDescriptorRanges = 2; rp[0].DescriptorTable.pDescriptorRanges = rng;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp[1].Constants.Num32BitValues = 13;
        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 2; rsd.pParameters = rp;
        hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err);
        if (err != nullptr) { err->Release(); err = nullptr; }
    }
    if (SUCCEEDED(hr)) hr = o.dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&o.rs));
    if (sig != nullptr) sig->Release();
    if (SUCCEEDED(hr))
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = o.rs; pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
        hr = o.dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&o.pso));
    }
    if (cs != nullptr) cs->Release();
    if (SUCCEEDED(hr))
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = SETS * 3u; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = o.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&o.heap));
        o.inc = o.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    if (SUCCEEDED(hr))
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = o.w; d.Height = o.h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        hr = o.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, IID_PPV_ARGS(&o.tex));
        if (SUCCEEDED(hr))
        {
            D3D12_RESOURCE_DESC cd{};
            cd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; cd.Width = MARKS * 4u; cd.Height = 1; cd.DepthOrArraySize = 1; cd.MipLevels = 1;
            cd.SampleDesc.Count = 1; cd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            hr = o.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &cd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&o.count));   // starts at 0
        }
        if (SUCCEEDED(hr))
        {
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            d = D3D12_RESOURCE_DESC{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = TAIL + 16ull + MARKS * 4ull; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
            d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(o.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&o.rb)))) o.rb = nullptr;
            d.Width = (UINT64)line_pitch(o.w) * LINES * 2u;
            if (FAILED(o.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&o.look)))) o.look = nullptr;
            D3D12_QUERY_HEAP_DESC qd{}; qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 2;
            D3D12_COMMAND_QUEUE_DESC cq{};
            ID3D12CommandQueue *tq = nullptr;   // only asked how fast its clock runs
            if (SUCCEEDED(o.dev->CreateCommandQueue(&cq, IID_PPV_ARGS(&tq)))) { if (FAILED(tq->GetTimestampFrequency(&o.freq))) o.freq = 0; tq->Release(); }
            if (o.freq == 0 || o.rb == nullptr || FAILED(o.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&o.qh)))) o.qh = nullptr;
        }
    }
    return hr;
}

void rejudge()   // g_cs held
{
    g_decide = ds::decider{}; g_look_at = 0; g_look_next = g_frames + 30ull;
    g_invalid = -1.0f; g_reason = ds::reason::none; g_cover[0] = g_cover[1] = -1.0f;
}
// The lists of the frames up to now are all done when this many frames are. A game may have two more frames prepared.
unsigned long long finished_at() { return g_prog.handed + 3ull; }
bool is_done(unsigned long long at) { return g_prog.known && g_prog.done != ~0ull && g_prog.done >= at; }   // ~0: the device is gone

struct job { objects o; unsigned gen; HMODULE self; };
DWORD WINAPI builder(LPVOID p)
{
    job j = *(job *)p;
    delete (job *)p;
    const HRESULT hr = make(j.o);
    bool keep = false;
    {
        std::lock_guard<std::mutex> lk(g_cs);
        if (j.gen == g_gen)
        {
            g_building = false;
            if (SUCCEEDED(hr)) {
                // LR278: the count belongs to this texture. It used to run on, and the frame of grace then took a texture
                // nothing had been drawn into yet.
                g_o = j.o; keep = true; g_choose.clear(); g_taken_at_pick = 0; g_probe_at = 0; g_time_at = 0;
                rejudge();   // LR282: another texture, no old evidence
                g_taken.store(0ull, std::memory_order_relaxed); g_drawn.store(0u, std::memory_order_relaxed);
                g_ready.store(true, std::memory_order_release);
            }
            else { g_failed = true; g_fail_w = j.o.w; g_fail_h = j.o.h; g_state.store(4, std::memory_order_relaxed); }
        }
    }
    char l[260];
    if (SUCCEEDED(hr))
        snprintf(l, sizeof l, "[MGPU][GD1] ready to take the depth map at the game's own DLSS call, %ux%u.", j.o.w, j.o.h);
    else
        snprintf(l, sizeof l, "[MGPU][GD1] the depth pass could not be made (0x%08X): ReShade's depth map is used, as before.", (unsigned)hr);
    if (keep) mgpu::diag::info(l); else if (FAILED(hr)) mgpu::diag::warn(l);
    if (!keep) j.o.free_all();
    FreeLibraryAndExitThread(j.self, 0);
    return 0;
}

// g_cs held. The thread keeps this DLL loaded until its last act.
void build(ID3D12Device *dev, unsigned w, unsigned h)
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&builder, &self)) return;
    job *j = new (std::nothrow) job{};
    if (j == nullptr) { FreeLibrary(self); return; }
    j->o.dev = dev; dev->AddRef();
    j->o.w = w; j->o.h = h; j->gen = g_gen; j->self = self;
    HANDLE t = CreateThread(nullptr, 0, &builder, j, 0, nullptr);
    if (t == nullptr) { dev->Release(); delete j; FreeLibrary(self); g_failed = true; g_fail_w = w; g_fail_h = h; return; }
    CloseHandle(t);
    g_building = true; g_failed = false;
}

void cannot(int why)
{
    static std::atomic<int> said{ 0 };   // a game with two kinds of DLSS call could alternate
    if (g_why.exchange(why, std::memory_order_relaxed) == why || said.fetch_add(1, std::memory_order_relaxed) >= 6) return;
    mgpu::diag::info(why == 1 ? "[MGPU][GD1] the game runs its DLSS on another graphics card than the one with the picture: ReShade's depth map is used."
                   : why == 2 ? "[MGPU][GD1] the game's depth texture is of a kind this pass does not read: ReShade's depth map is used."
                   : why == 3 ? "[MGPU][GD1] the part of the depth texture the game names lies outside it: ReShade's depth map is used."
                              : "[MGPU][GD1] the game runs its DLSS on a compute queue, where its order with the picture is not known: ReShade's depth map is used.");
}

unsigned long long luid_of(ID3D12Device *d)
{
    const LUID l = d->GetAdapterLuid();
    return ((unsigned long long)(unsigned long)l.HighPart << 32) | l.LowPart;
}

// ReShade wraps the game's command list, and its wrapper takes only descriptor heaps it has wrapped itself. Ours are
// the plain ones, so the plain list is needed too. {7F2C9A11-...}: ReShade's own question for it (6.8 and later); an
// object that is not wrapped does not know it. An older ReShade does not either, but its wrapper then names its wrapped
// device, which is not ours, and nothing is recorded.
const GUID kUnwrap = { 0x7f2c9a11, 0x3b4e, 0x4d6a, { 0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42 } };
ID3D12GraphicsCommandList *plain(ID3D12GraphicsCommandList *cl)   // the caller releases it
{
    cl->AddRef();
    for (int i = 0; i < 4; ++i)
    {
        IUnknown *u = nullptr;
        if (FAILED(cl->QueryInterface(kUnwrap, reinterpret_cast<void **>(&u))) || u == nullptr) return cl;
        ID3D12GraphicsCommandList *n = static_cast<ID3D12GraphicsCommandList *>(u);
        cl->Release();
        cl = n;
    }
    return cl;
}
} // namespace

int mode()
{
    int v = g_mode.load(std::memory_order_relaxed);
    if (v < 0) { v = mgpu::gpu1::ui_ini_read("DepthGrabFromDLSS", 2); if (v != 0 && v != 1) v = 2; g_mode.store(v, std::memory_order_relaxed); }
    return v;
}

void set_mode(int v)
{
    if (v != 0 && v != 1) v = 2;
    if (v == 0) g_was_off.store(true, std::memory_order_relaxed);
    if (g_mode.exchange(v, std::memory_order_relaxed) == v) return;
    g_rejudge.store(true, std::memory_order_relaxed);
    (void)mgpu::gpu1::ui_ini_write("DepthGrabFromDLSS", v);
    mgpu::diag::info(v == 2 ? "[MGPU][GD1] DepthGrabFromDLSS=2 from the panel: automatic - the game's own depth map while it is good, else ReShade's."
                   : v == 1 ? "[MGPU][GD1] DepthGrabFromDLSS=1 from the panel: the depth map is taken at the game's own DLSS call."
                            : "[MGPU][GD1] DepthGrabFromDLSS=0 from the panel: the depth map comes from ReShade, as before.");
}

void on_evaluate(ID3D12GraphicsCommandList *cl, ID3D12Resource *depth, bool told,
                 unsigned x, unsigned y, unsigned w, unsigned h, const about &what)
{
    if (mode() == 0 || cl == nullptr || depth == nullptr || g_want.load(std::memory_order_acquire) == 0ull) return;
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) { cannot(4); return; }   // another queue: no order with the copy
    const D3D12_RESOURCE_DESC d = depth->GetDesc();
    const unsigned fmt = ds::read_format((unsigned)d.Format);
    if (fmt == 0u || d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.DepthOrArraySize != 1 || d.SampleDesc.Count != 1 ||
        (d.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) { cannot(2); return; }
    ds::rect r;
    if (!ds::part((unsigned)d.Width, d.Height, told, ds::rect{ x, y, w, h }, r)) { cannot(3); return; }

    std::unique_lock<std::mutex> lk(g_cs, std::try_to_lock);
    if (!lk.owns_lock()) return;
    const bool have = g_ready.load(std::memory_order_relaxed) && g_o.tex != nullptr;
    const unsigned long long want = g_want.load(std::memory_order_relaxed);
    const unsigned ww = (unsigned)(want >> 32), wh = (unsigned)want;
    if (!have && (g_building || (g_failed && g_fail_w == ww && g_fail_h == wh))) return;
    ID3D12GraphicsCommandList *n = plain(cl);
    ID3D12Device *dev = nullptr;
    if (FAILED(n->GetDevice(IID_PPV_ARGS(&dev))) || dev == nullptr) { n->Release(); return; }
    // LR280: the objects are made on the device of the very list they are used on. They were made on the picture's, and a
    // resource's GetDevice is answered by ReShade with its wrapper: never the same as the plain list's, so nothing was taken.
    if (!have)
    {
        if (luid_of(dev) == g_card.load(std::memory_order_relaxed)) build(dev, ww, wh); else cannot(1);
        dev->Release(); n->Release();
        return;
    }
    const bool ours = dev == g_o.dev;
    dev->Release();
    if (!ours) { n->Release(); cannot(1); return; }

    g_inverted.store(what.inverted, std::memory_order_relaxed);
    const sm::dims full{ g_o.w, g_o.h };
    const unsigned region = g_region.load(std::memory_order_relaxed);
    const sm::dims out = sm::copy_size(sm::unpack(region), full);

    const bool dist = ds::distances(what.rr, what.said, (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 || ds::depth_only((unsigned)d.Format));
    const ds::lens ln = dist ? ds::from_matrix(what.matrix, what.inverted) : ds::lens{};
    const int kind = (what.rr ? 1 : 0) + (dist ? 2 : 0) + (ln.game ? 4 : 0);
    if (kind != g_kind_said)
    {
        g_kind_said = kind;
        char l[420];
        snprintf(l, sizeof l, "[MGPU][GD1] the game's depth is %s | %s, told NVIDIA: %s, format %u, %s | %s%.5g %.5g %.5g %.5g.",
                 dist ? "distances, turned back into a depth buffer" : "a depth buffer, taken as it is",
                 what.rr ? "Ray Reconstruction" : "DLSS", what.said == 1 ? "depth buffer" : what.said == 0 ? "distances" : "nothing",
                 (unsigned)d.Format, (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 ? "depth-tested" : "not depth-tested",
                 !dist ? "camera not needed " : ln.game ? "the game's camera " : what.matrix != nullptr ? "the game's camera matrix is not usable, a stand-in " : "no camera matrix, a stand-in ",
                 (double)ln.a, (double)ln.b, (double)ln.c, (double)ln.d);
        mgpu::diag::info(l);
    }

    const UINT set = g_o.set; g_o.set = (g_o.set + 1u) % SETS;
    D3D12_CPU_DESCRIPTOR_HANDLE ch = g_o.heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gh = g_o.heap->GetGPUDescriptorHandleForHeapStart();
    ch.ptr += (SIZE_T)set * 3u * g_o.inc; gh.ptr += (UINT64)set * 3u * g_o.inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = (DXGI_FORMAT)fmt; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
    g_o.dev->CreateShaderResourceView(depth, &sv, ch);
    ch.ptr += g_o.inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.Format = DXGI_FORMAT_R32_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_o.dev->CreateUnorderedAccessView(g_o.tex, nullptr, &uv, ch);
    ch.ptr += g_o.inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC mv{};
    mv.Format = DXGI_FORMAT_R32_UINT; mv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; mv.Buffer.NumElements = MARKS;
    g_o.dev->CreateUnorderedAccessView(g_o.count, nullptr, &mv, ch);

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = g_o.tex; b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE; b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    // LR281: what it costs the game's card, measured on one map at a time
    bool timing = false;
    if (g_o.rb != nullptr && g_prog.known)
    {
        if (g_time_at != 0 && is_done(g_time_at))
        {
            const D3D12_RANGE rr{ TAIL, TAIL + 16u + MARKS * 4u }, none{ 0, 0 };
            unsigned char *m = nullptr;
            if (SUCCEEDED(g_o.rb->Map(0, &rr, reinterpret_cast<void **>(&m))) && m != nullptr)
            {
                unsigned long long t[2] = {};
                unsigned cn = 0;
                memcpy(t, m + TAIL, sizeof t);
                const unsigned *mk = reinterpret_cast<const unsigned *>(m + TAIL + 16u);
                for (UINT i = 0; i < MARKS; ++i) cn += mk[i] != 0u ? 1u : 0u;
                g_o.rb->Unmap(0, &none);
                const double ms = g_o.freq != 0 && t[1] > t[0] ? (double)(t[1] - t[0]) * 1000.0 / (double)g_o.freq : -1.0;
                if (g_o.qh != nullptr && ms >= 0.0 && ms < 100.0) { g_ms += ms; ++g_ms_n; }
                g_invalid = (float)cn / (float)MARKS;
            }
            g_time_at = 0;
        }
        if (g_time_at == 0) timing = true;
        if (timing && g_o.qh != nullptr) n->EndQuery(g_o.qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    }
    n->ResourceBarrier(1, &b);
    n->SetDescriptorHeaps(1, &g_o.heap);
    n->SetComputeRootSignature(g_o.rs);
    n->SetPipelineState(g_o.pso);
    n->SetComputeRootDescriptorTable(0, gh);
    struct { UINT u[8]; float f[5]; } c = { { r.x, r.y, r.w, r.h, out.w, out.h, g_nearest.load(std::memory_order_relaxed) ? 1u : 0u, dist ? 1u : 0u },
                                            { ln.a, ln.b, ln.c, ln.d, ln.sign } };
    static_assert(sizeof c == 52, "13 root constants");
    n->SetComputeRoot32BitConstants(1, 13, &c, 0);
    n->Dispatch((out.w + 7u) / 8u, (out.h + 7u) / 8u, 1);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    n->ResourceBarrier(1, &b);
    if (timing)
    {
        if (g_o.qh != nullptr)
        {
            n->EndQuery(g_o.qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            n->ResolveQueryData(g_o.qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, g_o.rb, TAIL);
        }
        D3D12_RESOURCE_BARRIER cb{};
        cb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        cb.Transition.pResource = g_o.count; cb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cb.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; cb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        n->ResourceBarrier(1, &cb);
        n->CopyBufferRegion(g_o.rb, TAIL + 16ull, g_o.count, 0, MARKS * 4ull);
        cb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE; cb.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        n->ResourceBarrier(1, &cb);
        g_time_at = finished_at();
    }
    if (g_o.rb != nullptr)   // five pixels for the log: at the 60th map, then every 1200th (30 s at 40 frames a second)
    {
        const unsigned long long no = g_taken.load(std::memory_order_relaxed) + 1ull;
        if (g_probe_at != 0 && is_done(g_probe_at))
        {
            float v[PROBES] = {}; unsigned char *m = nullptr; const D3D12_RANGE none{ 0, 0 };
            if (SUCCEEDED(g_o.rb->Map(0, nullptr, reinterpret_cast<void **>(&m))) && m != nullptr)
            {
                for (UINT i = 0; i < PROBES; ++i) memcpy(&v[i], m + i * 512u, 4);
                g_o.rb->Unmap(0, &none);
                char l[260];
                snprintf(l, sizeof l, "[MGPU][GD1] the map now (1 = near with a reversed depth): top %.5f | left %.5f, middle %.5f, right %.5f | bottom %.5f.",
                         (double)v[0], (double)v[1], (double)v[2], (double)v[3], (double)v[4]);
                mgpu::diag::info(l);
            }
            g_probe_at = 0;
        }
        else if (g_probe_at == 0 && g_prog.known && no % 1200ull == 60ull)
        {
            D3D12_TEXTURE_COPY_LOCATION s{}, t{};
            s.pResource = g_o.tex; s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            t.pResource = g_o.rb; t.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            t.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT; t.PlacedFootprint.Footprint.Width = 1; t.PlacedFootprint.Footprint.Height = 1;
            t.PlacedFootprint.Footprint.Depth = 1; t.PlacedFootprint.Footprint.RowPitch = 256;
            for (UINT i = 0; i < PROBES; ++i)
            {
                const UINT px = (UINT)((float)out.w * PX[i]), py = (UINT)((float)out.h * PY[i]);
                const D3D12_BOX bx{ px, py, 0, px + 1u, py + 1u, 1 };
                t.PlacedFootprint.Offset = i * 512ull;
                n->CopyTextureRegion(&t, 0, 0, 0, &s, &bx);
            }
            g_probe_at = finished_at();
        }
    }
    n->Release();

    g_drawn.store(sm::pack(out), std::memory_order_relaxed);
    g_src_size.store((r.w << 16) | (r.h & 0xFFFFu), std::memory_order_relaxed);
    g_src_fmt.store((unsigned)d.Format, std::memory_order_relaxed);
    g_why.store(0, std::memory_order_relaxed);
    g_taken.fetch_add(1ull, std::memory_order_release);
}

namespace
{
const char *said(ds::reason r)
{
    return r == ds::reason::values ? "values no depth buffer has" : r == ds::reason::empty ? "one value nearly everywhere"
         : r == ds::reason::parts ? "parts missing that ReShade's map shows" : "none";
}

// LR281, g_cs held. Reads the lines the card has finished copying and decides.
void judge()
{
    unsigned char *m = nullptr;
    const D3D12_RANGE none{ 0, 0 };
    const UINT pitch = line_pitch(g_o.w);
    if (FAILED(g_o.look->Map(0, nullptr, reinterpret_cast<void **>(&m))) || m == nullptr) return;
    const UINT step = g_look_w / 8u > ROW_MAX ? g_look_w / ROW_MAX + 1u : 8u, cols = g_look_w / step;
    const UINT maps = g_look_tap ? 2u : 1u;
    for (UINT k = 0; k < maps; ++k)
        for (UINT y = 0; y < LINES; ++y)
            for (UINT x = 0; x < cols; ++x) memcpy(&g_sample[k][y][x], m + (k * LINES + y) * pitch + (x * step + step / 2u) * 4u, 4);
    g_o.look->Unmap(0, &none);

    const float end = g_inverted.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    ds::look a[2] = { ds::look(end), ds::look(end) };
    for (UINT k = 0; k < maps; ++k)
    {
        for (UINT y = 0; y < LINES; ++y) for (UINT x = 0; x < cols; ++x) a[k].add(g_sample[k][y][x]);
        for (UINT y = 0; y < LINES; ++y) for (UINT x = 0; x < cols; ++x) a[k].again(g_sample[k][y][x]);
    }
    ds::both c;
    const auto apart = [](float p, float q) { return p > q * 1.1f || q > p * 1.1f; };
    if (g_look_tap)
        for (UINT y = 0; y < LINES; ++y)
            for (UINT x = 0; x < cols; ++x)
            {
                const float g = g_sample[0][y][x], r = g_sample[1][y][x];
                if (!ds::look::usable(r) || a[1].is_far(r)) continue;
                ++c.shown;
                if (!ds::look::usable(g) || a[0].is_far(g)) { ++c.missing; continue; }
                const UINT x2 = (x + cols / 3u) % cols;
                const float g2 = g_sample[0][y][x2], r2 = g_sample[1][y][x2];
                if (ds::look::usable(g2) && ds::look::usable(r2) && !a[0].is_far(g2) && !a[1].is_far(r2) && apart(g, g2) && apart(r, r2))
                { ++c.pairs; if ((g > g2) == (r > r2)) ++c.agree; }
            }
    g_cover[0] = a[0].covered(); g_cover[1] = g_look_tap ? a[1].covered() : -1.0f;

    ds::reason why = ds::reason::none;
    const ds::verdict vd = ds::judge_map(a[0], g_invalid, g_look_tap ? &a[1] : nullptr, &c, &why);
    const bool first = vd == ds::verdict::good && !g_decide.seen_good;
    const bool changed = g_decide.add(vd);
    if (changed && g_decide.rejected) g_reason = why;
    g_look_next = g_frames + (vd == ds::verdict::good ? 90ull : 25ull);   // settled: a look every 3 s at 40 frames a second
    if (!first && !changed) return;
    char l[560], r[200];
    if (g_look_tap) snprintf(r, sizeof r, "ReShade's: %.5f to %.5f, shows something in %.0f%%, %.1f%% unusable; same order %.0f%% of %u places compared, missing in the game's %.0f%%",
                             (double)a[1].lo, (double)a[1].hi, 100.0 * a[1].covered(), 100.0 * a[1].bad / (a[1].n != 0u ? a[1].n : 1u),
                             c.pairs != 0u ? 100.0 * c.agree / c.pairs : 0.0, c.pairs, 100.0 * c.holes());
    else snprintf(r, sizeof r, "ReShade's: none to compare");
    snprintf(l, sizeof l, "[MGPU][GD1] automatic: %s%s%s | the game's: %.5f to %.5f, shows something in %.0f%%, %.1f%% unusable | %s.",
             g_decide.rejected ? "the game's own depth map is not usable (" : changed ? "the game's own depth map is good again and is used"
                                                                                    : "the game's own depth map is good and is used",
             g_decide.rejected ? said(why) : "", g_decide.rejected ? "), ReShade's is used" : "",
             (double)a[0].lo, (double)a[0].hi, 100.0 * a[0].covered(), 100.0 * (g_invalid >= 0.0f ? g_invalid : 0.0f), r);
    mgpu::diag::info(l);
}

void copy_lines(ID3D12GraphicsCommandList *list, ID3D12Resource *from, UINT first, sm::dims d)
{
    const UINT pitch = line_pitch(g_o.w);
    D3D12_TEXTURE_COPY_LOCATION s{}, t{};
    s.pResource = from; s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    t.pResource = g_o.look; t.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    t.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT; t.PlacedFootprint.Footprint.Width = d.w; t.PlacedFootprint.Footprint.Depth = 1;
    t.PlacedFootprint.Footprint.RowPitch = pitch;
    // One footprint of LINES lines per map: its start must be a multiple of 512, a line's need not.
    t.PlacedFootprint.Offset = (UINT64)first * pitch; t.PlacedFootprint.Footprint.Height = LINES;
    for (UINT y = 0; y < LINES; ++y)
    {
        const UINT at = d.h * (y + 1u) / (LINES + 1u);
        const D3D12_BOX bx{ 0, at, 0, d.w, at + 1u, 1 };
        list->CopyTextureRegion(&t, 0, y, 0, &s, &bx);
    }
}
} // namespace

unsigned long long pick(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, unsigned region, bool nearest, unsigned long long tap,
                        const progress &card)
{
    const int md = mode();
    if (md == 0 || picture == nullptr)
    {
        g_state.store(0, std::memory_order_relaxed);
        return tap;
    }
    g_region.store(region, std::memory_order_relaxed);
    g_nearest.store(nearest, std::memory_order_relaxed);
    std::unique_lock<std::mutex> lk(g_cs, std::try_to_lock);
    if (!lk.owns_lock()) return tap;
    ++g_frames;
    g_prog = card;
    if (g_rejudge.exchange(false, std::memory_order_relaxed)) rejudge();   // LR282
    for (size_t i = 0; i < g_old.size();)
        if (g_frames - g_old[i].retired > KEEP) { g_old[i].free_all(); g_old.erase(g_old.begin() + (ptrdiff_t)i); }
        else ++i;

    const D3D12_RESOURCE_DESC pd = picture->GetDesc();
    const unsigned w = (unsigned)pd.Width, h = pd.Height;
    if (g_o.tex != nullptr && (g_o.w != w || g_o.h != h))
    {
        g_ready.store(false, std::memory_order_relaxed);
        g_o.retired = g_frames;
        g_choose.clear();
        g_old.push_back(g_o);
        g_o = objects{};
    }
    const unsigned long long want_now = ((unsigned long long)w << 32) | h;
    if (g_want.load(std::memory_order_relaxed) != want_now)
    {
        ID3D12Device *dev = nullptr;   // ReShade's wrapper or the plain one: only asked which card it is
        if (SUCCEEDED(picture->GetDevice(IID_PPV_ARGS(&dev))) && dev != nullptr)
        {
            g_card.store(luid_of(dev), std::memory_order_relaxed);
            g_want.store(want_now, std::memory_order_release);   // the game's next DLSS call has the objects made
            dev->Release();
        }
    }
    if (g_o.tex == nullptr)
    {
        g_state.store(g_failed ? 4 : g_why.load(std::memory_order_relaxed) != 0 ? 3 : 1, std::memory_order_relaxed);
        return tap;
    }

    const unsigned long long taken = g_taken.load(std::memory_order_acquire);
    const sm::dims want = sm::copy_size(sm::unpack(region), sm::dims{ w, h });
    if (g_was_off.exchange(false, std::memory_order_relaxed)) g_choose.stale(taken);
    const bool fresh = g_choose.frame(taken, g_drawn.load(std::memory_order_relaxed) == sm::pack(want));
    if (md == 2 && g_o.look != nullptr && list != nullptr)   // LR281
    {
        if (g_look_at != 0)
        {
            if (is_done(g_look_at)) { g_look_at = 0; judge(); }   // not yet: another time
        }
        else if (fresh && g_prog.known && g_frames >= g_look_next)
        {
            ID3D12Resource *const tr = reinterpret_cast<ID3D12Resource *>((uintptr_t)tap);
            g_look_tap = false;
            if (tr != nullptr)
            {
                const D3D12_RESOURCE_DESC td = tr->GetDesc();
                g_look_tap = td.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && td.Width == w && td.Height == h && td.SampleDesc.Count == 1 &&
                             (td.Format == DXGI_FORMAT_R32_FLOAT || td.Format == DXGI_FORMAT_R32_TYPELESS);
            }
            copy_lines(list, g_o.tex, 0, want);
            if (g_look_tap) copy_lines(list, tr, LINES, want);
            g_look_w = want.w; g_look_h = want.h; g_look_at = finished_at();
        }
    }
    const bool use = fresh && !(md == 2 && g_decide.rejected);
    g_taken_at_pick = taken;
    if (use) ++g_used; else ++g_tapped;
    const unsigned long long now = GetTickCount64();
    if (g_src_now >= 0 && now - g_src_tick < 1000ull) g_src_ms[g_src_now] += now - g_src_tick;
    if (g_src_now >= 0 && g_src_now != (use ? 1 : 0)) g_changes.fetch_add(1u, std::memory_order_relaxed);
    g_src_now = use ? 1 : 0; g_src_tick = now;
    g_state.store(use ? (md == 2 ? 5 : 2) : fresh ? 6 : g_why.load(std::memory_order_relaxed) != 0 ? 3 : 1, std::memory_order_relaxed);

    if ((use && !g_said_first) || (g_said_first && now - g_said_ms >= 30000ull))
    {
        g_said_first = true; g_said_ms = now;
        const unsigned sz = g_src_size.load(std::memory_order_relaxed);
        char l[620], cost[60] = "", cov[190] = "";
        if (g_ms_n != 0u) snprintf(cost, sizeof cost, " | takes %.3f ms on the game's card", g_ms / g_ms_n);
        if (g_cover[0] >= 0.0f)
        {
            char inv[40] = "not known", rs[24] = "not known";
            if (g_invalid >= 0.0f) snprintf(inv, sizeof inv, "%.1f%%", 100.0 * g_invalid);
            if (g_cover[1] >= 0.0f) snprintf(rs, sizeof rs, "%.0f%%", 100.0 * g_cover[1]);
            snprintf(cov, sizeof cov, " | shows something in %.0f%% of the picture (ReShade's %s), unusable values in the game's texture %s",
                     100.0 * g_cover[0], rs, inv);
        }
        snprintf(l, sizeof l, "[MGPU][GD1] depth map from the game's own DLSS call: the game's %ux%u (format %u), sent as %ux%u | "
                 "frames with it %llu, with ReShade's %llu (%.0f s and %.0f s, %u change(s), last rejection: %s)%s%s.", sz >> 16, sz & 0xFFFFu, g_src_fmt.load(std::memory_order_relaxed),
                 want.w, want.h, g_used, g_tapped, g_src_ms[1] / 1000.0, g_src_ms[0] / 1000.0,
                 g_changes.load(std::memory_order_relaxed), said(g_reason), cov, cost);
        mgpu::diag::info(l);
    }
    return use ? (unsigned long long)(uintptr_t)g_o.tex : tap;
}

void release(bool gpu_done)
{
    std::lock_guard<std::mutex> lk(g_cs);
    ++g_gen;                                  // a builder under way frees what it makes itself
    g_ready.store(false, std::memory_order_relaxed);
    g_want.store(0ull, std::memory_order_relaxed);
    // A map recorded after the last frame handed over is not covered by what the caller waited for.
    const bool free_it = gpu_done && g_taken.load(std::memory_order_acquire) == g_taken_at_pick;
    if (g_o.tex != nullptr && !free_it)
        mgpu::diag::info("[MGPU][GD1] teardown: the game's card may still be drawing the depth map - its texture is left to Windows.");
    if (free_it) { g_o.free_all(); for (objects &o : g_old) o.free_all(); }
    g_o = objects{};
    g_old.clear();
    g_building = false; g_failed = false; g_probe_at = 0; g_kind_said = -1;
    g_choose.clear();
    g_taken.store(0ull, std::memory_order_relaxed); g_drawn.store(0u, std::memory_order_relaxed); g_taken_at_pick = 0;
    g_said_first = false; g_used = g_tapped = 0;
    rejudge(); g_prog = progress{}; g_src_now = -1; g_src_ms[0] = g_src_ms[1] = 0; g_time_at = 0; g_ms = 0.0; g_ms_n = 0;
    g_why.store(0, std::memory_order_relaxed);
    g_state.store(0, std::memory_order_relaxed);
}

unsigned changes() { return g_changes.load(std::memory_order_relaxed); }

const char *state()
{
    switch (g_state.load(std::memory_order_relaxed))
    {
    case 1: return "Waiting for the game's DLSS. ReShade's depth is used until then.";
    case 2: return "In use: taken at the game's DLSS call.";
    case 5: return "Automatic: the game's own depth map, taken at its DLSS call.";
    case 6: return "Automatic: ReShade's depth map, the game's own is not usable.";
    case 3: return "Not possible in this game (see the log, [GD1]). ReShade's depth is used.";
    case 4: return "Could not be set up (see the log, [GD1]). ReShade's depth is used.";
    }
    return "";
}
} // namespace mgpu::depth_grab
