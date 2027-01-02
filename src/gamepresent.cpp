// gamepresent.cpp - GP1/GP2 (experiment). See gamepresent.hpp.
#include "gamepresent.hpp"
#include "crashlog.hpp"       // LR257 (PG4): guarded_game_present
#include "diag.hpp"
#include "flight_rec.hpp"
#include "gpu1_context.hpp"   // ui_ini_read, dcomp_visual_rooted, gp_brake
#include "hookprobe.hpp"      // LR154 (GP4): foreign()
#include "hc_rg_policy.hpp"    // LR158b (GP6): gppolicy::choose

#include <dxgi1_4.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>

namespace mgpu
{
namespace gamepresent
{
namespace
{

typedef HRESULT (STDMETHODCALLTYPE *present_fn)(IDXGISwapChain *, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *present1_fn)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);

const unsigned SLOT_PRESENT = 8, SLOT_PRESENT1 = 22;   // IDXGISwapChain1 vtable

std::mutex g_mx;
std::atomic<void *> g_game{nullptr};       // the game's native chain while attached
void       *g_guarded = nullptr;            // PG5 (LR272): a D3D11 game's chain that wears the table for the guard alone; under g_mx
void      **g_vt = nullptr;                 // its vtable (patched)
std::atomic<present_fn>  g_o_present{nullptr};
std::atomic<present1_fn> g_o_present1{nullptr};

std::atomic<int> g_on{-1};
std::atomic<unsigned long long> g_bridge_ms{0};     // the bridge's last S_OK Present
std::atomic<unsigned long long> g_bridge_since{0};  // start of its current unbroken run
std::atomic<bool> g_dead{false};                    // GP2: skipping off for the rest of the session

const unsigned long long WARMUP_MS = 10000ull;       // GP2: the picture runs this long before any skip
// WU1 (LR156-psc4): only a bridge stop this long starts the warm-up over. Through psc3 any gap
// over IDLE_MS did, and loading stalls kept restarting it - Windows copied the game's frames for
// the first 20-30 s of every run (J2, R1-R3). A shorter gap still lets presents through while it lasts.
const unsigned long long WARMUP_RESET_MS = 2000ull;
const unsigned long long IDLE_MS = 250ull;
std::atomic<unsigned> g_latency{2};                  // GamePresentLatency (1..3); GP3: atomic

std::atomic<bool> g_with_panel{true};                // PS5 (LR244): PanelPresentSkip - keep skipping while the panel is up on the picture

thread_local int t_depth = 0;                        // GP2: re-entry guard
// LR154 (GP4): re-entries nested inside one call. The Steam overlay patches a jump
// into dxgi's own Present and calls on through the swap chain's table, so with this
// hook in that table the two called each other until the stack ran out (crash.txt
// 2026-12-03, SW1: gameoverlayrenderer64 x3147 / this hook x3146, on the bridge's own
// present thread - the table is shared by every swap chain). attach() now refuses to
// hook over a foreign Present; this catches a hook that arrives later.
thread_local int t_re = 0;
const int GP4_LOOP = 4;
std::atomic<bool> g_loop{false};
void loop_break();

// Counters for the log. GP3 (IN51 review): atomics. The game presents from one
// thread, but the hooks sit in a vtable the bridge's own chain can share, so
// another thread can pass through them (g_reenter), and a game that presents
// from two threads would race plain counters. Relaxed: they are statistics.
using acnt = std::atomic<unsigned long long>;
acnt g_skip{0}, g_pass_hidden{0}, g_pass_idle{0}, g_pass_warm{0}, g_pass_other{0};
acnt g_timeouts{0}, g_timeouts_all{0}, g_reenter{0};
acnt g_wait_us{0}, g_wait_max_us{0};        // brake waits, microseconds
acnt g_log_ms{0};
std::atomic<bool> g_said_first{false};
// GP3: calls inside hk_present / hk_present1 right now. unpatch waits for them
// to leave before reporting the hooks gone, so teardown never races a call
// still running our code. t_in: this thread's own share (it may unpatch from
// inside a call and must not wait for itself).
std::atomic<int> g_inflight{0};
thread_local int t_in = 0;
struct inflight { inflight() { ++t_in; g_inflight.fetch_add(1, std::memory_order_acq_rel); }
                  ~inflight() { g_inflight.fetch_sub(1, std::memory_order_acq_rel); --t_in; } };
std::atomic<bool> g_streak{false};   // TL1: atomic, detach() writes it too                               // the last game Present was skipped
acnt g_ovr_at_start{0};                              // the hand-over's overrun count when skipping began

void name_of(void *a, char *out, size_t n)
{
    HMODULE m = nullptr;
    if (a != nullptr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                           (LPCWSTR)a, &m) && m != nullptr)
    {
        wchar_t p[MAX_PATH] = L"";
        GetModuleFileNameW(m, p, MAX_PATH);
        const wchar_t *b = wcsrchr(p, L'\\');
        snprintf(out, n, "%ls+0x%llx", b ? b + 1 : p, (unsigned long long)((uintptr_t)a - (uintptr_t)m));
    }
    else snprintf(out, n, "0x%p", a);
}

bool patch(void **slot, void *fn)
{
    DWORD prot = 0;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &prot)) return false;
    InterlockedExchangePointer(slot, fn);
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void *), prot, &dummy);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void *));
    return true;
}

