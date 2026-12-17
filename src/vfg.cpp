// vfg.cpp - LR138 (VF1) / LR139 (VF3): NVIDIA Video Frame Generation on the
// neural card. See vfg.hpp for what it does and how it is wired into the frame-
// generation path. Holds no gpu1_context type: it is handed D3D12 objects and
// plain values.
//
// No NVIDIA header is included. The CUDA driver API (nvcuda.dll, installed with
// every NVIDIA driver) and the VFX SDK runtime (NVVideoEffects.dll and
// NVCVImage.dll, installed by the user) are loaded at run time; the declarations
// used are in vfg_abi.hpp, checked against NVIDIA's headers by
// tests/vfg_abi_check.cpp.
//
// LR139 (VF3) - what changed after the LR138 review:
//   - one owned worker instead of a detached thread per preparation; it pins
//     the add-on module and leaves through FreeLibraryAndExitThread; requests
//     are coalesced; nothing joins it (vfg_life.hpp);
//   - every CUDA wait is bounded (cuStreamQuery polling); generate() always
//     waits after it enqueued anything, error or not; a pack whose completion
//     cannot be confirmed is poisoned and kept whole;
//   - keep = true keeps the whole pack - no CUDA or VFX call at all;
//   - why() returns a copy taken under the lock;
//   - NVIDIA's DLLs are found by scoped loading by default (no process-wide
//     DLL directory); VFGDllDirectory=1 restores NVIDIA's own way;
//   - CtxSetCurrent, GPU selection and SetImage are checked; GPU selection is
//     marked done only when it succeeded.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "vfg.hpp"
#include "vfg_hud.hpp"   // LR144 (VF6)

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "diag.hpp"
#include "vfg_abi.hpp"

namespace
{
namespace abi = mgpu::vfg::abi;
using mgpu::vfg::status;

// Bounds (ms). Teardown follows the bridge's SF1 rule: bounded, then keep.
constexpr double GENERATE_WAIT_MS = 500.0;     // a VFG group normally takes milliseconds
constexpr double GENERATE_LATE_MS = 2500.0;    // LR145: then this much more before VFG is taken out of service
constexpr double WARMUP_WAIT_MS = 30000.0;     // LR145: the warm-up run on the worker, after Load
constexpr unsigned WORKER_RELEASE_MS = 2000u;  // the worker releasing a result nobody wants
constexpr unsigned REPLACE_RELEASE_MS = 500u;  // the bridge replacing the pack (a new size)

struct cuda_api
{
    HMODULE m = nullptr;
    abi::fn_cuInit Init = nullptr;
    abi::fn_cuDeviceGetCount DeviceGetCount = nullptr;
    abi::fn_cuDeviceGet DeviceGet = nullptr;
    abi::fn_cuDeviceGetLuid DeviceGetLuid = nullptr;
    abi::fn_cuDeviceGetAttribute DeviceGetAttribute = nullptr;
    abi::fn_cuDeviceGetName DeviceGetName = nullptr;
    abi::fn_cuDevicePrimaryCtxRetain DevicePrimaryCtxRetain = nullptr;
    abi::fn_cuCtxSetCurrent CtxSetCurrent = nullptr;
    abi::fn_cuCtxGetCurrent CtxGetCurrent = nullptr;
    abi::fn_cuImportExternalMemory ImportExternalMemory = nullptr;
    abi::fn_cuExternalMemoryGetMappedBuffer ExternalMemoryGetMappedBuffer = nullptr;
    abi::fn_cuDestroyExternalMemory DestroyExternalMemory = nullptr;
    abi::fn_cuMemAlloc MemAlloc = nullptr;
    abi::fn_cuMemFree MemFree = nullptr;
    abi::fn_cuMemcpyDtoDAsync MemcpyDtoDAsync = nullptr;
    abi::fn_cuStreamQuery StreamQuery = nullptr;
};
struct vfx_api
{
    HMODULE m = nullptr, cv = nullptr;
    abi::fn_NvVFX_GetVersion GetVersion = nullptr;
    abi::fn_NvVFX_CreateEffect CreateEffect = nullptr;
    abi::fn_NvVFX_DestroyEffect DestroyEffect = nullptr;
    abi::fn_NvVFX_SetU32 SetU32 = nullptr;
    abi::fn_NvVFX_SetS32 SetS32 = nullptr;
    abi::fn_NvVFX_SetCudaStream SetCudaStream = nullptr;
    abi::fn_NvVFX_SetImage SetImage = nullptr;
    abi::fn_NvVFX_Load Load = nullptr;
    abi::fn_NvVFX_Run Run = nullptr;
    abi::fn_NvVFX_CudaStreamCreate CudaStreamCreate = nullptr;
    abi::fn_NvVFX_CudaStreamDestroy CudaStreamDestroy = nullptr;
    abi::fn_NvCVImage_Init ImageInit = nullptr;
    abi::fn_NvCV_GetErrorStringFromCode ErrorString = nullptr;
};

// Loaded once per process, never unloaded (a vendor DLL unloaded under a live
// CUDA context is not something to find out about in a game).
cuda_api g_cu;
vfx_api g_fx;
bool g_cu_tried = false, g_cu_ok = false;
bool g_fx_tried = false, g_fx_ok = false;
abi::CUcontext g_ctx = nullptr;
int g_ord = -1;          // CUDA ordinal of the neural card
LUID g_luid{};           // ... and its adapter LUID
bool g_gpu_set = false;  // NvVFX_SetS32(NULL, "GPU") SUCCEEDED (once, before any effect)
std::mutex g_init_mx;    // the loaders, the device search, effect creation

// Configuration (from mgpu.ini at arm).
std::mutex g_cfg_mx;
int g_quality = 0;
bool g_dll_dir = false;  // VFGDllDirectory=1
std::wstring g_path, g_addon;

// What one preparation builds.
struct pack
{
    std::shared_ptr<ID3D12Device> dev;   // keeps the device alive as long as the pack lives
    unsigned w = 0, h = 0, outs = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int quality = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 bytes = 0;
    ID3D12Resource *buf[5] = {};          // 0,1 inputs; 2..4 outputs
    abi::CUexternalMemory em[5] = {};
    abi::CUdeviceptr dp[5] = {};
    abi::CUdeviceptr tmp = 0;             // VFG's own output, copied to buf[2+i] after each run
    abi::CUstream stream = nullptr;
    abi::NvVFX_Handle eff = nullptr;
    abi::cv_image img[2]{}, img_out{};
};

std::shared_ptr<ID3D12Device> hold(ID3D12Device *d)
{
    if (d == nullptr) return {};
    d->AddRef();
    return std::shared_ptr<ID3D12Device>(d, [](ID3D12Device *x) { x->Release(); });
}

struct key
{
    std::shared_ptr<ID3D12Device> dev;   // held while wanted / being built
    unsigned w = 0, h = 0, outs = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int quality = 0;
    bool operator==(const key &o) const
    {
        return dev.get() == o.dev.get() && w == o.w && h == o.h && outs == o.outs && fmt == o.fmt && quality == o.quality;
    }
};

std::mutex g_cnt_mx;
mgpu::vfg::counters g_cnt;

void say(const char *lvl, const char *fmt, ...)
{
    char l[900];
    va_list a;
    va_start(a, fmt);
    vsnprintf(l, sizeof l, fmt, a);
    va_end(a);
    if (lvl[0] == 'e') mgpu::diag::error(l);
    else if (lvl[0] == 'w') mgpu::diag::warn(l);
    else mgpu::diag::info(l);
}

const char *cv_err(abi::NvCV_Status s)
{
    if (g_fx.ErrorString != nullptr)
    {
        const char *t = g_fx.ErrorString(s);
        if (t != nullptr) return t;
    }
    return "?";
}

template <typename F> void getp(HMODULE m, F &f, const char *name)
{
    f = reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(m, name)));
}

