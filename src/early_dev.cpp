// ED1 (LR183): the early neural device. See early_dev.hpp for what and why,
// early_dev_logic.hpp for the decisions (unit-tested).
//
// HOW THE DEVICE IS MADE, AND WHY TWO WAYS
//
// ReShade loads add-ons from inside the game's FIRST D3D12CreateDevice
// (d3d12.cpp, RESHADE_ADDON >= 2: load_addons() before the real call), and
// it holds an exclusive lock (g_d3d12_adapter_mutex, an SRW lock) while it
// does. AddonInit therefore usually runs before the game's device exists -
// the only moment a device of ours can come first - but calling ReShade's
// D3D12CreateDevice from there would take that same lock again on the same
// thread and hang the game. So:
//
//   path R  not inside ReShade's D3D12CreateDevice (for example the add-on
//           was loaded by an earlier D3D11 device): the ordinary
//           D3D12CreateDevice through ReShade. The device is the process's
//           singleton for that card, so T3's own D3D12CreateDevice later
//           returns this same device (ReShade's proxy and all). Nothing else
//           changes.
//   path F  inside it (the usual case): ID3D12DeviceFactory from
//           D3D12GetInterface, which ReShade passes straight through with no
//           lock, on the UNWRAPPED adapter (ReShade 6.8's IID_UnwrappedObject).
//           Whether T3's later device shares it depends on the driver
//           (independent devices); T3 is not changed - its device must stay
//           ReShade's proxy or the bridge's present chain loses ReShade. The
//           log states the interop answer on T3's device, which is the one
//           NR uses, so a run shows whether path F was enough.
//
// Whether we are inside is read from the stack: any frame whose function is
// ReShade's exported D3D12CreateDevice. If that cannot be worked out, path F
// is used - it cannot hang.
//
// The device is never released (process lifetime). Its pointer is kept in the
// process environment (MGPU_ED1) so a reload of the add-on - ReShade unloads
// and reloads it around probe devices - adopts it instead of making another.

#include "early_dev.hpp"
#include "early_dev_logic.hpp"
#include "diag.hpp"

namespace mgpu::gpu1 { bool ui_ini_write_text(const char *key, const char *value); }   // gpu1_context.cpp

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <atomic>
#include <cstdarg>
#include <mutex>
#include <cstdio>
#include <cwchar>

namespace mgpu::early_dev
{
namespace
{
    using namespace mgpu::early_dev_logic;

    // ReShade 6.8 com_utils.hpp: asks a ReShade proxy for the object it wraps.
    // A proxy-less object (or an older ReShade) answers E_NOINTERFACE.
    const GUID kIidUnwrapped = { 0x7f2c9a11, 0x3b4e, 0x4d6a, { 0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42 } };
    // d3d12.h (Agility / Windows SDK): CLSID_D3D12DeviceFactory, IID_ID3D12DeviceFactory.
    const GUID kClsidDeviceFactory = { 0x114863bf, 0xc386, 0x4aee, { 0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55 } };
    const GUID kIidDeviceFactory   = { 0x61f307d3, 0xd34e, 0x4e7c, { 0x83, 0x74, 0x3b, 0xa4, 0xde, 0x23, 0xcc, 0xcb } };

    // ID3D12DeviceFactory's vtable, declared here so the build does not
    // depend on which Windows SDK has the interface. Order as in d3d12.h.
    struct device_factory : public IUnknown
    {
        virtual HRESULT STDMETHODCALLTYPE InitializeFromGlobalState() = 0;
        virtual HRESULT STDMETHODCALLTYPE ApplyToGlobalState() = 0;
        virtual HRESULT STDMETHODCALLTYPE SetFlags(UINT flags) = 0;
        virtual UINT    STDMETHODCALLTYPE GetFlags() = 0;
        virtual HRESULT STDMETHODCALLTYPE GetConfigurationInterface(REFCLSID clsid, REFIID iid, void **ppv) = 0;
        virtual HRESULT STDMETHODCALLTYPE EnableExperimentalFeatures(UINT n, const IID *iids, void *cfg, UINT *sizes) = 0;
        virtual HRESULT STDMETHODCALLTYPE CreateDevice(IUnknown *adapter, D3D_FEATURE_LEVEL fl, REFIID riid, void **ppv) = 0;
    };

