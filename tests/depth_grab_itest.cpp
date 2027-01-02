// GD1 (LR277): depth_grab.cpp on a real D3D12 device. Windows (or Wine); not part of ctest, like the other itests.
//   cl /std:c++17 /EHsc /Isrc tests\depth_grab_itest.cpp src\depth_grab.cpp d3d12.lib dxgi.lib
// A depth buffer is cleared in two halves, handed over in the state a game gives its DLSS, and read back from our texture.
#include <d3d12.h>
#include <cmath>
#include <cstdio>
#include "depth_grab.hpp"
namespace mgpu { namespace diag { void info(const char *m) { std::printf("  %s\n", m); } void warn(const char *m) { std::printf("  W %s\n", m); } } }
namespace mgpu { namespace gpu1 { int ui_ini_read(const char *, int) { return 1; } bool ui_ini_write(const char *, int) { return true; } } }
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static ID3D12Device *dev; static ID3D12CommandQueue *q; static ID3D12CommandAllocator *al; static ID3D12GraphicsCommandList *cl;
static ID3D12Fence *fe; static UINT64 fv; static HANDLE ev;
static void run()
{
    CHECK(SUCCEEDED(cl->Close())); ID3D12CommandList *l = cl; q->ExecuteCommandLists(1, &l); q->Signal(fe, ++fv);
    fe->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, 10000); al->Reset(); cl->Reset(al, nullptr);
    CHECK(SUCCEEDED(dev->GetDeviceRemovedReason()));
}
static ID3D12Resource *tex(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS fl, D3D12_RESOURCE_STATES st)
{
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f; d.SampleDesc.Count = 1; d.Flags = fl;
    ID3D12Resource *r = nullptr; CHECK(SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, st, nullptr, IID_PPV_ARGS(&r)))); return r;
}
static float rd_at[4];
static void read(ID3D12Resource *t, UINT w, UINT h, const UINT (*p)[2], int n)   // t rests in COPY_SOURCE, as the stream expects
{
    const UINT pitch = (w * 4 + 255) & ~255u; D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK; D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = (UINT64)pitch * h; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource *b = nullptr; dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&b));
    D3D12_TEXTURE_COPY_LOCATION s{}, o{}; s.pResource = t; o.pResource = b; o.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    o.PlacedFootprint.Footprint = { DXGI_FORMAT_R32_FLOAT, w, h, 1, pitch }; cl->CopyTextureRegion(&o, 0, 0, 0, &s, nullptr); run();
    const unsigned char *m = nullptr; b->Map(0, nullptr, (void **)&m);
    for (int i = 0; i < n; ++i) rd_at[i] = *(const float *)(m + p[i][1] * pitch + p[i][0] * 4);
    b->Unmap(0, nullptr); b->Release();
}
static bool near_(float a, float b) { return std::fabs(a - b) < 1e-3f; }
// ReShade's two habits, imitated (LR280; LR277 to LR279 never took a map in a game because of the first):
// a resource's GetDevice answers with ReShade's wrapper of the device, and the game's list is a wrapper that gives the plain
// one only when asked for it. A wrapper here does what the add-on may ask of it; anything else ends the test.
static void stop() { std::printf("FAILED: something was asked of a wrapper\n"); std::fflush(stdout); ExitProcess(3); }
struct wrapper { void **vt; void *slots[80]; long refs = 1; wrapper() { for (void *&s : slots) s = (void *)&stop; vt = slots; } };
static wrapper w_dev, w_list; static int asked = 0;
static ULONG STDMETHODCALLTYPE w_add(wrapper *w) { return (ULONG)++w->refs; }
static ULONG STDMETHODCALLTYPE w_rel(wrapper *w) { return (ULONG)--w->refs; }
static LUID *STDMETHODCALLTYPE w_luid(wrapper *, LUID *r) { *r = dev->GetAdapterLuid(); return r; }
static D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE w_type(wrapper *) { return D3D12_COMMAND_LIST_TYPE_DIRECT; }
static HRESULT STDMETHODCALLTYPE w_qi(wrapper *, REFIID id, void **o)
{ const GUID u = { 0x7f2c9a11, 0x3b4e, 0x4d6a, { 0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42 } }; if (!IsEqualGUID(id, u)) stop(); cl->AddRef(); *o = cl; return S_OK; }
static HRESULT STDMETHODCALLTYPE w_getdev(ID3D12Resource *, REFIID, void **o) { ++asked; ++w_dev.refs; *o = &w_dev; return S_OK; }
static ID3D12GraphicsCommandList *wrap(ID3D12Resource *any)
{
    w_dev.slots[1] = (void *)&w_add; w_dev.slots[2] = (void *)&w_rel; w_dev.slots[43] = (void *)&w_luid;
    w_list.slots[0] = (void *)&w_qi; w_list.slots[1] = (void *)&w_add; w_list.slots[2] = (void *)&w_rel; w_list.slots[8] = (void *)&w_type;
    void **vt = *(void ***)any; DWORD old = 0; VirtualProtect(vt + 7, sizeof(void *), PAGE_READWRITE, &old); vt[7] = (void *)&w_getdev; VirtualProtect(vt + 7, sizeof(void *), old, &old);
    return (ID3D12GraphicsCommandList *)&w_list;
}
int main()
{
    CHECK(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))); if (dev == nullptr) return 1;
    D3D12_COMMAND_QUEUE_DESC qd{}; dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)); dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, nullptr, IID_PPV_ARGS(&cl)); dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fe)); ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; hd.NumDescriptors = 1; ID3D12DescriptorHeap *dh = nullptr; dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dh));
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dh->GetCPUDescriptorHandleForHeapStart();
    ID3D12Resource *pic = tex(1920, 1080, DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    const unsigned long long TAP = 0x1234;
    ID3D12GraphicsCommandList *const gl = wrap(pic);   // what the game hands its DLSS
    ID3D12Resource *const kick = tex(1280, 720, DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);   // only to have the objects made
    const D3D12_RESOURCE_STATES READ = (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);   // being made
    const DXGI_FORMAT F[4][2] = { { DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT }, { DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT },
                                  { DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT }, { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT } };
    unsigned long long got = TAP;
    for (int k = 0; k < 4; ++k)
    {
        ID3D12Resource *z = tex(1280, 720, F[k][0], D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{}; dv.Format = F[k][1]; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D; dev->CreateDepthStencilView(z, &dv, dsv);
        const float A = 0.25f + 0.1f * k, B = 0.75f; const D3D12_RECT left{ 0, 0, 640, 720 }, right{ 640, 0, 1280, 720 };
        cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, A, 0, 1, &left); cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, B, 0, 1, &right);
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition = { z, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_DEPTH_WRITE, READ };
        cl->ResourceBarrier(1, &b);
        for (int i = 0; i < 200 && k == 0; ++i)   // the builder's thread
        { const unsigned long long p = mgpu::depth_grab::pick(cl, pic, 0, false, TAP); CHECK(p == TAP); mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); got = mgpu::depth_grab::pick(cl, pic, 0, false, TAP); if (got != TAP) break; Sleep(50); }
        if (k != 0) { mgpu::depth_grab::on_evaluate(gl, z, true, 0, 0, 1280, 720, {}); got = mgpu::depth_grab::pick(cl, pic, 0, false, TAP); }
        CHECK(got != TAP); if (got == TAP) return 1;
        ID3D12Resource *t = (ID3D12Resource *)(uintptr_t)got; const D3D12_RESOURCE_DESC td = t->GetDesc();
        CHECK(td.Width == 1920 && td.Height == 1080 && td.Format == DXGI_FORMAT_R32_FLOAT);
        const UINT P[4][2] = { { 0, 0 }, { 957, 1079 }, { 963, 0 }, { 1919, 1079 } }; read(t, 1920, 1080, P, 4);
        std::printf("format %d: %.4f %.4f | %.4f %.4f\n", (int)F[k][0], rd_at[0], rd_at[1], rd_at[2], rd_at[3]);
        CHECK(near_(rd_at[0], A) && near_(rd_at[1], A) && near_(rd_at[2], B) && near_(rd_at[3], B));
        if (k == 0)
        {   // the named part only: the right half -> B everywhere
            mgpu::depth_grab::on_evaluate(gl, z, true, 640, 0, 640, 720, {}); got = mgpu::depth_grab::pick(cl, pic, 0, true, TAP); CHECK(got != TAP);
            read(t, 1920, 1080, P, 4); CHECK(near_(rd_at[0], B) && near_(rd_at[3], B));
            // SmallDepth: drawn into the corner; the frame in which the size changes takes the tap's
            const unsigned sdim = (1280u << 16) | 720u;
            mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic, sdim, false, TAP) == TAP);
            mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic, sdim, false, TAP) == got);
            const UINT S[4][2] = { { 0, 0 }, { 639, 719 }, { 640, 0 }, { 1279, 719 } }; read(t, 1920, 1080, S, 4);
            CHECK(near_(rd_at[0], A) && near_(rd_at[1], A) && near_(rd_at[2], B) && near_(rd_at[3], B));
            CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
            // what must not be taken; then DLSS stops
            mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == got);
            mgpu::depth_grab::on_evaluate(gl, z, true, 1000, 0, 640, 720, {}); mgpu::depth_grab::on_evaluate(gl, pic, false, 0, 0, 0, 0, {});
            CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == got); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
        }
        run(); z->Release();
    }
    // the picture's size changes: made again, the old one kept until nothing can use it
    ID3D12Resource *pic2 = tex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); mgpu::depth_grab::release(true);   // released while it is being made
    Sleep(1500); CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
    for (int i = 0; i < 400; ++i) CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) == TAP);
    {   // LR279: Ray Reconstruction with distances in an R32F texture, left 2, right 20; then the same called a depth buffer
        mgpu::depth_grab::release(true); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
        ID3D12Resource *z = tex(1280, 720, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_DESCRIPTOR_HEAP_DESC rh{}; rh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; rh.NumDescriptors = 1; ID3D12DescriptorHeap *vh = nullptr; dev->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&vh));
        dev->CreateRenderTargetView(z, nullptr, vh->GetCPUDescriptorHandleForHeapStart()); const D3D12_RECT left{ 0, 0, 640, 720 }, right{ 640, 0, 1280, 720 }; const float a[4] = { 2, 0, 0, 0 }, c[4] = { 20, 0, 0, 0 };
        cl->ClearRenderTargetView(vh->GetCPUDescriptorHandleForHeapStart(), a, 1, &left); cl->ClearRenderTargetView(vh->GetCPUDescriptorHandleForHeapStart(), c, 1, &right);
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition = { z, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE }; cl->ResourceBarrier(1, &b);
        const float m[16] = { 1,0,0,0, 0,2,0,0, 0,0,0,-1, 0,0,0.1f,0 }; const UINT P[4][2] = { { 0, 0 }, { 957, 1079 }, { 963, 0 }, { 1919, 1079 } };
        mgpu::depth_grab::about w; w.rr = true; w.said = 0; w.matrix = m;
        for (int i = 0; i < 130; ++i) { mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, w); got = mgpu::depth_grab::pick(cl, pic, 0, false, TAP); CHECK(got != TAP); run(); }
        read((ID3D12Resource *)(uintptr_t)got, 1920, 1080, P, 4); CHECK(near_(rd_at[0], 0.05f) && near_(rd_at[1], 0.05f) && near_(rd_at[2], 0.005f) && near_(rd_at[3], 0.005f));
        w.said = -1; w.matrix = nullptr; mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, w); read((ID3D12Resource *)(uintptr_t)got, 1920, 1080, P, 4); CHECK(near_(rd_at[0], 0.05f) && near_(rd_at[3], 0.005f));
        w.said = 1; mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, w); read((ID3D12Resource *)(uintptr_t)got, 1920, 1080, P, 4); CHECK(near_(rd_at[0], 2) && near_(rd_at[3], 20));
        z->Release(); vh->Release(); (void)mgpu::depth_grab::pick(cl, pic, 0, false, TAP); mgpu::depth_grab::release(true); CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
    }
    {   // LR281: automatic. A scene from the game: used. Flat while ReShade's shows a scene: ReShade's. A scene again: the game's. Both flat: no change.
        mgpu::depth_grab::release(true); mgpu::depth_grab::set_mode(2); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
        mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
        D3D12_DESCRIPTOR_HEAP_DESC rh{}; rh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; rh.NumDescriptors = 1; ID3D12DescriptorHeap *vh = nullptr; dev->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&vh));
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = vh->GetCPUDescriptorHandleForHeapStart();
        ID3D12Resource *t = tex(1920, 1080, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE); dev->CreateRenderTargetView(t, nullptr, rtv);
        ID3D12Resource *z = tex(1280, 720, DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, READ); dev->CreateDepthStencilView(z, nullptr, dsv);
        const auto tr = [&](ID3D12Resource *r, D3D12_RESOURCE_STATES x, D3D12_RESOURCE_STATES y) { D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, x, y }; cl->ResourceBarrier(1, &b); };
        bool stuck = false;
        const auto play = [&](bool game_scene, bool tap_scene, int frames) { unsigned long long g = 0; const D3D12_RECT zl{ 0, 0, 500, 720 }, tl{ 0, 0, 750, 1080 }; const float n0[4] = {}, n1[4] = { 0.2f, 0, 0, 0 };
            tr(z, READ, D3D12_RESOURCE_STATE_DEPTH_WRITE); cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0, 0, 0, nullptr); if (game_scene) cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.2f, 0, 1, &zl); tr(z, D3D12_RESOURCE_STATE_DEPTH_WRITE, READ);
            tr(t, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET); cl->ClearRenderTargetView(rtv, n0, 0, nullptr); if (tap_scene) cl->ClearRenderTargetView(rtv, n1, 1, &tl); tr(t, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (int i = 0; i < frames; ++i) { mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); g = mgpu::depth_grab::pick(cl, pic, 0, false, (unsigned long long)(uintptr_t)t, { true, fv, stuck ? 0ull : fe->GetCompletedValue() }); run(); } return g; };
        const unsigned long long T = (unsigned long long)(uintptr_t)t;
        CHECK(play(false, false, 200) != T);                      // a menu at the start: nothing decided
        CHECK(play(true, true, 200) != T); std::printf("  %s\n", mgpu::depth_grab::state());
        CHECK(play(false, false, 400) != T);                      // a menu
        CHECK(play(false, true, 60) != T); CHECK(play(false, true, 400) == T); std::printf("  %s\n", mgpu::depth_grab::state());
        CHECK(play(true, true, 200) != T);
        mgpu::depth_grab::set_mode(1); mgpu::depth_grab::set_mode(2);   // LR282: judged afresh, and nothing is read while the card is not done
        stuck = true; CHECK(play(false, true, 600) != T); stuck = false; CHECK(play(false, true, 300) == T);
        {   // not-a-number in the game's texture: seen although the map has zeros there
            ID3D12Resource *q2 = tex(1280, 720, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET); D3D12_CPU_DESCRIPTOR_HANDLE none_ = rtv; (void)none_;
            dev->CreateRenderTargetView(q2, nullptr, rtv); const D3D12_RECT a1{ 0, 0, 600, 720 }, a2{ 600, 0, 900, 720 }, a3{ 900, 0, 1280, 720 }; const float f1[4] = { 0.3f }, f2[4] = { 0.1f }, f3[4] = { std::nanf("") };
            cl->ClearRenderTargetView(rtv, f1, 1, &a1); cl->ClearRenderTargetView(rtv, f2, 1, &a2); cl->ClearRenderTargetView(rtv, f3, 1, &a3); tr(q2, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); run();
            mgpu::depth_grab::set_mode(1); mgpu::depth_grab::set_mode(2); unsigned long long g = 0;
            for (int i = 0; i < 300; ++i) { mgpu::depth_grab::on_evaluate(gl, q2, false, 0, 0, 0, 0, {}); g = mgpu::depth_grab::pick(cl, pic, 0, false, T, { true, fv, fe->GetCompletedValue() }); run(); }
            CHECK(g == T); dev->CreateRenderTargetView(t, nullptr, rtv); q2->Release(); CHECK(mgpu::depth_grab::changes() >= 4);
        }
        mgpu::depth_grab::set_mode(0); CHECK(play(true, true, 3) == T); mgpu::depth_grab::set_mode(1); CHECK(play(false, true, 400) != T);   // forced: no judging
        mgpu::depth_grab::release(true); run(); t->Release(); z->Release(); vh->Release();
        CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
    }
    {   // LR278: a new texture (the picture's size changed) is not used before a map is in it, however many the old one had
        ID3D12Resource *z = tex(1280, 720, DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition = { z, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_DEPTH_WRITE, READ };
        cl->ResourceBarrier(1, &b);
        for (int i = 0; i < 3; ++i) { mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic2, 0, false, TAP) != TAP); }
        CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP); mgpu::depth_grab::on_evaluate(gl, kick, false, 0, 0, 0, 0, {}); Sleep(1500);
        for (int i = 0; i < 5; ++i) CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
        mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) != TAP);
        // off and on again: the old map is not used
        mgpu::depth_grab::set_mode(0); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
        mgpu::depth_grab::set_mode(1); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);
        mgpu::depth_grab::on_evaluate(gl, z, false, 0, 0, 0, 0, {}); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) != TAP);
        mgpu::depth_grab::set_mode(0); mgpu::depth_grab::set_mode(1); CHECK(mgpu::depth_grab::pick(cl, pic, 0, false, TAP) == TAP);   // between two frames
        run(); z->Release();
    }
    mgpu::depth_grab::release(true); run();
    fe->Release(); cl->Release(); al->Release(); q->Release(); pic->Release(); pic2->Release(); dh->Release(); kick->Release();
    std::printf("ReShade's wrapper of the device answered %d times; references on the wrappers %ld %ld\n", asked, w_dev.refs, w_list.refs); CHECK(asked > 0 && w_dev.refs == 1 && w_list.refs == 1);
    const ULONG left = dev->Release(); std::printf("references left on the device: %lu\n", left); CHECK(left == 0);
    std::printf(bad ? "%d FAILED\n" : "depth_grab: all OK\n", bad); return bad != 0;
}