double now_ms()
{
    LARGE_INTEGER q{}, f{};
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    return f.QuadPart > 0 ? (double)q.QuadPart * 1000.0 / (double)f.QuadPart : 0.0;
}

// Bounded wait for a CUDA stream to go idle. True only when cuStreamQuery said
// CUDA_SUCCESS; an error or the budget running out is "not confirmed".
bool stream_idle(abi::CUstream st, double budget_ms)
{
    if (st == nullptr) return true;
    bool err = false;
    unsigned polls = 0;
    const bool done = mgpu::vfg::wait_bounded(
        [&] {
            const abi::CUresult r = g_cu.StreamQuery(st);
            if (r == abi::R_SUCCESS) return true;
            if (r != abi::R_NOT_READY) { err = true; return true; }
            return false;
        },
        [] { return now_ms(); },
        [&] { if (++polls < 50u) SwitchToThread(); else Sleep(1); },
        budget_ms);
    return done && !err;
}

// LR140: the neural card's CUDA context, current for one scope only. The caller's
// thread (the bridge, or whichever thread tears the stream down - possibly the
// game's) gets back whatever context it had, so a game or library that uses
// CUDA on that thread is not left on ours. ok = our context is current.
struct ctx_scope
{
    abi::CUcontext prev = nullptr;
    bool ok = false, changed = false;
    ctx_scope()
    {
        if (!g_cu_ok || g_ctx == nullptr) return;
        if (g_cu.CtxGetCurrent(&prev) != abi::R_SUCCESS) return;   // cannot save it: do not touch it
        if (prev == g_ctx) { ok = true; return; }
        if (g_cu.CtxSetCurrent(g_ctx) != abi::R_SUCCESS) return;
        ok = changed = true;
    }
    ~ctx_scope()
    {
        if (changed) (void)g_cu.CtxSetCurrent(prev);   // prev may be null: that unbinds, as it was
    }
    ctx_scope(const ctx_scope &) = delete;
    ctx_scope &operator=(const ctx_scope &) = delete;
};