double now_ms()
{
    LARGE_INTEGER q{}, f{};
    QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    return f.QuadPart ? (double)q.QuadPart * 1000.0 / (double)f.QuadPart : 0.0;
}

void stop(const char *why)
{
    if (g_dead.exchange(true)) return;
    char l[400];
    snprintf(l, sizeof l, "[MGPU][GP2] skipping STOPPED for this session: %s. The game's own frames go to the screen "
             "again; nothing else changes.", why);
    mgpu::diag::warn(l);
}

void log_window(unsigned long long now)
{
    unsigned long long last = g_log_ms.load(std::memory_order_relaxed);
    if (last == 0) { g_log_ms.compare_exchange_strong(last, now); return; }
    if (now - last < 30000ull) return;
    if (!g_log_ms.compare_exchange_strong(last, now)) return;   // another thread took this window
    const unsigned long long sk = g_skip.exchange(0), ph = g_pass_hidden.exchange(0), pi = g_pass_idle.exchange(0),
                             pw = g_pass_warm.exchange(0), po = g_pass_other.exchange(0), to = g_timeouts.exchange(0),
                             re = g_reenter.exchange(0), wu = g_wait_us.exchange(0), wm = g_wait_max_us.exchange(0);
    char l[520];
    snprintf(l, sizeof l, "[MGPU][GP2] last 30 s: game presents skipped %llu, let through %llu (picture not on screen "
             "%llu, bridge not presenting %llu, warming up %llu, other %llu) | brake waited %.2f ms on average, %.1f ms "
             "longest, timed out %llu | re-entered %llu%s.",
             sk, ph + pi + pw + po, ph, pi, pw, po, sk ? (double)wu / 1000.0 / (double)sk : 0.0, (double)wm / 1000.0,
             to, re, g_dead.load() ? " | STOPPED for this session" : "");
    mgpu::diag::info(l);
}

// PS1 (LR156-psc1): is the neural picture on screen over the game's window?
// LR155 asked only dcomp_visual_rooted(), which is true only with DcompOverlay=1
// (the picture composed onto the game's window). With DcompOverlay=0 the picture
// is the bridge's own window and that flag never goes up, so GP2/GP5 let every
// Present through (run J, 2026-12-04: 0 skipped, 2,135 "picture not on screen").
// Own-window mode: bw_on_top() - the bridge window is live, top-most over the
// game's window, the game (or this process) is in front, and the picture is not
// stepped aside (CTRL+ALT+F6, the ReShade console, a size change). The panel
// drawn on the picture (BT5) let presents through as well until LR244 (PS5): the
// picture is still on top then, so Windows composed two full pictures on one
// monitor and the bridge's Present call went from 2.5 to 7.5 ms (RoboCop,
// 2026-12-24: 214 -> 98-116 fps). PanelPresentSkip=0 brings that back. Logged once per mode.
bool picture_up()
{
    static std::atomic<int> said{-1};
    const bool overlay = mgpu::gpu1::dcomp_overlay_mode();
    const int m = overlay ? 1 : 0;
    if (said.exchange(m) != m)
        mgpu::diag::info(overlay
            ? "[MGPU][PS1] picture check: DcompOverlay=1 - the game's Present may be skipped while the picture is "
              "composed onto the game's window."
            : "[MGPU][PS1] picture check: the bridge's own window (DcompOverlay=0) - the game's Present may be skipped "
              "while that window is on top of the game's window; CTRL+ALT+F6, the ReShade console or another program in "
              "front lets the game's frames through again. The panel on the picture does so only with PanelPresentSkip=0.");
    if (overlay) return mgpu::gpu1::dcomp_visual_rooted();
    return mgpu::gppolicy::picture_covers(mgpu::gpu1::bw_on_top(), mgpu::gpu1::bw_panel(),
                                          g_with_panel.load(std::memory_order_relaxed), mgpu::gpu1::size_differs());   // PS5 (LR244)
}