    std::atomic<bool> g_creating{false};
    // LR184: one lock for the early device's state - AddonInit (a game
    // thread), T3's start and the NR result (the bridge thread) all touch it,
    // and only one creation attempt may run at a time.
    std::recursive_mutex g_mx;
    ID3D12Device *g_dev = nullptr;     // the early device (one reference held while it is alive)
    LUID g_luid{};
    char g_path = 0;                   // 'R' or 'F'; 0 = no early device this run
    mode g_mode = mode::automatic;
    bool g_mode_read = false;
    wchar_t g_dir[MAX_PATH * 2] = {};  // the add-on's folder, with a trailing backslash
    card_id g_t3_card{};
    bool g_t3_card_known = false;
    std::atomic<bool> g_game_checked{false};
    std::atomic<bool> g_nr_ok_logged{false};
    std::atomic<bool> g_nr_err_handled{false};
    // LR184: the interop answer cached for ONE device (the bridge's current
    // neural device, unwrapped). A new bridge device (restart after a reset)
    // clears it and the once-per-device NR flags.
    std::atomic<void *> g_cache_dev{nullptr};
    std::atomic<int> g_cache_answer{-1};   // -1 not asked, else (int)interop

    void say(const char *lvl, const char *fmt, ...)
    {
        char line[900];
        int n = snprintf(line, sizeof line, "[MGPU][ED1] ");
        va_list ap; va_start(ap, fmt);
        vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
        va_end(ap);
        if (lvl[0] == 'e') mgpu::diag::error(line);
        else if (lvl[0] == 'w') mgpu::diag::warn(line);
        else mgpu::diag::info(line);
    }

