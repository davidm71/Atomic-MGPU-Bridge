// game_window_away_test.cpp - GW1 (LR154): where the game's own window goes.
#include "game_window_away.hpp"
#include <cstdio>

using namespace mgpu::game_window_away;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // davidm71's rig: a 2560x1440 panel at (0,0) on the iGPU, the 4K Dell at (2560,0) on the 5060 Ti.
    const rect mon[2] = { { 0, 0, 2560, 1440 }, { 2560, 0, 6400, 2160 } };
    const bool neural[2] = { false, true };

    // The game's 2560x1440 window on the Dell -> the iGPU panel, whole, at (0,0).
    plan p = choose(mon, neural, 2, rect{ 3000, 200, 5560, 1640 });
    CHECK(p.touches && p.move && p.target == 0 && p.fits && p.x == 0 && p.y == 0);

    // Already on the iGPU panel -> nothing to do.
    p = choose(mon, neural, 2, rect{ 0, 0, 2560, 1440 });
    CHECK(!p.touches && !p.move);

    // Straddling both panels -> touches the Dell -> moved.
    p = choose(mon, neural, 2, rect{ 1000, 0, 3560, 1440 });
    CHECK(p.touches && p.move && p.target == 0 && p.fits);

    // A smaller window is centred on the target.
    p = choose(mon, neural, 2, rect{ 3000, 100, 4280, 820 });   // 1280x720
    CHECK(p.move && p.fits && p.x == 640 && p.y == 360);

    // Too big for the only other monitor -> moved anyway, top-left, and says it does not fit.
    const rect small[2] = { { 0, 0, 1920, 1080 }, { 1920, 0, 5760, 2160 } };
    p = choose(small, neural, 2, rect{ 2000, 0, 4560, 1440 });
    CHECK(p.move && !p.fits && p.target == 0 && p.x == 0 && p.y == 0);

    // Only monitors on the neural card -> cannot move.
    const bool all_neural[2] = { true, true };
    p = choose(mon, all_neural, 2, rect{ 3000, 200, 5560, 1640 });
    CHECK(p.touches && !p.move && p.target == -1);

    // Single monitor on the neural card.
    p = choose(mon + 1, neural + 1, 1, rect{ 3000, 200, 5560, 1640 });
    CHECK(p.touches && !p.move);

    // Three monitors: the first non-neural one that fits wins over a larger one.
    const rect three[3] = { { -1920, 0, 0, 1080 }, { 0, 0, 3840, 2160 }, { 3840, 0, 6400, 1440 } };
    const bool n3[3] = { false, true, false };
    p = choose(three, n3, 3, rect{ 100, 100, 2660, 1540 });   // 2560x1440: does not fit the 1080p one
    CHECK(p.move && p.fits && p.target == 2 && p.x == 3840 && p.y == 0);
    p = choose(three, n3, 3, rect{ 100, 100, 1380, 820 });    // 1280x720: fits the first
    CHECK(p.move && p.fits && p.target == 0 && p.x == -1920 + 320 && p.y == 180);

    // Edges are exclusive: a window ending exactly where the neural monitor starts does not touch it.
    p = choose(mon, neural, 2, rect{ 0, 0, 2560, 1440 });
    CHECK(!p.touches);
    p = choose(mon, neural, 2, rect{ 1, 0, 2561, 1440 });
    CHECK(p.touches && p.move);

    // A monitor with no size is never a target.
    const rect zero[2] = { { 0, 0, 0, 0 }, { 0, 0, 3840, 2160 } };
    p = choose(zero, neural, 2, rect{ 100, 100, 2660, 1540 });
    CHECK(p.touches && !p.move);

    // LR155: off-screen. Two monitors (0..2560 and 2560..6400) -> x = 6656, y = 0.
    p = choose_offscreen(mon, 2, rect{ 3000, 200, 5560, 1640 });
    CHECK(p.touches && p.move && p.x == 6656 && p.y == 0 && p.target == -1);
    // Already off every monitor -> stays.
    p = choose_offscreen(mon, 2, rect{ 6656, 0, 9216, 1440 });
    CHECK(!p.touches && !p.move);
    // A monitor above the others: y = the desktop's top.
    const rect up[2] = { { 0, -1080, 1920, 0 }, { 0, 0, 3840, 2160 } };
    p = choose_offscreen(up, 2, rect{ 100, 100, 2660, 1540 });
    CHECK(p.move && p.x == 3840 + 256 && p.y == -1080);
    // No monitors -> nothing.
    p = choose_offscreen(mon, 0, rect{ 0, 0, 10, 10 });
    CHECK(!p.move);

    // ---- LR256 (GW2): back again after a stop ----
    struct desk
    {
        rect win; rect pend{}; bool has = false;   // the game's window, and an asynchronous move on its way
        void apply() { if (has) { win = pend; has = false; } }
        void ask(long x, long y) { apply(); pend = rect{ x, y, x + width(win), y + height(win) }; has = true; }
    };
    const rect home{ 3000, 200, 5560, 1640 };
    for (int off = 0; off < 2; ++off) for (int slow = 0; slow < 2; ++slow)   // GameWindowAway=1 and 2; the move done, or still on its way
    {
        desk d; d.win = home; returning r; long x = 0, y = 0;
        CHECK(r.next(true, false, false, d.win, mon, 2, &x, &y) == back::none);   // never moved: never touched
        const plan q = off ? choose_offscreen(mon, 2, d.win) : choose(mon, neural, 2, d.win);
        r.note_move(d.win, q.x, q.y); d.ask(q.x, q.y); if (!slow) d.apply();
        if (off && !slow) CHECK(!visible(mon, 2, d.win));                          // LR255 left it there
        back b = back::none; int n = 0;
        for (; n < 10; ++n) { b = r.next(true, false, false, d.win, mon, 2, &x, &y); if (b == back::send) d.ask(x, y); if (b == back::home) break; if (n > 0 || !slow) d.apply(); }
        CHECK(b == back::home); CHECK(same_place(d.win, home)); CHECK(!r.moved); CHECK(n <= 3);
        CHECK(r.next(true, false, false, d.win, mon, 2, &x, &y) == back::none);
    }
    {   // the user dragged it somewhere else since: theirs
        returning r; long x = 0, y = 0; r.note_move(home, 0, 0);
        CHECK(r.next(true, false, false, rect{ 700, 90, 3260, 1530 }, mon, 2, &x, &y) == back::left_alone); CHECK(!r.moved);
        r.note_move(home, 0, 0); CHECK(r.next(true, false, true, rect{ 0, 0, 2560, 1440 }, mon, 2, &x, &y) == back::left_alone);   // maximised
        // ... but not where nobody can see it
        r.note_move(home, 6656, 0); CHECK(r.next(true, false, false, rect{ 9000, 0, 11560, 1440 }, mon, 2, &x, &y) == back::send); CHECK(x == 3000 && y == 200);
        // moved back by the user, taken away again: the place they chose last is home
        const rect chosen{ 2600, 40, 5160, 1480 }; r.note_move(home, 0, 0); r.note_move(chosen, 0, 0);
        CHECK(r.next(true, false, false, rect{ 0, 0, 2560, 1440 }, mon, 2, &x, &y) == back::send); CHECK(x == 2600 && y == 40);
    }
    {   // another window, another process, a closed one: not ours to move
        returning r; long x = 7, y = 7; r.note_move(home, 0, 0);
        CHECK(r.next(false, false, false, rect{ 0, 0, 2560, 1440 }, mon, 2, &x, &y) == back::gone); CHECK(x == 7 && y == 7); CHECK(!r.moved);
    }
    {   // minimised: waits for it, however long
        returning r; long x = 0, y = 0; r.note_move(home, 6656, 0);
        for (int i = 0; i < 100; ++i) CHECK(r.next(true, true, false, rect{ -32000, -32000, -31840, -31972 }, mon, 2, &x, &y) == back::later);
        CHECK(r.next(true, false, false, rect{ 6656, 0, 9216, 1440 }, mon, 2, &x, &y) == back::send);
    }
    {   // its monitor was unplugged: the middle of the main one, and never off it at the top or left
        returning r; long x = 0, y = 0; r.note_move(home, 6656, 0);
        CHECK(r.next(true, false, false, rect{ 6656, 0, 7936, 720 }, mon, 1, &x, &y) == back::send); CHECK(x == 640 && y == 360);
        r.note_move(home, 6656, 0); CHECK(r.next(true, false, false, rect{ 6656, 0, 10496, 2160 }, mon, 1, &x, &y) == back::send); CHECK(x == 0 && y == 0);
    }
    {   // a window that will not move: five tries, then said so
        returning r; long x = 0, y = 0; r.note_move(home, 6656, 0); int sends = 0; back b = back::none;
        for (int i = 0; i < 20; ++i) { b = r.next(true, false, false, rect{ 6656, 0, 9216, 1440 }, mon, 2, &x, &y); if (b != back::send) break; ++sends; }
        CHECK(sends == 5); CHECK(b == back::gave_up); CHECK(!r.moved);
    }

    std::printf("game_window_away_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