// One game Present: true = it was skipped (the caller returns S_OK).
bool try_skip(UINT flags)
{
    const unsigned long long now = GetTickCount64();
    log_window(now);
    if (g_dead.load()) { ++g_pass_other; g_streak = false; return false; }
    if (flags & DXGI_PRESENT_TEST) { ++g_pass_other; return false; }
    const unsigned long long b = g_bridge_ms.load(std::memory_order_relaxed);
    if (b == 0 || now - b > IDLE_MS) { ++g_pass_idle; g_streak = false; return false; }
    // PS1 (LR156-psc1): only asked once the bridge is presenting neural frames, so
    // dcomp_overlay_mode() (latched on its first call) is long decided by then.
    if (!picture_up()) { ++g_pass_hidden; g_streak = false; return false; }
    const unsigned long long since = g_bridge_since.load(std::memory_order_relaxed);
    if (since == 0 || now - since < WARMUP_MS) { ++g_pass_warm; g_streak = false; return false; }

    // The brake: what the real Present would have waited for.
    unsigned long long ovr = 0;
    const double t0 = now_ms();
    const int r = mgpu::gpu1::gp_brake(g_latency.load(std::memory_order_relaxed), 100u, &ovr);
    const double w = now_ms() - t0;
    mgpu::flight::game_wait(w);   // FL1 (LR241): a wait on purpose, not the game's own time
    if (r == 2) { stop("a graphics device reported lost (a fence read 2^64-1)"); ++g_pass_other; return false; }
    if (r == 3) { ++g_pass_idle; g_streak = false; return false; }
    if (r == 1)
    {
        // The render card is far behind: let the real Present throttle this frame.
        ++g_timeouts; ++g_pass_other; g_streak = false;
        if (++g_timeouts_all >= 5) stop("the brake timed out 5 times (the render card fell more than 100 ms behind)");
        return false;
    }
    if (!g_streak.load()) { g_streak = true; g_ovr_at_start.store(ovr); }
    else if (ovr > g_ovr_at_start.load()) { stop("the frame hand-over overran while game presents were skipped"); ++g_pass_other; return false; }

    ++g_skip;
    const unsigned long long wus = (unsigned long long)(w * 1000.0);
    g_wait_us.fetch_add(wus, std::memory_order_relaxed);
    unsigned long long mx = g_wait_max_us.load(std::memory_order_relaxed);
    while (wus > mx && !g_wait_max_us.compare_exchange_weak(mx, wus, std::memory_order_relaxed)) {}
    if (!g_said_first.exchange(true))
    {
        mgpu::diag::info("[MGPU][GP2] first game Present skipped (after the 10 s warm-up): the game's own frames no "
                         "longer reach the screen while the neural picture is up. Check PresentMon: the game's swap "
                         "chain should show almost no presents, the bridge's its full rate.");
    }
    return true;
}

HRESULT STDMETHODCALLTYPE hk_present(IDXGISwapChain *sc, UINT sync, UINT flags)
{
    inflight in;   // GP3
    present_fn o = g_o_present.load(std::memory_order_acquire);
    if (t_depth > 0)   // called from inside ourselves: straight through
    {
        ++g_reenter;
        if (t_re >= GP4_LOOP) { loop_break(); return S_OK; }   // LR154 (GP4): a loop - this one frame is not shown
        struct re { re() { ++t_re; } ~re() { --t_re; } } r;
        return o(sc, sync, flags);
    }
    struct guard { guard() { ++t_depth; } ~guard() { --t_depth; } } gd;
    if ((void *)sc == g_game.load(std::memory_order_acquire))
    {
        if (!(flags & DXGI_PRESENT_TEST)) mgpu::gpu1::stream_on_submitted();   // LR247 (SA2)
        if (try_skip(flags)) return S_OK;
    }
    return o(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE hk_present1(IDXGISwapChain1 *sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *pp)
{
    inflight in;   // GP3
    present1_fn o = g_o_present1.load(std::memory_order_acquire);
    if (t_depth > 0)
    {
        ++g_reenter;
        if (t_re >= GP4_LOOP) { loop_break(); return S_OK; }   // LR154 (GP4)
        struct re { re() { ++t_re; } ~re() { --t_re; } } r;
        return o(sc, sync, flags, pp);
    }
    struct guard { guard() { ++t_depth; } ~guard() { --t_depth; } } gd;
    if ((void *)sc == g_game.load(std::memory_order_acquire))
    {
        if (!(flags & DXGI_PRESENT_TEST)) mgpu::gpu1::stream_on_submitted();   // LR247 (SA2)
        if (try_skip(flags)) return S_OK;
    }
    return o(sc, sync, flags, pp);
}

// LR154 (GP4): a loop was caught - put the table back at once (from inside the
// call: patch() is a pointer swap, no lock is taken, so this cannot deadlock with
// attach/detach), stop skipping for the session, and say so once. The calls
// still on the stack return normally; the next Present goes straight to Windows
// (and the other program's hook), as it did before GamePresentSkip.
void loop_break()
{
    if (g_loop.exchange(true)) return;
    void **vt = g_vt;
    if (vt != nullptr)
    {
        if (vt[SLOT_PRESENT] == (void *)&hk_present) patch(&vt[SLOT_PRESENT], (void *)g_o_present.load());
        if (vt[SLOT_PRESENT1] == (void *)&hk_present1) patch(&vt[SLOT_PRESENT1], (void *)g_o_present1.load());
    }
    stop("a call loop between this hook and another program's Present hook was caught and the hook removed");
    mgpu::diag::warn("[MGPU][GP4] Present call loop caught (another program hooks Present and calls back through the "
                     "swap chain's table - the Steam overlay does): GamePresentSkip's hook is removed for this session "
                     "instead of the game crashing. One frame was not shown.");
}

// AU3: once a vtable slot has pointed at hk_present / hk_present1, this module
// stays loaded until the process exits. The in-flight count (GP3) covers a call
// from its first line to its last, but not the instructions before the counter
// goes up (a thread that read the slot just before it was put back) or after it
// goes down (the epilogue and return), and the wait is bounded at 500 ms. A
// pinned module makes all three harmless: the code those threads run can never
// be unmapped under them. Only taken when the hook was actually installed
// (GamePresentSkip=1, off by default). The add-on cannot then be unloaded
// before the game exits - ReShade does not unload add-ons earlier anyway.
void pin_self()
{
    static std::atomic<bool> pinned{false};
    if (pinned.exchange(true)) return;
    HMODULE h = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&hk_present), &h))
        mgpu::diag::info("[MGPU][GP2] add-on pinned in memory while its Present hooks may still be called (AU3).");
    else
        mgpu::diag::warn("[MGPU][GP2] could not pin the add-on in memory (AU3) - the bounded wait at unhook still applies.");
}