// ---- the CUDA driver and the neural card's CUDA device (by LUID) ----
bool cuda_up(const LUID &luid, char *why, size_t wn)
{
    if (g_cu_tried)
    {
        if (!g_cu_ok) snprintf(why, wn, "CUDA was not usable earlier in this run");
        else if (memcmp(&luid, &g_luid, sizeof luid) != 0) snprintf(why, wn, "the neural card changed - restart the game");
        return g_cu_ok && memcmp(&luid, &g_luid, sizeof luid) == 0;
    }
    g_cu_tried = true;
    g_cu.m = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (g_cu.m == nullptr) { snprintf(why, wn, "nvcuda.dll (the NVIDIA driver's CUDA) not found"); return false; }
    getp(g_cu.m, g_cu.Init, "cuInit");
    getp(g_cu.m, g_cu.DeviceGetCount, "cuDeviceGetCount");
    getp(g_cu.m, g_cu.DeviceGet, "cuDeviceGet");
    getp(g_cu.m, g_cu.DeviceGetLuid, "cuDeviceGetLuid");
    getp(g_cu.m, g_cu.DeviceGetAttribute, "cuDeviceGetAttribute");
    getp(g_cu.m, g_cu.DeviceGetName, "cuDeviceGetName");
    getp(g_cu.m, g_cu.DevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
    getp(g_cu.m, g_cu.CtxSetCurrent, "cuCtxSetCurrent");
    getp(g_cu.m, g_cu.CtxGetCurrent, "cuCtxGetCurrent");
    getp(g_cu.m, g_cu.ImportExternalMemory, "cuImportExternalMemory");
    getp(g_cu.m, g_cu.ExternalMemoryGetMappedBuffer, "cuExternalMemoryGetMappedBuffer");
    getp(g_cu.m, g_cu.DestroyExternalMemory, "cuDestroyExternalMemory");
    getp(g_cu.m, g_cu.MemAlloc, "cuMemAlloc_v2");
    getp(g_cu.m, g_cu.MemFree, "cuMemFree_v2");
    getp(g_cu.m, g_cu.MemcpyDtoDAsync, "cuMemcpyDtoDAsync_v2");
    getp(g_cu.m, g_cu.StreamQuery, "cuStreamQuery");
    if (!g_cu.Init || !g_cu.DeviceGetCount || !g_cu.DeviceGet || !g_cu.DeviceGetLuid || !g_cu.DeviceGetAttribute ||
        !g_cu.DevicePrimaryCtxRetain || !g_cu.CtxSetCurrent || !g_cu.CtxGetCurrent || !g_cu.ImportExternalMemory ||
        !g_cu.ExternalMemoryGetMappedBuffer || !g_cu.DestroyExternalMemory || !g_cu.MemAlloc || !g_cu.MemFree ||
        !g_cu.MemcpyDtoDAsync || !g_cu.StreamQuery)
    { snprintf(why, wn, "the driver's CUDA lacks a function VFG needs - update the NVIDIA driver"); return false; }
    abi::CUresult r = g_cu.Init(0);
    if (r != abi::R_SUCCESS) { snprintf(why, wn, "cuInit failed (%d)", r); return false; }
    int n = 0;
    r = g_cu.DeviceGetCount(&n);
    if (r != abi::R_SUCCESS) { snprintf(why, wn, "cuDeviceGetCount failed (%d)", r); return false; }
    for (int i = 0; i < n; ++i)
    {
        abi::CUdevice d = 0;
        char l[8] = {};
        unsigned mask = 0;
        if (g_cu.DeviceGet(&d, i) != abi::R_SUCCESS || g_cu.DeviceGetLuid(l, &mask, d) != abi::R_SUCCESS) continue;
        if (memcmp(l, &luid, sizeof luid) != 0) continue;
        int ma = 0, mi = 0;
        if (g_cu.DeviceGetAttribute(&ma, abi::ATTR_CC_MAJOR, d) != abi::R_SUCCESS ||
            g_cu.DeviceGetAttribute(&mi, abi::ATTR_CC_MINOR, d) != abi::R_SUCCESS)
        { snprintf(why, wn, "could not read the neural card's compute capability"); return false; }
        char name[128] = "?";
        if (g_cu.DeviceGetName != nullptr && g_cu.DeviceGetName(name, (int)sizeof name, d) != abi::R_SUCCESS)
            snprintf(name, sizeof name, "?");
        if (ma * 10 + mi < 89)
        {
            snprintf(why, wn, "the neural card (%s, compute %d.%d) is not supported by VFG - it needs an RTX 40 or "
                     "50 series card", name, ma, mi);
            return false;
        }
        r = g_cu.DevicePrimaryCtxRetain(&g_ctx, d);
        if (r != abi::R_SUCCESS || g_ctx == nullptr) { snprintf(why, wn, "CUDA context on %s failed (%d)", name, r); return false; }
        g_ord = i;
        g_luid = luid;
        g_cu_ok = true;
        say("i", "[MGPU][VFG] CUDA device %d = the neural card (%s, compute %d.%d).", i, name, ma, mi);
        return true;
    }
    snprintf(why, wn, "the neural card was not found among %d CUDA device(s)", n);
    return false;
}

// ---- finding and loading NVIDIA's runtime ----
bool file_exists(const std::wstring &p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
bool dir_exists(const std::wstring &p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
std::wstring with_slash(std::wstring r)
{
    if (!r.empty() && r.back() != L'\\' && r.back() != L'/') r += L'\\';
    return r;
}
// NVVideoEffects.dll under `root`, at most `depth` folders down (the SDK keeps it in bin\).
bool find_dll(const std::wstring &root, int depth, std::wstring &dir)
{
    if (root.empty()) return false;
    const std::wstring r = with_slash(root);
    if (file_exists(r + L"NVVideoEffects.dll")) { dir = r; return true; }
    if (depth <= 0) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((r + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do
    {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        found = find_dll(r + fd.cFileName, depth - 1, dir);
    } while (!found && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}
std::string narrow(const std::wstring &w)
{
    char b[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, b, (int)sizeof b, nullptr, nullptr);
    return b;
}

// VFGDllDirectory=1 only: NVIDIA's own loader makes the SDK folder the DLL
// directory. That is process-wide, so it is set only while the SDK loads and
// builds (under g_init_mx), and the game's previous setting is put back.
std::wstring g_sdk_dir;
wchar_t g_prev_dll_dir[MAX_PATH * 2] = {};
bool g_prev_dll_dir_set = false;
void dll_dir_set(const std::wstring &dir)
{
    const DWORD n = GetDllDirectoryW(MAX_PATH * 2, g_prev_dll_dir);
    g_prev_dll_dir_set = n > 0 && n < MAX_PATH * 2;
    SetDllDirectoryW(dir.c_str());
}
void dll_dir_restore() { SetDllDirectoryW(g_prev_dll_dir_set ? g_prev_dll_dir : nullptr); }

// Default (scoped) loading: every DLL of the runtime's folder, then of the VFG
// feature's bin folder, is loaded by full path with its own folder searched for
// its imports (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR). A later load BY NAME - by the
// SDK, of a feature or a dependency - then finds the module already loaded,
// without the process-wide DLL directory ever changing. Repeated until no more
// load (one DLL may need another of the same folder first).
void preload_dir(const std::wstring &dir, unsigned &loaded, unsigned &seen)
{
    std::vector<std::wstring> left;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((with_slash(dir) + L"*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) left.push_back(with_slash(dir) + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    seen += (unsigned)left.size();
    for (int pass = 0; pass < 8 && !left.empty(); ++pass)
    {
        std::vector<std::wstring> next;
        for (const std::wstring &f : left)
        {
            HMODULE m = LoadLibraryExW(f.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (m != nullptr) ++loaded;   // kept loaded for the process (see g_fx)
            else next.push_back(f);
        }
        if (next.size() == left.size()) break;
        left.swap(next);
    }
}
void preload(const std::wstring &dll_dir, unsigned &loaded, unsigned &seen)
{
    preload_dir(dll_dir, loaded, seen);
    // <root>\bin\NVVideoEffects.dll -> <root>\features\<...framegeneration...>\bin
    std::wstring d = with_slash(dll_dir);
    d.pop_back();
    const size_t cut = d.find_last_of(L"\\/");
    if (cut == std::wstring::npos) return;
    const std::wstring feats = with_slash(d.substr(0, cut)) + L"features\\";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((feats + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        std::wstring n = fd.cFileName;
        for (wchar_t &c : n) c = (wchar_t)towlower(c);
        if (n.find(L"framegeneration") == std::wstring::npos) continue;
        const std::wstring bin = feats + fd.cFileName + L"\\bin";
        if (dir_exists(bin)) preload_dir(bin, loaded, seen);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// LR200 (MF1): the folder holding NVVideoEffects.dll, searched in the order
// below - VFGPath, mgpu\vfg, the installer's shared copy, NV_VIDEO_EFFECTS_PATH,
// Program Files. File checks only: nothing is loaded.
bool locate_runtime(const std::wstring &path, const std::wstring &addon, std::wstring &dir)
{
    std::wstring roots[5];
    roots[0] = path;
    if (!addon.empty()) roots[1] = addon + L"mgpu\\vfg";
    {   // LR141 (VF4): where the installer puts NVIDIA's runtime, once for all games
        wchar_t la[MAX_PATH] = {};
        const DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
        if (ln > 0 && ln < MAX_PATH) roots[4] = std::wstring(la) + L"\\Atomic MGPU\\vfg";
    }
    wchar_t env[MAX_PATH * 2] = {};
    const DWORD en = GetEnvironmentVariableW(L"NV_VIDEO_EFFECTS_PATH", env, MAX_PATH * 2);
    if (en > 0 && en < MAX_PATH * 2 && wcscmp(env, L"USE_APP_PATH") != 0) roots[2] = env;
    wchar_t pf[MAX_PATH] = {};
    const DWORD pn = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
    if (pn > 0 && pn < MAX_PATH) roots[3] = std::wstring(pf) + L"\\NVIDIA Corporation\\NVIDIA Video Effects";
    bool found = false;
    // Order: VFGPath, mgpu\vfg, the installer's shared copy, NV_VIDEO_EFFECTS_PATH, Program Files.
    static const int order[5] = { 0, 1, 4, 2, 3 };
    for (int i = 0; i < 5 && !found; ++i) found = find_dll(roots[order[i]], 4, dir);
    return found;
}

bool vfx_up(char *why, size_t wn)
{
    if (g_fx_tried)
    {
        if (!g_fx_ok) snprintf(why, wn, "the VFX SDK runtime was not usable earlier in this run");
        return g_fx_ok;
    }
    g_fx_tried = true;
    std::wstring path, addon;
    bool legacy = false;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mx);
        path = g_path; addon = g_addon; legacy = g_dll_dir;
    }
    std::wstring dir;
    const bool found = locate_runtime(path, addon, dir);
    if (!found)
    {
        snprintf(why, wn, "NVIDIA's VFX runtime (NVVideoEffects.dll) was not found - set it up with the installer's "
                 "\"NVIDIA VFG frame generation...\" (it downloads NVIDIA's runtime from NVIDIA), or set VFGPath in "
                 "mgpu.ini to its folder");
        return false;
    }
    g_sdk_dir = dir;
    const std::string d8 = narrow(dir);
    unsigned loaded = 0, seen = 0;
    if (legacy)
    {
        dll_dir_set(dir);
        g_fx.m = LoadLibraryExW((dir + L"NVVideoEffects.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (file_exists(dir + L"NVCVImage.dll"))
            g_fx.cv = LoadLibraryExW((dir + L"NVCVImage.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        dll_dir_restore();
    }
    else
    {
        preload(dir, loaded, seen);
        const DWORD fl = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
        g_fx.m = LoadLibraryExW((dir + L"NVVideoEffects.dll").c_str(), nullptr, fl);
        if (file_exists(dir + L"NVCVImage.dll")) g_fx.cv = LoadLibraryExW((dir + L"NVCVImage.dll").c_str(), nullptr, fl);
    }
    if (g_fx.m == nullptr)
    {
        snprintf(why, wn, "NVVideoEffects.dll in %s would not load (error %lu)%s", d8.c_str(), (unsigned long)GetLastError(),
                 legacy ? "" : " - if NVIDIA's runtime cannot find its own files this way, try VFGDllDirectory=1");
        return false;
    }
    getp(g_fx.m, g_fx.GetVersion, "NvVFX_GetVersion");
    getp(g_fx.m, g_fx.CreateEffect, "NvVFX_CreateEffect");
    getp(g_fx.m, g_fx.DestroyEffect, "NvVFX_DestroyEffect");
    getp(g_fx.m, g_fx.SetU32, "NvVFX_SetU32");
    getp(g_fx.m, g_fx.SetS32, "NvVFX_SetS32");
    getp(g_fx.m, g_fx.SetCudaStream, "NvVFX_SetCudaStream");
    getp(g_fx.m, g_fx.SetImage, "NvVFX_SetImage");
    getp(g_fx.m, g_fx.Load, "NvVFX_Load");
    getp(g_fx.m, g_fx.Run, "NvVFX_Run");
    getp(g_fx.m, g_fx.CudaStreamCreate, "NvVFX_CudaStreamCreate");
    getp(g_fx.m, g_fx.CudaStreamDestroy, "NvVFX_CudaStreamDestroy");
    HMODULE cvm = g_fx.cv != nullptr ? g_fx.cv : g_fx.m;
    getp(cvm, g_fx.ImageInit, "NvCVImage_Init");
    getp(cvm, g_fx.ErrorString, "NvCV_GetErrorStringFromCode");
    if (g_fx.ImageInit == nullptr && cvm != g_fx.m) getp(g_fx.m, g_fx.ImageInit, "NvCVImage_Init");
    if (g_fx.ErrorString == nullptr && cvm != g_fx.m) getp(g_fx.m, g_fx.ErrorString, "NvCV_GetErrorStringFromCode");
    if (!g_fx.CreateEffect || !g_fx.DestroyEffect || !g_fx.SetU32 || !g_fx.SetS32 || !g_fx.SetCudaStream ||
        !g_fx.SetImage || !g_fx.Load || !g_fx.Run || !g_fx.CudaStreamCreate || !g_fx.CudaStreamDestroy ||
        !g_fx.ImageInit)
    {
        snprintf(why, wn, "the VFX SDK runtime in %s lacks a function VFG needs (an older SDK? VFG needs 1.3)", d8.c_str());
        return false;
    }
    g_fx_ok = true;
    unsigned ver = 0;
    const bool have_ver = g_fx.GetVersion != nullptr && g_fx.GetVersion(&ver) == abi::CV_SUCCESS;
    if (legacy)
        say("i", "[MGPU][VFG] NVIDIA VFX SDK runtime loaded from %s (version 0x%08X%s) - VFGDllDirectory=1: the DLL "
            "directory is set to it while NVIDIA's runtime loads and builds.", d8.c_str(), ver, have_ver ? "" : " unknown");
    else
        say("i", "[MGPU][VFG] NVIDIA VFX SDK runtime loaded from %s (version 0x%08X%s) by scoped loading: %u of %u DLL(s) "
            "of the runtime and the VFG feature preloaded by full path; the process-wide DLL directory is not changed.",
            d8.c_str(), ver, have_ver ? "" : " unknown", loaded, seen);
    return true;
}

bool fmt_map(DXGI_FORMAT f, int *cvf, int *cvt)
{
    switch (f)
    {
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        *cvf = abi::PF_RGB10A2; *cvt = abi::CT_P32; return true;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        *cvf = abi::PF_RGBA; *cvt = abi::CT_U8; return true;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        *cvf = abi::PF_BGRA; *cvt = abi::CT_U8; return true;
    default:
        return false;
    }
}

// ---- release: bounded; false = completion not confirmed, NOTHING freed ----
bool release_pack(pack *p, unsigned wait_ms)
{
    if (p == nullptr) return true;
    const bool has_cuda = p->stream != nullptr || p->eff != nullptr || p->tmp != 0;
    bool any_em = false;
    for (unsigned i = 0; i < 5u; ++i) any_em = any_em || p->em[i] != nullptr || p->dp[i] != 0;
    if (has_cuda || any_em)
    {
        ctx_scope cs;
        if (!cs.ok) return false;
        if (!stream_idle(p->stream, (double)wait_ms)) return false;
        if (p->eff != nullptr) g_fx.DestroyEffect(p->eff);
        if (p->stream != nullptr) (void)g_fx.CudaStreamDestroy(p->stream);
        if (p->tmp != 0) (void)g_cu.MemFree(p->tmp);
        for (unsigned i = 0; i < 5u; ++i)
        {
            if (p->dp[i] != 0) (void)g_cu.MemFree(p->dp[i]);   // a mapped buffer is freed with cuMemFree
            if (p->em[i] != nullptr) (void)g_cu.DestroyExternalMemory(p->em[i]);
        }
    }
    for (unsigned i = 0; i < 5u; ++i)
        if (p->buf[i] != nullptr) p->buf[i]->Release();
    delete p;   // drops its device reference
    return true;
}

// Objects that could not be released are kept here for the process (never freed).
std::mutex g_kept_mx;
std::vector<pack *> g_kept_partial;
void drop_partial(pack *p)
{
    if (release_pack(p, WORKER_RELEASE_MS)) return;
    std::lock_guard<std::mutex> lk(g_kept_mx);
    g_kept_partial.push_back(p);
    say("w", "[MGPU][VFG] a half-built preparation could not be confirmed idle on the GPU - its objects are kept.");
}

// ---- build: runs on the owned worker ----
pack *build(const key &k, const std::function<bool()> &cancelled, std::string &why_out)
{
    char why[600] = "";
    auto fail = [&](pack *p) -> pack * {
        if (p != nullptr) drop_partial(p);
        why_out = why;
        return nullptr;
    };
    auto cancel = [&](pack *p) -> pack * {
        snprintf(why, sizeof why, "superseded or shut down while preparing");
        return fail(p);
    };
    if (!k.dev) { snprintf(why, sizeof why, "no device"); return fail(nullptr); }
    const LUID luid = k.dev->GetAdapterLuid();
    {
        std::lock_guard<std::mutex> lk(g_init_mx);
        if (!cuda_up(luid, why, sizeof why)) return fail(nullptr);
        if (!vfx_up(why, sizeof why)) return fail(nullptr);
    }
    if (cancelled()) return cancel(nullptr);
    ctx_scope cs;   // LR140: the worker's own thread, but scoped all the same
    if (!cs.ok) { snprintf(why, sizeof why, "the neural card's CUDA context could not be made current"); return fail(nullptr); }
    int cvf = 0, cvt = 0;
    if (!fmt_map(k.fmt, &cvf, &cvt)) { snprintf(why, sizeof why, "frame format %d is not one VFG takes", (int)k.fmt); return fail(nullptr); }

    pack *p = new pack();
    p->dev = k.dev;
    p->w = k.w; p->h = k.h; p->fmt = k.fmt; p->outs = k.outs; p->quality = k.quality;
    ID3D12Device *dev = k.dev.get();

    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = k.w; td.Height = k.h; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = k.fmt; td.SampleDesc.Count = 1; td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    UINT rows = 0; UINT64 row_bytes = 0, total = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &p->fp, &rows, &row_bytes, &total);
    p->bytes = total;
    if (total == 0 || total == ~0ull) { snprintf(why, sizeof why, "no copy layout for %ux%u", k.w, k.h); return fail(p); }

    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    const D3D12_RESOURCE_ALLOCATION_INFO ai = dev->GetResourceAllocationInfo(0, 1, &bd);
    const unsigned nbuf = 2u + k.outs;
    for (unsigned i = 0; i < nbuf; ++i)
    {
        HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                  IID_PPV_ARGS(&p->buf[i]));
        if (FAILED(hr)) { p->buf[i] = nullptr; snprintf(why, sizeof why, "shared buffer %u failed (0x%08X)", i, (unsigned)hr); return fail(p); }
        HANDLE sh = nullptr;
        hr = dev->CreateSharedHandle(p->buf[i], nullptr, GENERIC_ALL, nullptr, &sh);
        if (FAILED(hr) || sh == nullptr) { snprintf(why, sizeof why, "shared handle %u failed (0x%08X)", i, (unsigned)hr); return fail(p); }
        abi::cu_ext_mem_handle_desc md{};
        md.type = abi::EXT_MEM_D3D12_RESOURCE;
        md.handle.win32.handle = sh;
        md.size = ai.SizeInBytes;
        md.flags = abi::EXT_MEM_DEDICATED;
        abi::CUresult r = g_cu.ImportExternalMemory(&p->em[i], &md);
        CloseHandle(sh);
        if (r != abi::R_SUCCESS) { p->em[i] = nullptr; snprintf(why, sizeof why, "CUDA import of buffer %u failed (%d)", i, r); return fail(p); }
        abi::cu_ext_mem_buffer_desc mb{};
        mb.offset = 0; mb.size = total;
        r = g_cu.ExternalMemoryGetMappedBuffer(&p->dp[i], p->em[i], &mb);
        if (r != abi::R_SUCCESS) { p->dp[i] = 0; snprintf(why, sizeof why, "CUDA mapping of buffer %u failed (%d)", i, r); return fail(p); }
    }
    abi::CUresult r = g_cu.MemAlloc(&p->tmp, (size_t)total);
    if (r != abi::R_SUCCESS) { p->tmp = 0; snprintf(why, sizeof why, "CUDA output buffer failed (%d)", r); return fail(p); }
    const int pitch = (int)p->fp.Footprint.RowPitch;
    abi::NvCV_Status s = abi::CV_SUCCESS;
    for (unsigned i = 0; i < 2u && s == abi::CV_SUCCESS; ++i)
        s = g_fx.ImageInit(&p->img[i], k.w, k.h, pitch, (void *)p->dp[i], cvf, cvt, abi::LAYOUT_CHUNKY, abi::MEM_CUDA);
    if (s == abi::CV_SUCCESS)
        s = g_fx.ImageInit(&p->img_out, k.w, k.h, pitch, (void *)p->tmp, cvf, cvt, abi::LAYOUT_CHUNKY, abi::MEM_CUDA);
    if (s != abi::CV_SUCCESS) { snprintf(why, sizeof why, "NvCVImage_Init failed (%d %s)", s, cv_err(s)); return fail(p); }
    if (cancelled()) return cancel(p);

    bool legacy = false;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mx);
        legacy = g_dll_dir;
    }
    {
        std::lock_guard<std::mutex> lk(g_init_mx);
        if (!g_gpu_set)
        {
            s = g_fx.SetS32(nullptr, abi::P_GPU, g_ord);
            if (s != abi::CV_SUCCESS)
            {
                snprintf(why, sizeof why, "NVIDIA's runtime would not select the neural card (GPU %d: %d %s)", g_ord, s, cv_err(s));
                return fail(p);
            }
            g_gpu_set = true;   // only after it succeeded
        }
        if (legacy) dll_dir_set(g_sdk_dir);   // VFGDllDirectory=1: while the effect is made and loaded
        s = g_fx.CudaStreamCreate(&p->stream);
        if (s != abi::CV_SUCCESS) p->stream = nullptr;
        if (s == abi::CV_SUCCESS) s = g_fx.CreateEffect(abi::FX_VIDEO_FRAME_GENERATION, &p->eff);
        if (s != abi::CV_SUCCESS || p->eff == nullptr)
        {
            if (legacy) dll_dir_restore();
            p->eff = nullptr;
            snprintf(why, sizeof why, "VideoFrameGeneration could not be created (%d %s) - is the VFG feature installed?%s",
                     s, cv_err(s), legacy ? "" : " If it is, try VFGDllDirectory=1.");
            return fail(p);
        }
        s = g_fx.SetCudaStream(p->eff, abi::P_CUDA_STREAM, p->stream);
        if (s == abi::CV_SUCCESS) s = g_fx.SetU32(p->eff, abi::P_INPUT_WIDTH, k.w);
        if (s == abi::CV_SUCCESS) s = g_fx.SetU32(p->eff, abi::P_INPUT_HEIGHT, k.h);
        if (s == abi::CV_SUCCESS) s = g_fx.SetU32(p->eff, abi::P_MODE, (unsigned)k.quality);
        if (s == abi::CV_SUCCESS) s = g_fx.SetImage(p->eff, abi::P_INPUT_IMAGE_0, &p->img[0]);
        if (s == abi::CV_SUCCESS) s = g_fx.SetImage(p->eff, abi::P_INPUT_IMAGE_1, &p->img[1]);
        if (s == abi::CV_SUCCESS) s = g_fx.SetImage(p->eff, abi::P_OUTPUT_IMAGE_0, &p->img_out);
        if (s == abi::CV_SUCCESS)
        {
            // Optional: NVIDIA's own scene-cut check (a cut is copied, not blended).
            const abi::NvCV_Status a = g_fx.SetU32(p->eff, abi::P_AUTO_SHOT_CHANGE, 1u);
            const abi::NvCV_Status b = g_fx.SetU32(p->eff, abi::P_SHOT_CHANGE, 0u);
            if (a != abi::CV_SUCCESS || b != abi::CV_SUCCESS)
                say("w", "[MGPU][VFG] scene-cut settings were not taken (%d / %d) - VFG runs without them.", a, b);
        }
        if (s == abi::CV_SUCCESS && cancelled())
        {
            if (legacy) dll_dir_restore();
            return cancel(p);
        }
        if (s == abi::CV_SUCCESS) s = g_fx.Load(p->eff);   // the long part, the first time
        if (legacy) dll_dir_restore();
    }
    if (s != abi::CV_SUCCESS) { snprintf(why, sizeof why, "VFG setup/load failed (%d %s)", s, cv_err(s)); return fail(p); }
    // LR145: one warm-up run here on the worker, so any one-time work NVIDIA's runtime does
    // on its first Run is not paid by the first in-game group (whose wait is 0.5 s).
    if (cancelled()) return cancel(p);
    s = g_fx.SetU32(p->eff, abi::P_FRAME_MULTIPLIER, 2u);
    if (s == abi::CV_SUCCESS) s = g_fx.SetU32(p->eff, abi::P_FRAME_INDEX, 1u);
    if (s == abi::CV_SUCCESS)
    {
        s = g_fx.Run(p->eff, 1);
        if (!stream_idle(p->stream, WARMUP_WAIT_MS))
        {
            snprintf(why, sizeof why, "VFG's first (warm-up) run did not finish within %.0f s", WARMUP_WAIT_MS / 1000.0);
            return fail(p);   // fail keeps the objects if CUDA still cannot confirm it is idle
        }
    }
    if (s != abi::CV_SUCCESS) { snprintf(why, sizeof why, "VFG's first (warm-up) run failed (%d %s)", s, cv_err(s)); return fail(p); }
    return p;
}

// ---- the owned worker thread ----
struct thunk
{
    std::function<void()> fn;
    HMODULE self;
};
DWORD WINAPI worker_main(void *a)
{
    thunk *t = static_cast<thunk *>(a);
    const HMODULE self = t->self;
    t->fn();
    delete t;
    FreeLibraryAndExitThread(self, 0);   // the module reference this thread held; never returns
}
bool spawn_owned(std::function<void()> fn)
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(reinterpret_cast<void *>(&worker_main)), &self) ||
        self == nullptr)
        return false;
    thunk *t = new thunk{ std::move(fn), self };
    HANDLE h = CreateThread(nullptr, 0, &worker_main, t, 0, nullptr);
    if (h == nullptr)
    {
        delete t;
        FreeLibrary(self);
        return false;
    }
    CloseHandle(h);   // owned through the module reference and vfg_life's state, never joined
    return true;
}

using life_t = mgpu::vfg::life<key, pack>;
life_t &L()
{
    // Never destroyed: a static destructor would run at DLL detach, under the loader lock.
    static life_t *l = [] {
        life_t::hooks h;
        h.build = [](const key &k, const std::function<bool()> &cancelled, std::string &why) {
            const auto t0 = std::chrono::steady_clock::now();
            pack *p = build(k, cancelled, why);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (p != nullptr)
                say("i", "[MGPU][VFG] ready after %.1f s (%ux%u, %u in-between frame(s)).", s, k.w, k.h, k.outs);
            else
                say("e", "[MGPU][VFG] not started: %s. Frames are shown without in-between frames.", why.c_str());
            return p;
        };
        h.release = [](pack *p, unsigned wait_ms) { return release_pack(p, wait_ms); };
        h.spawn = [](std::function<void()> fn) { return spawn_owned(std::move(fn)); };
        return new life_t(std::move(h), WORKER_RELEASE_MS);
    }();
    return *l;
}
}  // namespace

namespace mgpu
{
namespace vfg
{
void configure(int quality, const wchar_t *path, const wchar_t *addon_dir, bool dll_directory)
{
    std::lock_guard<std::mutex> lk(g_cfg_mx);
    g_quality = quality < 0 ? 0 : (quality > 2 ? 2 : quality);
    g_path = path != nullptr ? path : L"";
    g_addon = addon_dir != nullptr ? addon_dir : L"";
    g_dll_dir = dll_directory;
}

bool runtime_found()
{
    std::wstring path, addon, dir;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mx);
        path = g_path; addon = g_addon;
    }
    return locate_runtime(path, addon, dir);
}

bool format_ok(DXGI_FORMAT f)
{
    int a = 0, b = 0;
    return fmt_map(f, &a, &b);
}

void prepare(ID3D12Device *dev, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned outs)
{
    if (dev == nullptr || w == 0 || h == 0 || outs == 0 || outs > 3u) return;
    int q = 0;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mx);
        q = g_quality;
    }
    // Every frame calls this: the cheap check first, a full key (which holds the device) only on a change.
    if (L().wanted_check([&](const key &k) {
            return k.dev.get() == dev && k.w == w && k.h == h && k.fmt == fmt && k.outs == outs && k.quality == q;
        }))
        return;
    if (!format_ok(fmt))
    {
        static std::atomic<int> said{ 0 };
        if (said.fetch_add(1) < 3)
            say("w", "[MGPU][VFG] cannot run: frame format %d is not one VFG takes (10-bit RGB or 8-bit RGBA/BGRA only).", (int)fmt);
        return;
    }
    say("i", "[MGPU][VFG] preparing NVIDIA Video Frame Generation for %ux%u, %u in-between frame(s), quality %s - "
        "the FIRST time for a size and quality this can take several minutes while NVIDIA's runtime builds its "
        "engines; frames are shown without in-between frames until it is ready.",
        w, h, outs, q == 0 ? "low" : (q == 1 ? "medium" : "high"));
    key k;
    k.dev = hold(dev);
    k.w = w; k.h = h; k.fmt = fmt; k.outs = outs; k.quality = q;
    L().request(k, REPLACE_RELEASE_MS);
}

status state() { return L().state(); }

bool ready_for(ID3D12Device *dev, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned outs)
{
    return L().live_check([&](const key &k) {
        return k.dev.get() == dev && k.w == w && k.h == h && k.fmt == fmt && k.outs >= outs;
    });
}

std::string why() { return L().why(); }

bool record_input(ID3D12GraphicsCommandList *cl, ID3D12Resource *src, unsigned slot)
{
    if (cl == nullptr || src == nullptr || slot > 1u) return false;
    return L().with_live([&](pack *p) {
        const D3D12_RESOURCE_DESC d = src->GetDesc();
        if (d.Width != p->w || d.Height != p->h || d.Format != p->fmt) return false;
        D3D12_TEXTURE_COPY_LOCATION dst{}, from{};
        dst.pResource = p->buf[slot];
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = p->fp;
        from.pResource = src;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &from, nullptr);   // the buffer is promoted from COMMON by itself
        return true;
    });
}

bool generate(unsigned prev_slot, unsigned cur_slot, unsigned n, double *ms)
{
    if (ms != nullptr) *ms = 0.0;
    if (prev_slot > 1u || cur_slot > 1u || prev_slot == cur_slot || n == 0) return false;
    abi::NvCV_Status s = abi::CV_SUCCESS;
    abi::CUresult cr = abi::R_SUCCESS;
    bool confirmed = true;
    double t = 0.0;
    const bool ok = L().with_live([&](pack *p) {
        if (n > p->outs) return false;
        const auto t0 = std::chrono::steady_clock::now();
        ctx_scope cs;   // LR140: the bridge thread's previous CUDA context comes back after
        if (!cs.ok) { cr = -1; return false; }   // nothing enqueued
        s = g_fx.SetImage(p->eff, abi::P_INPUT_IMAGE_0, &p->img[prev_slot]);
        if (s == abi::CV_SUCCESS) s = g_fx.SetImage(p->eff, abi::P_INPUT_IMAGE_1, &p->img[cur_slot]);
        if (s == abi::CV_SUCCESS) s = g_fx.SetImage(p->eff, abi::P_OUTPUT_IMAGE_0, &p->img_out);
        bool enqueued = false;
        for (unsigned i = 1; i <= n && s == abi::CV_SUCCESS && cr == abi::R_SUCCESS; ++i)
        {
            s = g_fx.SetU32(p->eff, abi::P_FRAME_MULTIPLIER, n + 1u);   // also resets the index - set it again after
            if (s == abi::CV_SUCCESS) s = g_fx.SetU32(p->eff, abi::P_FRAME_INDEX, i);
            if (s != abi::CV_SUCCESS) break;
            enqueued = true;                     // Run may have queued work even when it reports an error
            s = g_fx.Run(p->eff, 1);
            if (s == abi::CV_SUCCESS) cr = g_cu.MemcpyDtoDAsync(p->dp[1u + i], p->tmp, (size_t)p->bytes, p->stream);
        }
        // Whatever happened above, nothing of this pack is reused before CUDA is idle.
        bool late = false;
        if (enqueued)
        {
            confirmed = stream_idle(p->stream, GENERATE_WAIT_MS);
            // LR145: one slow group (alt-tab, the card busy elsewhere) used to stop VFG for the
            // whole run. Wait a bounded while longer first; a group confirmed late is only skipped.
            if (!confirmed) { late = true; confirmed = stream_idle(p->stream, GENERATE_LATE_MS); }
        }
        t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!confirmed)
        {
            L().poison(p, "CUDA did not confirm VFG's work finished within 3 s - VFG stopped for this run, its "
                          "objects are kept");
            return false;
        }
        if (late)
        {
            static std::atomic<int> said{ 0 };
            if (said.fetch_add(1) < 3)
                say("w", "[MGPU][VFG] a group took %.0f ms (over 0.5 s) - shown without in-between frames; VFG carries "
                    "on. (Said at most 3 times.)", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            return false;
        }
        return s == abi::CV_SUCCESS && cr == abi::R_SUCCESS;
    });
    if (ms != nullptr) *ms = t;
    {
        std::lock_guard<std::mutex> lc(g_cnt_mx);
        if (ok)
        {
            ++g_cnt.groups; g_cnt.frames += n; g_cnt.ms_sum += t;
            if (t > g_cnt.ms_max) g_cnt.ms_max = t;
        }
        else ++g_cnt.failed;
    }
    if (!confirmed)
        say("e", "[MGPU][VFG] CUDA did not confirm VFG's work finished within %.0f ms - VFG is stopped for this run and "
            "its buffers are kept (never reused or freed under the GPU).", GENERATE_WAIT_MS + GENERATE_LATE_MS);
    else if (!ok && (s != abi::CV_SUCCESS || cr != abi::R_SUCCESS))
    {
        static std::atomic<int> said{ 0 };
        if (said.fetch_add(1) < 3)
            say("w", "[MGPU][VFG] generation failed (VFX %d %s, CUDA %d) - this group is shown without in-between "
                "frames. (Said at most 3 times.)", s, cv_err(s), cr);
    }
    return ok;
}

bool record_outputs(ID3D12GraphicsCommandList *cl, ID3D12Resource *const *dst, unsigned n, int hud, unsigned prev_slot,
                    unsigned cur_slot, unsigned long long frame)
{
    if (cl == nullptr || dst == nullptr || n == 0) return false;
    return L().with_live([&](pack *p) {
        if (n > p->outs) return false;
        for (unsigned i = 0; i < n; ++i)
        {
            if (dst[i] == nullptr) return false;
            const D3D12_RESOURCE_DESC d = dst[i]->GetDesc();
            if (d.Width != p->w || d.Height != p->h || d.Format != p->fmt) return false;
        }
        // LR144 (VF6): the HUD-keep mask, when asked for and possible
        int cvf = 0, cvt = 0;
        if (hud != 0 && prev_slot <= 1u && cur_slot <= 1u && prev_slot != cur_slot && fmt_map(p->fmt, &cvf, &cvt) &&
            n <= 3u && p->fp.Footprint.RowPitch % 4u == 0u)
        {
            mgpu::vfg_hud::params hp;
            hp.dev = p->dev.get();
            hp.cl = cl;
            hp.prev = p->buf[prev_slot];
            hp.cur = p->buf[cur_slot];
            hp.gen = &p->buf[2];
            hp.dst = dst;
            hp.n = n; hp.w = p->w; hp.h = p->h;
            hp.pitch_bytes = p->fp.Footprint.RowPitch;
            hp.fmt = cvf == abi::PF_RGB10A2 ? mgpu::vfg_hud::PF_RGB10A2
                     : (cvf == abi::PF_BGRA ? mgpu::vfg_hud::PF_BGRA8 : mgpu::vfg_hud::PF_RGBA8);
            hp.debug = hud == 2;
            hp.frame = frame;   // LR150: HUD-keep continuity
            if (mgpu::vfg_hud::record(hp)) return true;
        }
        for (unsigned i = 0; i < n; ++i)
        {
            D3D12_RESOURCE_BARRIER rb{};
            rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            rb.Transition.pResource = dst[i];
            rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            rb.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            rb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            cl->ResourceBarrier(1, &rb);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = dst[i];
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = 0;
            from.pResource = p->buf[2u + i];
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = p->fp;
            cl->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            rb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            rb.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            cl->ResourceBarrier(1, &rb);
        }
        return true;
    });
}

void abandon(const char *why)
{
    const std::string w = why != nullptr ? why : "abandoned";
    bool did = false;
    L().with_live([&](pack *p) {
        L().poison(p, w);
        did = true;
        return true;
    });
    if (did) say("e", "[MGPU][VFG] %s - VFG is stopped for this run and its buffers are kept.", w.c_str());
}

void shutdown(bool keep, unsigned wait_ms) { L().shutdown(keep, wait_ms); }

counters take_counters()
{
    counters c;
    {
        std::lock_guard<std::mutex> lc(g_cnt_mx);
        c = g_cnt;
        g_cnt = counters{};
    }
    const auto st = L().counters();
    c.builds = st.builds; c.released = st.released; c.kept = st.kept_now; c.poisoned = st.poisoned;
    return c;
}
}  // namespace vfg
}  // namespace mgpu