    bool dir_from(HMODULE self)
    {
        if (g_dir[0] != L'\0') return true;
        HMODULE h = self;
        if (h == nullptr &&
            !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&dir_from), &h))
            return false;
        wchar_t p[MAX_PATH * 2] = {};
        const DWORD n = GetModuleFileNameW(h, p, MAX_PATH * 2);
        if (n == 0 || n >= MAX_PATH * 2) return false;
        wchar_t *s = wcsrchr(p, L'\\');
        if (s == nullptr) return false;
        s[1] = L'\0';
        wcscpy_s(g_dir, p);
        return true;
    }

    void ini_path(wchar_t *out, size_t n)       { _snwprintf_s(out, n, _TRUNCATE, L"%lsmgpu.ini", g_dir); }

    void read_mode()
    {
        if (g_mode_read) return;
        g_mode_read = true;
        if (!dir_from(nullptr)) return;
        wchar_t ini[MAX_PATH * 2], v[32] = {};
        ini_path(ini, MAX_PATH * 2);
        GetPrivateProfileStringW(L"MGPU", L"EarlyNeuralDevice", L"auto", v, 32, ini);
        g_mode = parse_mode(v);
    }

    // LR186: what auto learned lives in mgpu.ini itself (it used to be a
    // separate mgpu\early_device.ini, which is no longer read):
    //   EarlyNeuralLearned=1  auto found the problem: make the early device
    //   EarlyNeuralLearned=0  it was tried and did not help: auto stays off
    //   (absent)              nothing learned yet
    //   EarlyNeuralAdapter=   the card, by name (filled in by the add-on when
    //                         it learns, or by the user)
    int read_learned()
    {
        wchar_t ini[MAX_PATH * 2];
        ini_path(ini, MAX_PATH * 2);
        return (int)GetPrivateProfileIntW(L"MGPU", L"EarlyNeuralLearned", -1, ini);
    }

    void read_name(wchar_t *out, DWORD n)
    {
        wchar_t ini[MAX_PATH * 2];
        ini_path(ini, MAX_PATH * 2);
        GetPrivateProfileStringW(L"MGPU", L"EarlyNeuralAdapter", L"", out, n, ini);
    }

    // Through the add-on's own mgpu.ini writer (replaces the line in place,
    // keeps every other line and comment, logs a [MGPU][P7.2] line).
    void write_text(const char *key, const wchar_t *wv)
    {
        char v[300] = {};
        WideCharToMultiByte(CP_UTF8, 0, wv, -1, v, sizeof v, nullptr, nullptr);
        (void)mgpu::gpu1::ui_ini_write_text(key, v);
    }

    void write_learned(bool on, const card_id *card)
    {
        if (card != nullptr && card->desc[0] != L'\0') write_text("EarlyNeuralAdapter", card->desc);
        write_text("EarlyNeuralLearned", on ? L"1" : L"0");
    }

    // ---- inside ReShade's D3D12CreateDevice? ----
    DWORD64 primary_begin(DWORD64 pc)
    {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(pc, &base, nullptr);
        if (rf == nullptr) return 0;
        for (int k = 0; k < 8; ++k)   // follow chained unwind info to the function's primary entry
        {
            const BYTE *ui = reinterpret_cast<const BYTE *>(base + rf->UnwindData);
            if (((ui[0] >> 3) & 0x4) == 0) break;   // UNW_FLAG_CHAININFO
            const DWORD codes = ((DWORD)ui[2] + 1u) & ~1u;
            rf = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<BYTE *>(ui + 4 + codes * 2));
        }
        return base + rf->BeginAddress;
    }

    // 1 inside, 0 not inside, -1 could not tell.
    int inside_reshade_create(HMODULE rs)
    {
        if (rs == nullptr) return -1;
        FARPROC f = GetProcAddress(rs, "D3D12CreateDevice");
        if (f == nullptr) return -1;
        const DWORD64 target = primary_begin(reinterpret_cast<DWORD64>(f));
        if (target == 0) return -1;
        void *frames[62] = {};
        const USHORT n = RtlCaptureStackBackTrace(0, 62, frames, nullptr);
        if (n == 0) return -1;
        for (USHORT i = 0; i < n; ++i)
            if (primary_begin(reinterpret_cast<DWORD64>(frames[i]) - 1) == target) return 1;
        return n >= 62 ? -1 : 0;   // a full buffer may have cut the frame off
    }

    // ---- NVIDIA's interop answer for a device ----
    // LR184: the answer plus the exact NvAPI_Status codes. Codes the query
    // never reached are reported as kNotRun, so a missing NVAPI is not
    // mistaken for "unsupported".
    constexpr int kNotRun = 0x7FFFFFFF;
    struct nv_answer
    {
        interop state = interop::error;
        int init = kNotRun;     // NvAPI_Initialize
        int status = kNotRun;   // NvAPI_D3D12_IsFatbinPTXSupported
        bool supported = false;
        const char *why = "";   // for an error before either call ran
    };

    nv_answer fatbin_query(ID3D12Device *dev)
    {
        nv_answer r;
        if (dev == nullptr) { r.why = "no device"; return r; }
        HMODULE nv = GetModuleHandleW(L"nvapi64.dll");
        if (nv == nullptr) nv = LoadLibraryW(L"nvapi64.dll");
        if (nv == nullptr) { r.why = "nvapi64.dll not loaded"; return r; }
        using query_fn = void *(__cdecl *)(unsigned int);
        auto q = reinterpret_cast<query_fn>(reinterpret_cast<void *>(GetProcAddress(nv, "nvapi_QueryInterface")));
        if (q == nullptr) { r.why = "no nvapi_QueryInterface"; return r; }
        using init_fn = int (__cdecl *)();
        using fatbin_fn = int (__cdecl *)(ID3D12Device *, bool *);
        auto init = reinterpret_cast<init_fn>(q(0x0150E828u));         // NvAPI_Initialize
        auto is_sup = reinterpret_cast<fatbin_fn>(q(0x70C07832u));     // NvAPI_D3D12_IsFatbinPTXSupported
        if (init == nullptr || is_sup == nullptr) { r.why = "NVAPI entry point missing"; return r; }
        r.init = init();
        if (r.init == 0)
        {
            bool s = false;
            r.status = is_sup(dev, &s);
            r.supported = s;
        }
        r.state = classify(r.init, r.status, r.supported);
        return r;
    }

    const char *answer_text(const nv_answer &a)
    {
        return a.state == interop::supported ? "SUPPORTED" : a.state == interop::unsupported ? "NOT SUPPORTED" : "could not be asked";
    }

    // LR185: ReShade loads and unloads the add-on several times while some
    // games start (5 times in RoboCop); the start-up line is said once per
    // launch. The marker names its process, so a child process still says it.
    bool first_say_this_launch()
    {
        wchar_t v[32] = {}, me[32];
        _snwprintf_s(me, 32, _TRUNCATE, L"%lu", (unsigned long)GetCurrentProcessId());
        if (GetEnvironmentVariableW(L"MGPU_ED1_SAID", v, 32) != 0 && wcscmp(v, me) == 0) return false;
        SetEnvironmentVariableW(L"MGPU_ED1_SAID", me);
        return true;
    }

    void codes_text(const nv_answer &a, char *out, size_t n)
    {
        if (a.init == kNotRun) { snprintf(out, n, "%s", a.why); return; }
        if (a.status == kNotRun) { snprintf(out, n, "NvAPI_Initialize=%d, query not run", a.init); return; }
        snprintf(out, n, "NvAPI_Initialize=%d, IsFatbinPTXSupported status=%d supported=%d", a.init, a.status, a.supported ? 1 : 0);
    }

    // The object a ReShade proxy wraps (identity only; no reference kept).
    // Not a proxy, or an older ReShade: the object itself.
    IUnknown *raw_of(IUnknown *o)
    {
        if (o == nullptr) return nullptr;
        IUnknown *r = nullptr;
        if (SUCCEEDED(o->QueryInterface(kIidUnwrapped, reinterpret_cast<void **>(&r))) && r != nullptr)
        {
            r->Release();   // the proxy holds it
            return r;
        }
        return o;
    }

    // LR184: the record names its process; a child process that inherited
    // it (a launcher, crash handler or helper that also loads ReShade)
    // ignores it and removes it from its own environment, instead of taking
    // another process's pointer for its own device.
    void adopt_env()
    {
        wchar_t v[128] = {};
        if (GetEnvironmentVariableW(L"MGPU_ED1", v, 128) == 0) return;
        env_rec rec;
        if (!parse_env(v, GetCurrentProcessId(), rec))
        {
            SetEnvironmentVariableW(L"MGPU_ED1", nullptr);
            say("i", "an early-device record from another process (or an older build) was ignored and removed.");
            return;
        }
        ID3D12Device *d = reinterpret_cast<ID3D12Device *>(static_cast<uintptr_t>(rec.ptr));
        g_dev = d;
        g_luid.HighPart = (LONG)rec.hi; g_luid.LowPart = rec.lo;
        g_path = (char)rec.path;
    }

    void publish_env()
    {
        wchar_t v[128];
        _snwprintf_s(v, 128, _TRUNCATE, L"%lu %llx %x %x %lc", (unsigned long)GetCurrentProcessId(),
                     (unsigned long long)reinterpret_cast<uintptr_t>(g_dev),
                     (unsigned)g_luid.HighPart, (unsigned)g_luid.LowPart, (wchar_t)g_path);
        SetEnvironmentVariableW(L"MGPU_ED1", v);
    }

    // LR184: a removed device is never kept or reused. Called with g_mx held.
    bool drop_if_removed(const char *where)
    {
        if (g_dev == nullptr) return false;
        const HRESULT why = g_dev->GetDeviceRemovedReason();
        if (why == S_OK) return false;
        say("w", "%s: the early device was removed by the driver (0x%08X) - released; it is not reused.", where,
            (unsigned)why);
        g_dev->Release();
        g_dev = nullptr;
        g_path = 0;
        g_luid = LUID{};
        SetEnvironmentVariableW(L"MGPU_ED1", nullptr);
        return true;
    }

    void card_of(IDXGIAdapter1 *a, card_id &c, DXGI_ADAPTER_DESC1 *out = nullptr)
    {
        DXGI_ADAPTER_DESC1 d{};
        if (a == nullptr || FAILED(a->GetDesc1(&d))) return;
        c.vendor = d.VendorId; c.device = d.DeviceId; c.subsys = d.SubSysId; c.revision = d.Revision;
        wcsncpy_s(c.desc, d.Description, _TRUNCATE);
        if (out) *out = d;
    }
}