void unpatch_locked()
{
    if (g_vt == nullptr) return;
    bool other = false;
    if (g_vt[SLOT_PRESENT] == (void *)&hk_present) patch(&g_vt[SLOT_PRESENT], (void *)g_o_present.load());
    else other = true;
    if (g_vt[SLOT_PRESENT1] == (void *)&hk_present1) patch(&g_vt[SLOT_PRESENT1], (void *)g_o_present1.load());
    else other = true;
    if (other) mgpu::diag::warn("[MGPU][GP2] something else hooked the swap chain on top of GP2 - its slots stay as they are.");
    g_vt = nullptr;
    // GP3: new calls now go to the originals; wait (bounded - the brake caps a
    // call at ~100 ms) for calls already inside our hooks to return.
    for (int i = 0; i < 500 && g_inflight.load(std::memory_order_acquire) > t_in; ++i) Sleep(1);
    if (g_inflight.load(std::memory_order_acquire) > t_in)
        mgpu::diag::warn("[MGPU][GP2] a Present call was still inside the hook 500 ms after it was removed.");
}

// ---- LR155 (GP5): GamePresentSkip=2 - THE GAME'S SWAP CHAIN ONLY, THROUGH ITS OWN TABLE ----
//
// GP2 (=1) patches Present in the method table every DXGI swap chain shares, the
// bridge's included. The Steam overlay patches a jump into dxgi's own Present and
// calls on through the object's table, so the two called each other until the
// stack ran out (2026-12-03). GP5 leaves the shared table alone: the game's swap
// chain object alone gets a private copy of its table (every entry, plus the word
// before it), with Present and Present1 pointing here. A Present that is passed
// on runs with Windows' table put back on the object for the length of the call,
// so code that calls back through the object's table (Steam's) reaches Windows'
// Present, never this hook. The skip itself, its brake and its stop rules are
// GP2's (try_skip). The table-pointer swaps happen under a small lock that
// nothing waits inside, so detach and a Present in flight cannot leave our table
// on an object we have let go.
const size_t PV_MAX = 256;
// LR158 (GP6): one hook context per attached object instead of one shared table. Through LR157 a
// restore that timed out with a call still inside the hook was followed by the next attach
// overwriting the single private table and the shared "original table" pointer - a call still in
// flight for the old object could then read the new object's entries. Now each context keeps its
// table, its object and Windows' table for that object, and has its own in-flight count.
// LR158b (GP6): a context's table (mem) and Windows' table pointer (orig) are written ONCE, when it
// is first filled, and never again for the session - no idle time, retire delay or in-flight count
// is trusted to make a refill safe. The array is static storage, never freed. So a call that found
// a context (ctx_for) before counting itself in (ctx_in) reads exactly what it would have read a
// moment earlier. An attach may take back a used, not-live context only when the table it would
// build is identical to the stored one (same Windows table, same entries; nothing is written) -
// the usual case for a resize or a recreated swap chain of the same kind. A different table needs
// an unused context; when all 8 are used the attach is declined and logged (the swap chain keeps
// Windows' table - GamePresentSkip then does nothing for it).
const unsigned PV_CTX = 8;
struct pv_ctx
{
    void *mem[PV_MAX + 1] = {};              // [0] = the original's vtable[-1] (RTTI), then the methods. Written once.
    std::atomic<void **> orig{nullptr};      // Windows' table. Written once.
    std::atomic<void *>  obj{nullptr};       // the object that last wore it (kept after retire, for late calls)
    std::atomic<int>     inflight{0};        // calls inside the hooks through this context (diagnostic only)
    bool live = false;                       // under g_vp_mx: obj wears this table
    bool used = false;                       // under g_mx: filled (mem/orig/n fixed from now on)
    size_t n = 0;                            // under g_mx: entries copied
    std::atomic<unsigned long long> gen{0};  // written under g_mx, read by ctx_for
    void **table() { return &mem[1]; }
};
pv_ctx g_ctx[PV_CTX];
int g_ctx_live = -1;                         // under g_mx: the context the game's object wears, -1 none
unsigned long long g_ctx_gen = 0;            // under g_mx
thread_local int t_ctx_in[PV_CTX] = {};      // this thread's own calls inside each context
std::mutex g_vp_mx;                          // only around table-pointer writes and `live`

bool rd_ptr(const void *a, void **out)
{
    SIZE_T got = 0;
    return a != nullptr && ReadProcessMemory(GetCurrentProcess(), a, out, sizeof *out, &got) && got == sizeof *out;
}

