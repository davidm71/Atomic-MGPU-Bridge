// LR263 (HK17): which frames hold the game's input back for one of our combinations.
#include "hotkey_hold.hpp"
#include <cstdio>
#include <set>
using namespace mgpu::hotkey_hold;
static int bad = 0, n = 0;
static void ok(bool c, const char *w) { ++n; if (!c) { ++bad; printf("FAIL %s\n", w); } }
int main()
{
    const combo cs[] = {{ctrl | alt, 'H'}, {ctrl | alt, 0x72, true}, {ctrl, 'K'}};
    std::set<int> k; auto d = [&](int v) { return k.count(v) != 0; };
    state s; unsigned long long t = 10000; const unsigned long long never = ~0ull;
    auto f = [&](unsigned char m, unsigned long long age = ~0ull, bool front = true, bool esc = false) { t += 25; return s.step(t, m, age, front, esc, cs, 3, d); };
    ok(!f(0), "nothing held"); k = {'H'}; ok(!f(0), "H alone is the game's"); k = {'W'}; ok(!f(ctrl), "CTRL+W is the game's"); k = {};
    ok(!f(ctrl), "CTRL alone is the game's"); ok(f(ctrl | alt), "CTRL+ALT: held back before the H comes");
    k = {'H'}; ok(f(ctrl | alt), "with the H"); ok(f(alt), "CTRL let go first, H still down"); ok(f(0), "both let go, H still down");
    k = {}; ok(!f(0), "all up: the game has its keys");
    k = {'H'}; ok(!f(0), "H alone again is the game's"); k = {};
    ok(f(ctrl | alt | shift), "coarse step: SHIFT allowed for those keys"); f(0);
    ok(!f(ctrl | shift), "CTRL+SHIFT is not ours"); f(0);
    // one modifier
    ok(!f(ctrl), "CTRL (of CTRL+K)"); k = {'K'}; ok(f(ctrl), "CTRL+K"); k = {}; ok(!f(ctrl), "K up, CTRL still down"); f(0);
    // kept holding CTRL+ALT in play
    int held = 0; for (int i = 0; i < 400; ++i) held += f(ctrl | alt); ok(held * 25 <= (int)hold_ms + 25 && held * 25 >= (int)hold_ms - 50, "not longer than the limit without a key");
    k = {'H'}; ok(f(ctrl | alt), "a late H is still held back from then on"); k = {}; ok(f(ctrl | alt), "and the wait starts again"); f(0);
    // a hook that works: ReShade is not used
    ok(!f(ctrl, 5), "hook heard CTRL"); ok(!f(ctrl | alt, 5), "hook heard ALT"); k = {'H'}; ok(!f(ctrl | alt, 700), "no hold: the hook has it"); k = {}; f(0);
    // another window in front
    f(ctrl | alt); ok(!f(ctrl | alt, never, false), "another program in front"); k = {'H'}; ok(!f(0, never, false), "nothing kept over"); k = {}; f(0);
    // Esc that closes the panel
    k = {0x1B}; ok(!f(0), "Esc is the game's"); ok(f(0, never, true, true), "Esc closes the panel"); ok(f(0), "until it is up"); k = {}; ok(!f(0), "then free");
    k = {0x1B}; ok(!f(0, 10, true, true), "the hook has it"); k = {};
    // LR264: play. CTRL = crouch (held), ALT tapped for 200 ms every second: how much input is lost in a minute?
    auto minute = [&](unsigned long long limit, bool crouch) { state q; q.limit = limit; int lost = 0; unsigned long long z = 50000; k = {};
        for (int i = 0; i < 2400; ++i) { z += 25; const bool a = i % 40 < 8; const unsigned char m = (unsigned char)((crouch || a ? ctrl : 0) | (a ? alt : 0)); lost += q.step(z, i < 20 ? (crouch ? ctrl : 0) : m, never, true, false, cs, 3, d); } return lost * 25; };
    printf("lost in 60 s: crouched and tapping ALT %d ms, both together each time %d ms, the same with HotkeyHoldMs=0 %d ms\n", minute(hold_ms, true), minute(hold_ms, false), minute(0, false));
    ok(minute(hold_ms, true) == 0, "crouch, then ALT: nothing lost"); ok(minute(0, false) == 0, "0: nothing without a key of ours"); ok(minute(hold_ms, false) <= 12000 + 25, "together: only while both are down");
    { state q; q.limit = 0; k = {'H'}; ok(q.step(1000, ctrl | alt, never, true, false, cs, 3, d), "0: the key itself is still held back"); k = {}; ok(!q.step(1025, ctrl | alt, never, true, false, cs, 3, d), "and nothing after it");
      ok(!q.step(1050, 0, never, false, false, cs, 3, d) && q.limit == 0, "the setting survives another window in front"); }
    { state q; q.step(1000, ctrl, never, true, false, cs, 3, d); ok(!q.step(5000, ctrl | alt, never, true, false, cs, 3, d), "CTRL long before ALT: no advance hold"); k = {'H'}; ok(q.step(5025, ctrl | alt, never, true, false, cs, 3, d), "but the H is");
      k = {}; q.step(5050, ctrl, never, true, false, cs, 3, d); ok(q.step(5075, ctrl | alt, never, true, false, cs, 3, d), "ALT again right after a hotkey: held back in advance"); }
    // LR270 (HK18): until_up. Control Resonant, 33 fps: the presses of the log, CTRL+ALT kept down; and CTRL half a second before ALT.
    { state q; q.until_up = true; k = {}; q.step(1000, ctrl, never, true, false, cs, 3, d); ok(!q.step(1400, ctrl, never, true, false, cs, 3, d), "HK18: CTRL alone is the game's");
      ok(q.step(1500, ctrl | alt, never, true, false, cs, 3, d), "HK18: ALT half a second later: held back at once");
      for (unsigned long long z = 1530; z < 12000; z += 30) { const bool h = z % 1500 < 90; const bool was = q.vk != 0; if (h) k = {'H'}; else k = {};
          ok(q.step(z, ctrl | alt, never, true, false, cs, 3, d), "HK18: held as long as both are down"); if (h && !was) ok(q.fresh && q.before && q.lead > 0 && q.apart == 500, "HK18: every H came after the hold"); else ok(!q.fresh, "HK18: one line per press"); }
      k = {}; ok(!q.step(12030, ctrl, never, true, false, cs, 3, d), "HK18: ALT let go: the game has its input");
      q.step(12060, ctrl | alt, never, true, false, cs, 3, d); ok(!q.step(12060 + hold_cap_ms, ctrl | alt, never, true, false, cs, 3, d), "HK18: never for ever");
      q.step(60000, 0, never, false, false, cs, 3, d); ok(q.until_up && q.held_from == 0, "HK18: the setting survives another window in front"); }
    { state q; q.until_up = true; k = {'H'}; ok(q.step(1000, ctrl | alt, never, true, false, cs, 3, d) && q.fresh && !q.before, "HK18: all three in one frame: said to be late"); k = {}; }
    { state q; q.until_up = true; ok(!q.step(1000, ctrl | alt, 5, true, false, cs, 3, d), "HK18: a hook that works is not touched"); }
    { state q; q.until_up = true; q.limit = 0; ok(!q.step(1000, ctrl | alt, never, true, false, cs, 3, d), "HK18: HotkeyHoldMs=0 still means from the key on"); }
    printf("hotkey_hold_test: %d checks, %d failed\n", n, bad); return bad != 0;
}