bool creating_now() { return g_creating.load(std::memory_order_acquire); }

void at_addon_init(HMODULE self, HMODULE reshade_module)
{
    std::lock_guard<std::recursive_mutex> lock(g_mx);   // LR184: one attempt at a time
    dir_from(self);
    read_mode();

    if (g_dev == nullptr) adopt_env();
    drop_if_removed("add-on load");
    if (g_dev != nullptr)
    {
        say("i", "the early neural device made at an earlier load of the add-on is kept (luid=0x%08X-0x%08X, path %c).",
            (unsigned)g_luid.HighPart, (unsigned)g_luid.LowPart, g_path);
        return;
    }
    if (g_mode == mode::off)
    {
        if (first_say_this_launch())
            say("i", "EarlyNeuralDevice=0: the neural card's device is made at the usual time.");
        return;
    }

    const int learned = read_learned();
    wchar_t name[128] = {};
    read_name(name, 128);
    if (g_mode == mode::automatic && learned != 1)
    {
        if (first_say_this_launch())
        say("i", "EarlyNeuralDevice=auto: not needed so far for this game - the neural card's device is made at the usual "
                 "time. (It switches on by itself, from the next launch, if NVIDIA refuses DLSS-NR because the game's "
                 "device came first.)");
        return;
    }
    if (name[0] == L'\0')
    {
        if (first_say_this_launch())
        say("w", "%s but the neural card is not known yet: set EarlyNeuralAdapter= in mgpu.ini (part of the card's "
                 "name, e.g. RTX 5080) or run the game once - the add-on fills it in for the next launch.",
            g_mode == mode::on ? "EarlyNeuralDevice=1" : "EarlyNeuralLearned=1");
        return;
    }

    // Find the card.
    IDXGIFactory1 *fac = nullptr;
    HRESULT hr = CreateDXGIFactory2(0, __uuidof(IDXGIFactory1), reinterpret_cast<void **>(&fac));
    if (FAILED(hr) || fac == nullptr)
    {
        say("w", "could not list the graphics cards (CreateDXGIFactory2 hr=0x%08X) - no early device this run.", (unsigned)hr);
        return;
    }
    candidate cand[16];
    IDXGIAdapter1 *ad[16] = {};
    size_t count = 0;
    for (UINT i = 0; count < 16; ++i)
    {
        IDXGIAdapter1 *a = nullptr;
        if (fac->EnumAdapters1(i, &a) != S_OK) break;
        DXGI_ADAPTER_DESC1 d{};
        card_of(a, cand[count].id, &d);
        cand[count].nvidia_hw = (d.VendorId == 0x10DE) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
        ad[count++] = a;
    }
    fac->Release();
    int matches = 0;
    const int pick_i = pick(cand, count, name, nullptr, &matches);
    if (pick_i < 0)
    {
        char nm[260] = {};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, nm, sizeof nm, nullptr, nullptr);
        say("w", "no single NVIDIA card matches EarlyNeuralAdapter=\"%s\" (%d match) - no early device this run. Two "
                 "identical cards cannot be told apart this early.", nm, matches);
        for (size_t i = 0; i < count; ++i) ad[i]->Release();
        return;
    }

    const int inside = inside_reshade_create(reshade_module);
    g_creating.store(true, std::memory_order_release);
    ID3D12Device *dev = nullptr;
    if (inside == 0)
    {
        g_path = 'R';
        hr = D3D12CreateDevice(ad[pick_i], D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void **>(&dev));
    }
    else
    {
        g_path = 'F';
        hr = E_NOINTERFACE;
        using get_if_fn = HRESULT (WINAPI *)(REFCLSID, REFIID, void **);
        HMODULE d3d = GetModuleHandleW(L"d3d12.dll");
        auto get_if = d3d ? reinterpret_cast<get_if_fn>(reinterpret_cast<void *>(GetProcAddress(d3d, "D3D12GetInterface"))) : nullptr;
        device_factory *df = nullptr;
        if (get_if != nullptr) hr = get_if(kClsidDeviceFactory, kIidDeviceFactory, reinterpret_cast<void **>(&df));
        if (SUCCEEDED(hr) && df != nullptr)
        {
            df->InitializeFromGlobalState();   // the game's D3D12 settings; may fail on an old runtime - harmless
            IUnknown *raw = nullptr;
            if (FAILED(ad[pick_i]->QueryInterface(kIidUnwrapped, reinterpret_cast<void **>(&raw))) || raw == nullptr)
            {
                raw = ad[pick_i];
                raw->AddRef();
            }
            hr = df->CreateDevice(raw, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void **>(&dev));
            raw->Release();
            df->Release();
        }
    }
    g_creating.store(false, std::memory_order_release);
    for (size_t i = 0; i < count; ++i) ad[i]->Release();

    char nm[260] = {};
    WideCharToMultiByte(CP_UTF8, 0, cand[pick_i].id.desc, -1, nm, sizeof nm, nullptr, nullptr);
    if (FAILED(hr) || dev == nullptr)
    {
        g_path = 0;
        say("w", "could not make the early device on \"%s\" (%s, hr=0x%08X) - the neural card's device is made at the "
                 "usual time.", nm, inside == 0 ? "D3D12CreateDevice" : "ID3D12DeviceFactory", (unsigned)hr);
        return;
    }
    g_dev = dev;   // kept for the life of the process
    g_luid = dev->GetAdapterLuid();
    publish_env();
    say("i", "EARLY NEURAL DEVICE made on \"%s\" (luid=0x%08X-0x%08X) BEFORE the game's device, via %s (%s; "
             "EarlyNeuralDevice=%s). Kept for the whole run.",
        nm, (unsigned)g_luid.HighPart, (unsigned)g_luid.LowPart,
        g_path == 'R' ? "D3D12CreateDevice" : "ID3D12DeviceFactory",
        inside == 0 ? "ReShade loaded the add-on outside D3D12CreateDevice"
                    : inside == 1 ? "ReShade loaded the add-on inside the game's first D3D12CreateDevice"
                                  : "could not tell where ReShade loaded the add-on, so the path that cannot hang",
        mode_name(g_mode));
}