bool exec_ptr(void *p)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (p == nullptr || VirtualQuery(p, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT) return false;
    const DWORD x = mbi.Protect & 0xFF;
    return x == PAGE_EXECUTE || x == PAGE_EXECUTE_READ || x == PAGE_EXECUTE_READWRITE || x == PAGE_EXECUTE_WRITECOPY;
}

void **vptr_of(void *obj) { return *reinterpret_cast<void ***>(obj); }
void set_vptr(void *obj, void **vt) { InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(obj), (PVOID)vt); }

// The context a call through our table belongs to: the one whose table the object wears, else
// (its table was put back meanwhile) the newest made for that object. -1 = none.
int ctx_for(void *obj)
{
    void **const vp = vptr_of(obj);
    for (unsigned i = 0; i < PV_CTX; ++i)
        if (g_ctx[i].table() == vp) return (int)i;
    int best = -1;
    for (unsigned i = 0; i < PV_CTX; ++i)
        if (g_ctx[i].obj.load(std::memory_order_acquire) == obj &&
            (best < 0 || g_ctx[i].gen.load(std::memory_order_acquire) > g_ctx[(unsigned)best].gen.load(std::memory_order_acquire)))
            best = (int)i;
    return best;
}

struct ctx_in
{
    int i;
    explicit ctx_in(int k) : i(k) { if (i >= 0) { ++t_ctx_in[i]; g_ctx[i].inflight.fetch_add(1, std::memory_order_acq_rel); } }
    ~ctx_in() { if (i >= 0) { g_ctx[i].inflight.fetch_sub(1, std::memory_order_acq_rel); --t_ctx_in[i]; } }
};

