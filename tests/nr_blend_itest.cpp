// BL1 (LR273, LR278): nr_blend.cpp on a real D3D12 device. Windows (or Wine); not part of ctest, like the other itests.
//   cl /std:c++17 /EHsc /Isrc tests\nr_blend_itest.cpp src\nr_blend.cpp d3d12.lib
#include <d3d12.h>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "nr_blend.hpp"
namespace mgpu { namespace diag { void info(const char *m) { std::printf("  %s\n", m); } void warn(const char *m) { std::printf("  W %s\n", m); } } }
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static ID3D12Device *dev; static ID3D12CommandQueue *q; static ID3D12CommandAllocator *al; static ID3D12GraphicsCommandList *cl; static ID3D12Fence *fe; static UINT64 fv; static HANDLE ev;
static void run() { CHECK(SUCCEEDED(cl->Close())); ID3D12CommandList *l = cl; q->ExecuteCommandLists(1, &l); q->Signal(fe, ++fv); fe->SetEventOnCompletion(fv, ev); WaitForSingleObject(ev, 10000); al->Reset(); cl->Reset(al, nullptr); CHECK(SUCCEEDED(dev->GetDeviceRemovedReason())); }
int main()
{
    using namespace mgpu::nrblend;
    CHECK(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))); if (dev == nullptr) return 1;
    D3D12_COMMAND_QUEUE_DESC qd{}; dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)); dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al));
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, nullptr, IID_PPV_ARGS(&cl)); dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fe)); ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const UINT W = 1280, H = 720; ID3D12Resource *t[2] = {}, *rb = nullptr; D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 2;
    ID3D12DescriptorHeap *hc = nullptr, *hg = nullptr; dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&hc)); hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE; dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&hg));
    const UINT inc = dev->GetDescriptorHandleIncrementSize(hd.Type); D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = W; d.Height = H; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (int i = 0; i < 2; ++i) { dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&t[i]));
        for (ID3D12DescriptorHeap *h : { hc, hg }) { D3D12_CPU_DESCRIPTOR_HANDLE c = h->GetCPUDescriptorHandleForHeapStart(); c.ptr += (SIZE_T)i * inc; dev->CreateUnorderedAccessView(t[i], nullptr, nullptr, c); } }
    hp.Type = D3D12_HEAP_TYPE_READBACK; const UINT pitch = (W * 8 + 255) & ~255u; D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = (UINT64)pitch * H; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb));
    const auto fill = [&](int i, float v) { const float c[4] = { v, v, v, 1 }; cl->SetDescriptorHeaps(1, &hg); D3D12_CPU_DESCRIPTOR_HANDLE a = hc->GetCPUDescriptorHandleForHeapStart(); D3D12_GPU_DESCRIPTOR_HANDLE g = hg->GetGPUDescriptorHandleForHeapStart(); a.ptr += (SIZE_T)i * inc; g.ptr += (UINT64)i * inc; cl->ClearUnorderedAccessViewFloat(g, a, t[i], c, 0, nullptr); };
    const auto tr = [&](ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) { D3D12_RESOURCE_BARRIER x{}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b }; cl->ResourceBarrier(1, &x); };
    const D3D12_RESOURCE_STATES UA = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, SR = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto half = [](unsigned short h) { const int e = (h >> 10) & 31, m = h & 1023; return e == 0 ? std::ldexp((float)m, -24) : std::ldexp((float)(m + 1024), e - 25); };
    unsigned par = 0;
    const auto frame = [&](const settings &s, float &mid) { set(s); fill(0, 0.25f); fill(1, 0.5f); tr(t[0], UA, SR); par ^= 1u; const bool r = apply(dev, cl, t[0], (int)d.Format, t[1], 2u, par, q); tr(t[0], SR, UA);
        tr(t[1], UA, D3D12_RESOURCE_STATE_COPY_SOURCE); D3D12_TEXTURE_COPY_LOCATION a{}, o{}; a.pResource = t[1]; o.pResource = rb; o.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; o.PlacedFootprint.Footprint = { d.Format, W, H, 1, pitch }; cl->CopyTextureRegion(&o, 0, 0, 0, &a, nullptr);
        tr(t[1], D3D12_RESOURCE_STATE_COPY_SOURCE, UA); run(); const unsigned char *m = nullptr; rb->Map(0, nullptr, (void **)&m); mid = half(*(const unsigned short *)(m + 360 * pitch + 640 * 8)); rb->Unmap(0, nullptr); return r; };
    const auto want = [](const settings &s) { const float c = std::log2(0.5f + 2.44e-4f) - std::log2(0.25f + 2.44e-4f); return (0.25f + 2.44e-4f) * std::exp2(shaped(s, c, c)) - 2.44e-4f; };
    settings fine; fine.on = true; fine.amount = 50; fine.detail = 60; settings plain = fine; plain.detail = 100; plain.brighten = 50;
    float v = 0; CHECK(!frame(fine, v)); CHECK(std::fabs(v - 0.5f) < 1e-3f);   // being made: the neural picture as it is
    int n = 1; while (!frame(fine, v) && n < 400) { ++n; Sleep(10); } std::printf("ready after %d frames\n", n); CHECK(n < 400);
    CHECK(std::fabs(v - want(fine)) < 4e-3f); std::printf("fine %.4f, by the rules %.4f\n", v, want(fine));
    for (int i = 0; i < 305; ++i) { CHECK(frame(fine, v)); } for (int i = 0; i < 305; ++i) { CHECK(frame(plain, v)); }
    std::printf("plain %.4f, by the rules %.4f\n", v, want(plain)); CHECK(std::fabs(v - want(plain)) < 4e-3f);
    CHECK(cost_ms(true) > 0.0f && cost_ms(false) > 0.0f);
    release(false); CHECK(cost_ms(true) == 0.0f);
    CHECK(!frame(fine, v)); release(false); CHECK(!frame(fine, v)); Sleep(2500); release(true); Sleep(200);   // released while made, and made but never used
    for (ID3D12Resource *r : t) r->Release(); rb->Release(); hc->Release(); hg->Release(); fe->Release(); cl->Release(); al->Release(); q->Release();
    const ULONG left = dev->Release(); std::printf("references left on the device: %lu\n", left); CHECK(left == 0);
    std::printf(bad ? "%d FAILED\n" : "nr_blend: all OK\n", bad); return bad != 0;
}