void before_t3_create()
{
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    // LR184: after a driver reset (RestartAfterReset) the early device is dead.
    // Holding it would hand T3 the same dead device again (path R: D3D12 keeps
    // one device per card), so it is released before T3 asks for a new one.
    drop_if_removed("bridge start");
    // GpuCrashInfo (GC1) turns DRED on before T3 makes its device; on path R
    // that device already exists (it is the early one), so DRED cannot apply.
    if (g_dev != nullptr && g_path == 'R' && g_dir[0] != L'\0')
    {
        wchar_t ini[MAX_PATH * 2];
        ini_path(ini, MAX_PATH * 2);
        if (GetPrivateProfileIntW(L"MGPU", L"GpuCrashInfo", 0, ini) == 1)
            say("w", "GpuCrashInfo=1 cannot record this run: the neural card's device was made early, before the "
                     "crash recorder could be switched on. Set EarlyNeuralDevice=0 for a run that needs it.");
    }
    // A new bridge device: forget the answer cached for the old one.
    g_cache_dev.store(nullptr);
    g_cache_answer.store(-1);
    g_nr_ok_logged.store(false);
    g_nr_err_handled.store(false);
}

void on_t3_device(ID3D12Device *dev, void *selected_adapter)
{
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    read_mode();
    card_of(static_cast<IDXGIAdapter1 *>(selected_adapter), g_t3_card);
    g_t3_card_known = g_t3_card.vendor != 0;
    ID3D12Device *raw_dev = static_cast<ID3D12Device *>(raw_of(dev));
    g_cache_dev.store(raw_dev);
    g_cache_answer.store(-1);

    if (g_mode == mode::on && g_t3_card_known)
    {
        wchar_t name[128] = {};
        read_name(name, 128);
        if (name[0] == L'\0') write_text("EarlyNeuralAdapter", g_t3_card.desc);   // the next launch knows the card
    }
    // Without an early device nothing is asked here: the answer is only
    // needed after NR's start-up (on_nr_create), and asking NVAPI before NGX
    // starts would be a change to every rig's start-up order.
    if (g_dev == nullptr) return;

    // Same CARD is the LUID; same DEVICE is the unwrapped object.
    const LUID l = dev ? dev->GetAdapterLuid() : LUID{};
    const bool same_card = (l.LowPart == g_luid.LowPart && l.HighPart == g_luid.HighPart);
    if (!same_card)
    {
        say("e", "the early device (luid=0x%08X-0x%08X) is NOT on the card chosen as the neural card "
                 "(luid=0x%08X-0x%08X). Check EarlyNeuralAdapter= in mgpu.ini.%s",
            (unsigned)g_luid.HighPart, (unsigned)g_luid.LowPart, (unsigned)l.HighPart, (unsigned)l.LowPart,
            g_mode == mode::automatic ? " Auto switches itself off for this game (EarlyNeuralLearned=0)." : "");
        if (g_mode == mode::automatic) write_text("EarlyNeuralLearned", L"0");
    }
    else
    {
        say("i", "same card as the early device (path %c); same device: %s.", g_path,
            raw_dev == raw_of(g_dev) ? "YES" : "NO (a separate device on that card)");
    }

    const nv_answer a = fatbin_query(raw_dev);
    g_cache_answer.store((int)a.state);
    char codes[160];
    codes_text(a, codes, sizeof codes);
    say(a.state == interop::unsupported ? "w" : "i", "NVIDIA interop on the neural card's device: %s (%s).%s",
        answer_text(a), codes,
        a.state == interop::unsupported ? " The early device did not give it to this device." : "");
}

