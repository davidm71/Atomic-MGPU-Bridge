// LR265 (MR1): DLSS 5 rests in menus.
#include "menu_rest.hpp"
#include <cstdio>
#include <functional>
#include <random>
using namespace mgpu;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
struct out { int begins = 0, ends = 0, first = -1, back = -1, rested = 0; };
static out run(int n, bool on, std::function<bool(int)> dlss, std::function<bool(int)> taken, std::function<bool(int)> known = [](int) { return true; })
{
    history_gate::gate g; menu_rest::rest r; out o; unsigned long long ev = 0;
    for (int i = 0; i < n; ++i)
    {
        if (dlss(i)) ++ev;
        const auto s = g.frame(true, ev, false);
        if (!taken(i)) continue;
        const auto c = r.next(on, known(i), s, 1000ull + (unsigned long long)i);
        if (c == menu_rest::rest::begins) { ++o.begins; if (o.first < 0) o.first = i; }
        if (c == menu_rest::rest::ends) { ++o.ends; o.back = i; }
        if (r.resting) ++o.rested;
    }
    return o;
}
int main()
{
    const auto all = [](int) { return true; };
    const auto menu = [](int i) { return i < 1000 || i >= 1500; };
    { const out o = run(3000, true, menu, all); CHECK(o.begins == 1 && o.ends == 1); CHECK(o.first == 1014); CHECK(o.back == 1500); CHECK(o.rested == 486); }
    { const out o = run(3000, false, menu, all); CHECK(o.begins == 0 && o.rested == 0); }
    for (int gap = 1; gap <= 14; ++gap) { const out o = run(4000, true, [=](int i) { return i < 1000 || i % 700 >= gap; }, all); CHECK(o.begins == 0); }   // a hitch or a cut: no blink
    for (int skip = 2; skip <= 7; ++skip) for (int ph = 0; ph < skip; ++ph)   // the bridge leaves frames out
    { const out o = run(3000, true, menu, [=](int i) { return i % skip == ph; }); CHECK(o.begins == 1 && o.ends == 1); CHECK(o.first >= 1014 && o.first < 1014 + 2 * skip); CHECK(o.back >= 1500 && o.back < 1500 + skip); }
    CHECK(run(5000, true, [](int) { return false; }, all).begins == 0);                 // DLSS never ran: neural rendering stays
    { const out o = run(20000, true, [](int i) { return i < 1000; }, all); CHECK(o.begins == 1 && o.ends == 1); CHECK(o.rested <= 3600); }   // DLSS switched off for good: neural rendering comes back
    { const out o = run(60000, true, [](int i) { return i < 100 || i % 40 < 20; }, all); CHECK(o.begins <= 40); }   // comes and goes: given up
    for (unsigned s = 0; s < 50; ++s)   // unknown signs do not end or begin a rest by themselves
    { std::mt19937 r(s); const out o = run(3000, true, menu, all, [&](int) { return r() % 3 != 0; }); CHECK(o.begins == 1 && o.ends == 1); CHECK(o.back >= 1500 && o.back < 1530); }
    { menu_rest::rest r; const auto st = history_gate::stamp::of(1, history_gate::why::stopped, true); for (int i = 0; i < 50; ++i) r.next(true, true, st, 5000 + i); CHECK(r.resting); CHECK(r.next(false, true, st, 5050) == menu_rest::rest::ends); CHECK(!r.resting);   // switched off in the panel
      r = {}; for (int i = 0; i < 5; ++i) r.next(true, true, st, 9000 + i); CHECK(r.next(true, true, st, 1) == menu_rest::rest::none); CHECK(!r.resting); }                      // the stream restarted
    // LR266 (3): short stops with the scene between them, whose frames the bridge left out, are not one long stop
    { menu_rest::rest r; unsigned e = 1; for (int f = 100; f < 400; f += 5, e += 2) CHECK(r.next(true, true, history_gate::stamp::of(e, history_gate::why::stopped, true), f) == menu_rest::rest::none); CHECK(!r.resting); }
    for (int skip = 2; skip <= 8; ++skip) for (int ph = 0; ph < 40; ++ph)   // 9 frames without DLSS, 1 with it, for a while: whatever the bridge leaves out
    { const out o = run(1100, true, [](int i) { return i < 1000 || i % 10 == 0; }, [=](int i) { return (i + ph) % skip == 0; }); CHECK(o.begins == 0); }
    { menu_rest::rest r; const auto st = history_gate::stamp::of(1, history_gate::why::stopped, true); for (int f = 100; f < 108; ++f) r.next(true, true, st, f); CHECK(!r.idle());
      r.next(false, true, st, 108); CHECK(r.idle()); CHECK(r.next(true, true, st, 113) == menu_rest::rest::none);                       // off while it was counting: forgotten
      for (int f = 114; f < 125; ++f) CHECK(r.next(true, true, st, f) == menu_rest::rest::none); CHECK(r.next(true, true, st, 125) == menu_rest::rest::begins);
      CHECK(r.next(true, true, history_gate::stamp::of(3, history_gate::why::stopped, true), 130) == menu_rest::rest::none); CHECK(r.resting); }   // resting: a scene nobody saw does not make the look blink
    printf("menu_rest: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
