// dred.cpp - GC1 (LR175). See dred.hpp.
#include "dred.hpp"
#include "diag.hpp"

#include <windows.h>
#include <d3d12.h>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace mgpu { namespace dred {
namespace {

std::atomic<bool> g_on{false};
std::atomic<bool> g_tried{false};
std::atomic<bool> g_reported{false};

const char *op_name(D3D12_AUTO_BREADCRUMB_OP op)
{
    static const char *const k[] = {
        "SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced",
        "ExecuteIndirect", "Dispatch", "CopyBufferRegion", "CopyTextureRegion", "CopyResource",
        "CopyTiles", "ResolveSubresource", "ClearRenderTargetView", "ClearUnorderedAccessView",
        "ClearDepthStencilView", "ResourceBarrier", "ExecuteBundle", "Present", "ResolveQueryData",
        "BeginSubmission", "EndSubmission" };
    const unsigned i = (unsigned)op;
    return i < sizeof k / sizeof k[0] ? k[i] : nullptr;
}

void narrow(const wchar_t *w, const char *a, char *out, size_t n)
{
    out[0] = '\0';
    if (a != nullptr && a[0] != '\0') { snprintf(out, n, "%s", a); return; }
    if (w != nullptr && w[0] != L'\0')
    {
        if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, nullptr, nullptr) <= 0) out[0] = '\0';
        return;
    }
    snprintf(out, n, "(unnamed)");
}

void alloc_list(const char *what, const D3D12_DRED_ALLOCATION_NODE *node)
{
    unsigned n = 0;
    for (; node != nullptr && n < 16; node = node->pNext, ++n)
    {
        char nm[160], l[300];
        narrow(node->ObjectNameW, node->ObjectNameA, nm, sizeof nm);
        snprintf(l, sizeof l, "[MGPU][GC1]   %s allocation: %s (type %u)", what, nm, (unsigned)node->AllocationType);
        mgpu::diag::error(l);
    }
    if (n == 0)
    {
        char l[160];
        snprintf(l, sizeof l, "[MGPU][GC1]   %s allocations at that address: none", what);
        mgpu::diag::error(l);
    }
}

} // namespace

void enable_if_asked(bool asked)
{
    if (!asked || g_tried.exchange(true)) return;
    ID3D12DeviceRemovedExtendedDataSettings *s = nullptr;
    const HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&s));
    if (SUCCEEDED(hr) && s != nullptr)
    {
        s->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        s->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        s->Release();
        g_on.store(true);
        mgpu::diag::info("[MGPU][GC1] crash recorder ON (GpuCrashInfo=1): Direct3D's Device Removed Extended "
                         "Data records the GPU work and any page fault, so a driver reset is explained in this "
                         "log. It costs a little GPU time - turn it off when not chasing a crash.");
    }
    else
    {
        char l[200];
        snprintf(l, sizeof l, "[MGPU][GC1] crash recorder NOT available (0x%08X) - this Windows / driver does "
                 "not offer Device Removed Extended Data.", (unsigned)hr);
        mgpu::diag::warn(l);
    }
}

bool on() { return g_on.load(std::memory_order_relaxed); }

void name(ID3D12Object *obj, const wchar_t *label)
{
    if (obj != nullptr && label != nullptr && on()) obj->SetName(label);
}

void report(ID3D12Device *dev, const char *who)
{
    if (dev == nullptr || !on() || g_reported.exchange(true)) return;
    char l[400];
    ID3D12DeviceRemovedExtendedData *d = nullptr;
    HRESULT hr = dev->QueryInterface(IID_PPV_ARGS(&d));
    if (FAILED(hr) || d == nullptr)
    {
        snprintf(l, sizeof l, "[MGPU][GC1] %s: no crash data on this device (0x%08X).", who ? who : "device", (unsigned)hr);
        mgpu::diag::warn(l);
        return;
    }
    snprintf(l, sizeof l, "[MGPU][GC1] CRASH DATA for %s (removed: 0x%08X). Breadcrumbs = the GPU work that had "
             "not finished; the page fault = the address the GPU could not use.",
             who ? who : "the device", (unsigned)dev->GetDeviceRemovedReason());
    mgpu::diag::error(l);

    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bc{};
    if (SUCCEEDED(d->GetAutoBreadcrumbsOutput(&bc)))
    {
        unsigned shown = 0, lists = 0;
        for (const D3D12_AUTO_BREADCRUMB_NODE *n = bc.pHeadAutoBreadcrumbNode; n != nullptr && lists < 256; n = n->pNext, ++lists)
        {
            const UINT done = n->pLastBreadcrumbValue != nullptr ? *n->pLastBreadcrumbValue : 0u;
            if (done >= n->BreadcrumbCount) continue;   // this list finished: not what faulted
            if (shown >= 6) { ++shown; continue; }
            ++shown;
            char ln[120], qn[120], ops[200] = "";
            narrow(n->pCommandListDebugNameW, n->pCommandListDebugNameA, ln, sizeof ln);
            narrow(n->pCommandQueueDebugNameW, n->pCommandQueueDebugNameA, qn, sizeof qn);
            // The operation after the last finished one is where it stopped; show it and the two after.
            size_t at = 0;
            for (UINT i = done; i < n->BreadcrumbCount && i < done + 3u && n->pCommandHistory != nullptr; ++i)
            {
                const char *nm = op_name(n->pCommandHistory[i]);
                char one[48];
                if (nm != nullptr) snprintf(one, sizeof one, "%s%s", at ? ", " : "", nm);
                else snprintf(one, sizeof one, "%sop %u", at ? ", " : "", (unsigned)n->pCommandHistory[i]);
                const size_t len = strlen(one);
                if (at + len + 1 >= sizeof ops) break;
                memcpy(ops + at, one, len + 1);
                at += len;
            }
            snprintf(l, sizeof l, "[MGPU][GC1]   unfinished list \"%s\" on queue \"%s\": %u of %u operations done, "
                     "stopped at: %s", ln, qn, done, n->BreadcrumbCount, at ? ops : "(unknown)");
            mgpu::diag::error(l);
        }
        snprintf(l, sizeof l, "[MGPU][GC1]   %u command list(s) recorded, %u unfinished%s.", lists, shown,
                 shown > 6 ? " (first 6 shown)" : "");
        mgpu::diag::error(l);
    }
    D3D12_DRED_PAGE_FAULT_OUTPUT pf{};
    if (SUCCEEDED(d->GetPageFaultAllocationOutput(&pf)))
    {
        snprintf(l, sizeof l, "[MGPU][GC1]   page fault at GPU address 0x%016llX%s", (unsigned long long)pf.PageFaultVA,
                 pf.PageFaultVA == 0 ? " (none recorded: not a memory fault, or the driver did not report it)" : "");
        mgpu::diag::error(l);
        if (pf.PageFaultVA != 0)
        {
            alloc_list("existing", pf.pHeadExistingAllocationNode);
            alloc_list("recently FREED (use after free if this names ours)", pf.pHeadRecentFreedAllocationNode);
        }
    }
    d->Release();
}

}} // namespace mgpu::dred