void on_game_device(ID3D12Device *dev)
{
    if (dev == nullptr) return;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        if (g_dev == nullptr) return;   // only asked when ED1 changed the order
    }
    if (g_game_checked.exchange(true)) return;
    const nv_answer a = fatbin_query(static_cast<ID3D12Device *>(raw_of(dev)));
    char codes[160];
    codes_text(a, codes, sizeof codes);
    say(a.state == interop::unsupported ? "w" : "i",
        "NVIDIA interop on the GAME's device (made after the early device): %s (%s).%s", answer_text(a), codes,
        a.state == interop::unsupported ? " If the game's own DLSS, Frame Generation or Reflex misbehave this run, "
                                          "set EarlyNeuralDevice=0 in mgpu.ini and report it." : "");
}

namespace
{
    // The answer for this NR device: the cached one when it is the same
    // device T3 asked about, otherwise asked now.
    nv_answer answer_for(ID3D12Device *ndev, bool &from_cache)
    {
        ID3D12Device *raw = static_cast<ID3D12Device *>(raw_of(ndev));
        const int c = g_cache_answer.load();
        from_cache = (c >= 0 && raw != nullptr && raw == g_cache_dev.load());
        if (from_cache)
        {
            nv_answer a;
            a.state = (interop)c;
            a.why = "asked at bridge start";
            return a;
        }
        const nv_answer a = fatbin_query(raw);
        if (raw != nullptr && raw == g_cache_dev.load()) g_cache_answer.store((int)a.state);
        return a;
    }
}

