// ngx_targets_test.cpp - NT1 (LR230).
#include "ngx_targets.hpp"
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>
using namespace mgpu::ngxtargets;
static int good = 0, bad = 0;
#define CHECK(c) do { if (c) ++good; else { ++bad; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// The shape of the real thing: every DLL exports the same name; a thunk per slot forwards to its own address.
typedef int (*fn)(int);
static targets<32> g_t;
static unsigned g_depth = 0; static int g_tapped = 0;
static int common(void *real, int v) { nest n(g_depth); if (n.outermost()) ++g_tapped; return ((fn)real)(v); }
template <unsigned I> static int thunk(int v) { return common(g_t.real(I), v); }
template <unsigned... I> static fn pick(int i, std::integer_sequence<unsigned, I...>) { static const fn T[] = { &thunk<I>... }; return T[i]; }
static fn hooked(fn real) { const int i = g_t.slot_for((void *)real); return i < 0 ? real : pick(i, std::make_integer_sequence<unsigned, 32>()); }

static fn g_core_dlss, g_core_dlssd;
static int dlss(int v)  { return v + 1000; }
static int dlssd(int)   { return -1; }                       // the wrong DLL: this was the crash
static int core(int v)  { return g_core_dlss(v) + 1; }       // the core goes on to the DLL that owns the feature
int main()
{
    {   // the order in Tomb Raider: the game asks the core, the core asks dlss, then dlssd (last)
        const fn game = hooked(&core); g_core_dlss = hooked(&dlss); g_core_dlssd = hooked(&dlssd);
        CHECK(game(5) == 1006);                              // with one address per name this returned -1
        CHECK(g_tapped == 1 && g_depth == 0);                // seen once, not again inside
        CHECK(g_core_dlssd(5) == -1 && g_tapped == 2);
        CHECK(hooked(&core) == game && hooked(&dlss) == g_core_dlss);   // asked again: the same hook
    }
    { targets<2> t; int a, b, c; CHECK(t.slot_for(&a) == 0 && t.slot_for(&b) == 1 && t.slot_for(&c) == -1 && t.slot_for(&a) == 0 && t.slot_for(nullptr) == -1 && t.real(1) == &b && t.real(9) == nullptr); }
    {   // many threads asking at once: every address one slot, never two
        targets<32> t; static int v[16]; std::vector<std::thread> th; std::atomic<int> wrong{ 0 };
        for (int k = 0; k < 8; ++k) th.emplace_back([&] { for (int r = 0; r < 2000; ++r) for (int i = 0; i < 16; ++i) { const int s = t.slot_for(&v[i]); if (s < 0 || t.real((unsigned)s) != &v[i]) ++wrong; } });
        for (auto &x : th) x.join();
        CHECK(wrong == 0); int used = 0; for (unsigned i = 0; i < 32; ++i) used += t.real(i) != nullptr; CHECK(used == 16);
    }
    std::printf("ngx_targets_test: %d passed, %d failed\n", good, bad);
    return bad ? 1 : 0;
}