template <class F> HRESULT pv_forward(pv_ctx &c, void *obj, F call)
{
    void **const orig = c.orig.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lk(g_vp_mx);
        if (vptr_of(obj) == c.table()) set_vptr(obj, orig);
    }
    const HRESULT hr = call();
    {
        std::lock_guard<std::mutex> lk(g_vp_mx);
        if (c.live && c.obj.load(std::memory_order_acquire) == obj && vptr_of(obj) == orig) set_vptr(obj, c.table());
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hp_present(IDXGISwapChain *sc, UINT sync, UINT flags)
{
    inflight in;   // GP3
    const int k = ctx_for(sc);
    ctx_in cin(k);   // GP6
    if (k < 0)   // not ours any more: the object wears Windows' table again - go through it
        return (HRESULT)mgpu::crashlog::guarded_game_present(vptr_of(sc)[SLOT_PRESENT], sc, sync, flags, nullptr, false);   // PG4
    pv_ctx &c = g_ctx[(unsigned)k];
    const present_fn o = (present_fn)c.orig.load(std::memory_order_acquire)[SLOT_PRESENT];
    if (t_depth == 0 && (void *)sc == g_game.load(std::memory_order_acquire))
    {
        struct guard { guard() { ++t_depth; } ~guard() { --t_depth; } } gd;
        if (!(flags & DXGI_PRESENT_TEST)) mgpu::gpu1::stream_on_submitted();   // LR247 (SA2)
        if (try_skip(flags)) return S_OK;
    }
    return pv_forward(c, sc, [&] { return (HRESULT)mgpu::crashlog::guarded_game_present((void *)o, sc, sync, flags, nullptr, false); });   // PG4
}

HRESULT STDMETHODCALLTYPE hp_present1(IDXGISwapChain1 *sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *pp)
{
    inflight in;   // GP3
    const int k = ctx_for(sc);
    ctx_in cin(k);   // GP6
    if (k < 0)
        return (HRESULT)mgpu::crashlog::guarded_game_present(vptr_of(sc)[SLOT_PRESENT1], sc, sync, flags, pp, true);   // PG4
    pv_ctx &c = g_ctx[(unsigned)k];
    const present1_fn o = (present1_fn)c.orig.load(std::memory_order_acquire)[SLOT_PRESENT1];
    if (t_depth == 0 && (void *)sc == g_game.load(std::memory_order_acquire))
    {
        struct guard { guard() { ++t_depth; } ~guard() { --t_depth; } } gd;
        if (!(flags & DXGI_PRESENT_TEST)) mgpu::gpu1::stream_on_submitted();   // LR247 (SA2)
        if (try_skip(flags)) return S_OK;
    }
    return pv_forward(c, sc, [&] { return (HRESULT)mgpu::crashlog::guarded_game_present((void *)o, sc, sync, flags, pp, true); });   // PG4
}

// Puts Windows' table back on the live context's object (if it still wears ours) and waits,
// bounded, for calls inside that context. Under g_mx. A context with a call still inside after
// the wait is simply not reused until the call has left (GP6) - it is never overwritten.
void pv_restore_locked()
{
    if (g_ctx_live < 0) return;
    const unsigned k = (unsigned)g_ctx_live;
    pv_ctx &c = g_ctx[k];
    g_ctx_live = -1;
    {
        std::lock_guard<std::mutex> lk(g_vp_mx);
        c.live = false;
        void *const obj = c.obj.load(std::memory_order_acquire);
        if (obj != nullptr && vptr_of(obj) == c.table()) set_vptr(obj, c.orig.load(std::memory_order_acquire));
    }
    for (int i = 0; i < 500 && c.inflight.load(std::memory_order_acquire) > t_ctx_in[k]; ++i) Sleep(1);
    if (c.inflight.load(std::memory_order_acquire) > t_ctx_in[k])
        mgpu::diag::warn("[MGPU][GP6] a Present call was still inside the hook 500 ms after it was removed - harmless: "
                         "its hook context is never rewritten, so the call finishes through the same table.");
}

// Under g_mx. True when the object now wears one of our tables.
bool pv_attach_locked(void *obj, const DXGI_SWAP_CHAIN_DESC1 &d, bool guard_only = false)
{
    char l[1000];
    void **const cur = vptr_of(obj);
    for (unsigned i = 0; i < PV_CTX; ++i)
        if (g_ctx[i].used && g_ctx[i].table() == cur)   // the same object again (a resize): ours already
        {
            if (g_ctx_live >= 0 && (unsigned)g_ctx_live != i) pv_restore_locked();
            std::lock_guard<std::mutex> lk(g_vp_mx);
            g_ctx[i].live = true;
            g_ctx[i].obj.store(obj, std::memory_order_release);
            g_ctx_live = (int)i;
            return true;
        }
    pv_restore_locked();   // another object wore one: give that one back first
    void *rtti = nullptr;
    rd_ptr(cur - 1, &rtti);
    size_t n = 0;
    for (; n < PV_MAX; ++n)
    {
        void *p = nullptr;
        if (!rd_ptr(cur + n, &p) || !exec_ptr(p)) break;
    }
    if (n < (guard_only ? 29u : 41u) || n >= PV_MAX)   // PG5: IDXGISwapChain1 (29) is all the guard uses. IDXGISwapChain4 has 41 methods; no end found within PV_MAX is not a table we trust
    {
        snprintf(l, sizeof l, "[MGPU][%s] the game's swap chain method table does not look as expected (%zu entries) - "
                 "%s does nothing here.", guard_only ? "PG5" : "GP5", n, guard_only ? "the DirectX 11 Present guard" : "GamePresentSkip=2");
        mgpu::diag::warn(l);
        return false;
    }
    // GP6: would the table built from `cur` be identical to a stored one? Then that context is taken
    // back without writing anything; otherwise only an unused context may be filled.
    ::mgpu::gppolicy::ctx_view v[PV_CTX] = {};
    for (unsigned i = 0; i < PV_CTX; ++i)
    {
        pv_ctx &c = g_ctx[i];
        v[i].used = c.used;
        v[i].live = c.live;
        v[i].same_obj = c.obj.load(std::memory_order_acquire) == obj;
        bool same = c.used && c.orig.load(std::memory_order_acquire) == cur && c.n == n && c.mem[0] == rtti;
        for (size_t j = 0; same && j < n; ++j)
        {
            if (j == SLOT_PRESENT || j == SLOT_PRESENT1) continue;
            void *p = nullptr;
            same = rd_ptr(cur + j, &p) && p == c.table()[j];
        }
        v[i].same_table = same;
    }
    const ::mgpu::gppolicy::pick pk = ::mgpu::gppolicy::choose(v, PV_CTX);
    if (pk.index < 0)
    {
        mgpu::diag::warn("[MGPU][GP6] the game's swap chain is NOT hooked: all 8 hook contexts of this session hold other "
                         "tables and none is ever rewritten. GamePresentSkip does nothing for this swap chain (its frames "
                         "go to the screen); restarting the game resets this.");
        return false;
    }
    const int k = pk.index;
    pv_ctx &c = g_ctx[(unsigned)k];
    void **const t = c.table();
    if (pk.fill)   // GP6: the only place a context's table is ever written - once
    {
        c.mem[0] = rtti;
        for (size_t i = 0; i < n; ++i) rd_ptr(cur + i, &t[i]);
        for (size_t i = n; i < PV_MAX; ++i) t[i] = nullptr;
        t[SLOT_PRESENT] = (void *)&hp_present;
        t[SLOT_PRESENT1] = (void *)&hp_present1;
        c.orig.store(cur, std::memory_order_release);
        c.n = n;
        c.used = true;
    }
    c.obj.store(obj, std::memory_order_release);
    c.gen.store(++g_ctx_gen, std::memory_order_release);
    pin_self();   // AU3: the object will call into this module from now on
    {
        std::lock_guard<std::mutex> lk(g_vp_mx);
        c.live = true;
        set_vptr(obj, t);
    }
    g_ctx_live = k;
    char a[160], b[160], cn[160], who[300] = {};
    name_of(cur[SLOT_PRESENT], a, sizeof a);
    name_of(cur[SLOT_PRESENT1], b, sizeof b);
    name_of((void *)cur, cn, sizeof cn);
    const bool f = mgpu::hookprobe::foreign(cur[SLOT_PRESENT], who, sizeof who);
    if (guard_only)   // PG5 (LR272)
    {
        snprintf(l, sizeof l, "[MGPU][PG5] the DirectX 11 game's own Present is guarded: when a tool such as RivaTuner rewrites Windows' "
                 "Present while the game is in it, that one frame is not shown and the game goes on. Every frame is passed on, none is "
                 "skipped on purpose. Only this swap chain object wears the hook (%zu entries, context %d%s), 0x%p | Present %s%s%s%s. "
                 "PresentGuardDX11=0 turns it off.", n, k, pk.fill ? "" : ", reused unchanged", obj, a,
                 f ? " | another program hooks Present (" : "", f ? who : "", f ? ")" : "");
        mgpu::diag::info(l);
        return true;
    }
    snprintf(l, sizeof l, "[MGPU][GP5] ON (GamePresentSkip=2, the default since LR157; the game's swap chain only): after the picture has "
             "run 10 s, the game's own Present is skipped while the picture is on screen, with GP2's brake (the render "
             "card's frame from %u frame(s) ago, GamePresentLatency). Only this object wears the hook - a private copy of "
             "its table (%zu entries, context %d%s); the bridge's and every other swap chain are untouched. Game chain 0x%p, "
             "%u buffers, flags 0x%X | table %s | Present %s, Present1 %s%s%s.",
             g_latency.load(), n, k, pk.fill ? "" : ", reused unchanged", obj, d.BufferCount, d.Flags, cn, a, b,
             f ? " | another program hooks Present too (" : "", f ? who : "");
    if (f) strncat(l, ") - safe here: a passed-on Present runs with Windows' table in place", sizeof l - strlen(l) - 1);
    mgpu::diag::warn(l);
    return true;
}

} // namespace