void on_nr_create(unsigned result, ID3D12Device *ndev)
{
    if (result == 0x00000001u)   // Success
    {
        if (g_nr_ok_logged.exchange(true)) return;
        // Once per bridge device, after NR is up (asking now changes nothing):
        // does this rig keep NVIDIA's interop on the neural card?
        bool cached = false;
        const nv_answer a = answer_for(ndev, cached);
        char codes[160];
        if (cached) snprintf(codes, sizeof codes, "%s", a.why); else codes_text(a, codes, sizeof codes);
        bool early;
        { std::lock_guard<std::recursive_mutex> lock(g_mx); early = g_dev != nullptr; }
        say("i", "DLSS-NR started%s. NVIDIA interop on the neural card's device: %s (%s).",
            early ? " with the early device in place" : " (usual device order)", answer_text(a), codes);
        return;
    }
    if (result != 0xBAD00002u) return;   // only FAIL_PlatformError is this question
    if (g_nr_err_handled.exchange(true)) return;

    std::lock_guard<std::recursive_mutex> lock(g_mx);
    read_mode();
    bool cached = false;
    const nv_answer a = answer_for(ndev, cached);
    char codes[160];
    if (cached) snprintf(codes, sizeof codes, "%s", a.why); else codes_text(a, codes, sizeof codes);
    const verdict v = after_platform_error(a.state, g_dev != nullptr);
    switch (v)
    {
    case verdict::unknown:
        say("w", "DLSS-NR: FAIL_PlatformError, and NVIDIA's interop could not be asked (%s) - nothing changed; this "
                 "is not taken as a device-order problem.", codes);
        break;
    case verdict::not_this:
        say("w", "DLSS-NR: FAIL_PlatformError, but NVIDIA's interop IS supported on the neural card's device (%s) - "
                 "the device order is not the cause. Check the add-on's file name (it must contain nvngx.dll) and "
                 "which nvngx_dlssnr.dll was loaded.", codes);
        break;
    case verdict::remember:
        if (g_mode == mode::off)
        {
            say("w", "DLSS-NR: FAIL_PlatformError with NVIDIA's interop NOT supported on the neural card's device "
                     "(%s), which matches the known device-order problem. EarlyNeuralDevice=0, so nothing changes; "
                     "set it to auto to try the experimental early device.", codes);
        }
        else if (g_t3_card_known)
        {
            write_learned(true, &g_t3_card);
            say("w", "DLSS-NR: FAIL_PlatformError with NVIDIA's interop NOT supported on the neural card's device "
                     "(%s), which matches the known device-order problem. An EXPERIMENTAL RECOVERY will be tried on "
                     "the next launch of this game: EarlyNeuralLearned=1 and the card are written to mgpu.ini and its "
                     "device is made before the game's. Restart the game; the next log says whether it helped.", codes);
        }
        else
        {
            say("w", "DLSS-NR: FAIL_PlatformError with NVIDIA's interop NOT supported on the neural card's device "
                     "(%s), but the card could not be identified to remember it. To try the experimental early "
                     "device, set EarlyNeuralDevice=1 and EarlyNeuralAdapter= in mgpu.ini.", codes);
        }
        break;
    case verdict::early_no_help:
        if (g_mode == mode::automatic && g_t3_card_known)
            write_learned(false, nullptr);
        say("e", "DLSS-NR: FAIL_PlatformError EVEN WITH the early device (path %c), and NVIDIA's interop is still not "
                 "supported on the neural card's device (%s).%s Please report this log.", g_path, codes,
            g_mode == mode::automatic ? " Auto mode switches itself off again for this game." : "");
        break;
    }
}
}