bool on()
{
    int v = g_on.load(std::memory_order_relaxed);
    if (v < 0)
    {
        const int k = mgpu::gpu1::ui_ini_read("GamePresentSkip", 2);   // LR157: GP5 on by default
        v = (k == 2) ? 2 : (k != 0 ? 1 : 0);   // LR155: 2 = GP5
        int lat = mgpu::gpu1::ui_ini_read("GamePresentLatency", 2);
        g_latency.store((unsigned)(lat < 1 ? 1 : (lat > 3 ? 3 : lat)), std::memory_order_relaxed);
        g_with_panel.store(mgpu::gpu1::ui_ini_read("PanelPresentSkip", 1) != 0, std::memory_order_relaxed);   // PS5 (LR244)
        g_on.store(v);
    }
    return v != 0;
}

void stop_session(const char *why) { stop(why); mgpu::gpu1::picture_stop(why); }   // LR158; LR255 (SE1): and the picture goes

void bridge_presented()
{
    const unsigned long long now = GetTickCount64();
    const unsigned long long last = g_bridge_ms.exchange(now, std::memory_order_relaxed);
    if (last == 0 || now - last > WARMUP_RESET_MS) g_bridge_since.store(now, std::memory_order_relaxed);   // WU1
}

void attach(IUnknown *game_swapchain)
{
    if (game_swapchain == nullptr || !on()) return;
    std::lock_guard<std::mutex> lk(g_mx);
    IDXGISwapChain1 *sc1 = nullptr;
    if (FAILED(game_swapchain->QueryInterface(__uuidof(IDXGISwapChain1), (void **)&sc1)) || sc1 == nullptr)
    {
        mgpu::diag::warn("[MGPU][GP2] the game's swap chain has no IDXGISwapChain1 - GamePresentSkip does nothing here.");
        return;
    }
    const bool same = (void *)sc1 == (void *)game_swapchain;
    DXGI_SWAP_CHAIN_DESC1 d{};
    sc1->GetDesc1(&d);
    sc1->Release();
    if (!same)
    {
        mgpu::diag::warn("[MGPU][GP2] the game's swap chain answered IDXGISwapChain1 with a different pointer (a wrapper "
                         "in the way) - GamePresentSkip does nothing here.");
        return;
    }

    // LR158 (GP7): a swap chain made with a frame-latency waitable object releases that object only
    // when a Present is really consumed. A game that waits on it before each frame would stall with
    // its Presents skipped, so GamePresentSkip leaves such a swap chain alone.
    if ((d.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0)
    {
        char wl[360];
        snprintf(wl, sizeof wl, "[MGPU][GP7] the game's swap chain uses a frame-latency waitable object (flags 0x%X), "
                 "which only a real Present releases - GamePresentSkip does nothing for this game (its frames go to the "
                 "screen as usual).", d.Flags);
        mgpu::diag::warn(wl);
        return;
    }

    // LR155 (GP5): GamePresentSkip=2 - the game's object only, the shared table untouched.
    if (g_on.load(std::memory_order_relaxed) == 2)
    {
        if (pv_attach_locked((void *)game_swapchain, d))
        {
            g_streak = false;
            g_game.store(game_swapchain, std::memory_order_release);
        }
        return;
    }

    void **vt = *reinterpret_cast<void ***>(game_swapchain);
    // LR154 (GP4): never hook over another program's Present hook, and never again
    // after a loop was caught this session.
    if (g_loop.load())
    {
        mgpu::diag::warn("[MGPU][GP4] GamePresentSkip stays off for this session (a Present call loop was caught earlier).");
        return;
    }
    if (g_vt != vt)
    {
        char who[2][300] = {};
        const bool f0 = mgpu::hookprobe::foreign(vt[SLOT_PRESENT], who[0], sizeof who[0]);
        const bool f1 = mgpu::hookprobe::foreign(vt[SLOT_PRESENT1], who[1], sizeof who[1]);
        if (f0 || f1)
        {
            char l[900];
            snprintf(l, sizeof l, "[MGPU][GP4] GamePresentSkip NOT installed: another program already hooks Present (%s) - "
                     "hooking on top of it loops until the game crashes (2026-12-03, the Steam overlay). The game's own "
                     "frames go to the screen as usual. The Steam overlay's code is loaded whenever the game connects to "
                     "Steam, even with its in-game switch off. GameWindowAway=1 (a monitor on another card) gets the same "
                     "result without a hook.", f0 ? who[0] : who[1]);
            mgpu::diag::warn(l);
            return;
        }

        unpatch_locked();
        // The originals first: another thread (the bridge's chain may share this
        // vtable) can call through a slot the moment it is patched.
        g_o_present.store((present_fn)vt[SLOT_PRESENT], std::memory_order_release);
        g_o_present1.store((present1_fn)vt[SLOT_PRESENT1], std::memory_order_release);
        if (!patch(&vt[SLOT_PRESENT1], (void *)&hk_present1) || !patch(&vt[SLOT_PRESENT], (void *)&hk_present))
        {
            if (vt[SLOT_PRESENT1] == (void *)&hk_present1) patch(&vt[SLOT_PRESENT1], (void *)g_o_present1.load());
            mgpu::diag::warn("[MGPU][GP2] could not hook the game's swap chain (VirtualProtect failed) - "
                             "GamePresentSkip does nothing here.");
            return;
        }
        g_vt = vt;
        pin_self();   // AU3
    }
    g_streak = false;
    g_game.store(game_swapchain, std::memory_order_release);

    char a[160], b[160], c[160];
    name_of((void *)g_o_present.load(), a, sizeof a);
    name_of((void *)g_o_present1.load(), b, sizeof b);
    name_of((void *)vt, c, sizeof c);
    char l[900];
    snprintf(l, sizeof l, "[MGPU][GP2] EXPERIMENT ON (GamePresentSkip=1): after the picture has run 10 s, the game's own "
             "Present is skipped while the picture is on screen, with a brake that waits for the render card to "
             "finish the frame from %u frame(s) ago (GamePresentLatency). The back-buffer index is left alone. Stops "
             "for the session on a lost device, a hand-over overrun or 5 brake time-outs. Game chain 0x%p, %u "
             "buffers, flags 0x%X | vtable %s | Present was %s, Present1 was %s.",
             g_latency.load(), (void *)game_swapchain, d.BufferCount, d.Flags, c, a, b);
    mgpu::diag::warn(l);
}

void detach(IUnknown *game_swapchain)
{
    if (game_swapchain == nullptr) return;
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_game.load() != (void *)game_swapchain) return;
    g_game.store(nullptr, std::memory_order_release);
    g_streak = false;
    if (g_on.load(std::memory_order_relaxed) == 2)   // LR155 (GP5)
    {
        pv_restore_locked();
        mgpu::diag::info("[MGPU][GP5] the game's swap chain went away (or is being resized) - its own table is back.");
        return;
    }
    unpatch_locked();
    mgpu::diag::info("[MGPU][GP2] the game's swap chain went away - hooks removed.");
}

// PG5 (LR272): AtomicPatternLab, 2026-12-31 15:51 and 15:53, D3D11: dxgi's Present +9, RivaTuner rewriting it - the fault PG1 and
// PG4 step over - but the call came from ReShade's dxgi.dll, so there was no snapshot, and PG2 only takes a return into the same
// dxgi.dll. With our hook in the game's own chain the add-on is the caller here too, and PG4's snapshot covers it.
void attach_guard(IUnknown *game_swapchain)
{
    if (game_swapchain == nullptr || !mgpu::crashlog::game_present_guard_on()) return;
    static const bool want = mgpu::gpu1::ui_ini_read("PresentGuardDX11", 1) != 0;
    if (!want) return;
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_game.load() != nullptr) return;   // a D3D12 game's chain wears it: leave that alone
    IDXGISwapChain1 *sc1 = nullptr;
    const HRESULT hr = game_swapchain->QueryInterface(__uuidof(IDXGISwapChain1), (void **)&sc1);
    const bool same = SUCCEEDED(hr) && (void *)sc1 == (void *)game_swapchain;
    DXGI_SWAP_CHAIN_DESC1 d{};
    if (sc1 != nullptr) sc1->Release();
    if (!same)
    {
        mgpu::diag::info("[MGPU][PG5] this game's swap chain cannot wear the guard (no IDXGISwapChain1, or a wrapper in the way) - only PG2 watches its Present.");
        return;
    }
    if (pv_attach_locked((void *)game_swapchain, d, true)) g_guarded = (void *)game_swapchain;
}

void detach_guard(IUnknown *game_swapchain)
{
    if (game_swapchain == nullptr) return;
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_guarded != (void *)game_swapchain) return;
    g_guarded = nullptr;
    pv_restore_locked();
}

} // namespace gamepresent
} // namespace mgpu
