// game_window_away.hpp - GW1 (LR154, GameWindowAway=1, off by default).
//
// The game keeps presenting to its own window under the bridge picture. When
// that window sits on a monitor cabled to the NEURAL card, Windows copies every
// game frame over to that card just to compose a window nobody sees: a GPU
// trace (Black Myth, 2026-12-03) showed ~5.7 ms of the 5060 Ti's 3D engine per
// game frame, about a quarter of its time, landing on the shown frame drawn at
// that moment (gen2's ~1 ms extra wait). With the game's window on a monitor of
// another card (the render card, or an iGPU) the copy is gone: gen2 0.71 ->
// 0.11 ms, frames ready within 1 ms 66% -> 96.5%.
//
// The choice of where to move it is kept here, free of Windows, so it can be
// tested. Rectangles are desktop coordinates, right/bottom exclusive.
#pragma once

namespace mgpu { namespace game_window_away {

struct rect { long l, t, r, b; };

inline long width(const rect &a)  { return a.r - a.l; }
inline long height(const rect &a) { return a.b - a.t; }
inline bool overlaps(const rect &a, const rect &b)
{
    return a.l < b.r && b.l < a.r && a.t < b.b && b.t < a.b;
}

struct plan
{
    bool move = false;     // the window touches a neural-card monitor and there is somewhere to put it
    bool touches = false;  // the window touches a neural-card monitor now
    int  target = -1;      // the monitor it goes to
    bool fits = false;     // it fits there whole (if not, part of it stays elsewhere)
    long x = 0, y = 0;     // the window's new top-left
};

// n monitors; on_neural[i] = monitor i is cabled to the neural card.
// The window goes to the first monitor that is NOT on the neural card and holds
// it whole (centred), else to the largest such monitor (top-left aligned).
inline plan choose(const rect *mon, const bool *on_neural, int n, const rect &win)
{
    plan p;
    for (int i = 0; i < n; ++i)
        if (on_neural[i] && overlaps(win, mon[i])) p.touches = true;
    if (!p.touches) return p;
    const long ww = width(win), wh = height(win);
    int fit = -1, big = -1;
    long long big_area = -1;
    for (int i = 0; i < n; ++i)
    {
        if (on_neural[i]) continue;
        const long mw = width(mon[i]), mh = height(mon[i]);
        if (mw <= 0 || mh <= 0) continue;
        if (fit < 0 && mw >= ww && mh >= wh) fit = i;
        const long long a = (long long)mw * (long long)mh;
        if (a > big_area) { big_area = a; big = i; }
    }
    const int t = (fit >= 0) ? fit : big;
    if (t < 0) return p;
    p.move = true;
    p.target = t;
    p.fits = (fit >= 0);
    const long mw = width(mon[t]), mh = height(mon[t]);
    p.x = mon[t].l + (p.fits ? (mw - ww) / 2 : 0);
    p.y = mon[t].t + (p.fits ? (mh - wh) / 2 : 0);
    return p;
}

// LR155 (GameWindowAway=2, measuring only): park the window outside every monitor,
// 256 px to the right of the desktop's right edge, at the desktop's top. Moves it
// when it touches any monitor; a window already off every monitor stays.
inline plan choose_offscreen(const rect *mon, int n, const rect &win)
{
    plan p;
    if (n <= 0) return p;
    long right = mon[0].r, top = mon[0].t;
    for (int i = 0; i < n; ++i)
    {
        if (overlaps(win, mon[i])) p.touches = true;
        if (mon[i].r > right) right = mon[i].r;
        if (mon[i].t < top) top = mon[i].t;
    }
    if (!p.touches) return p;
    p.move = true;
    p.target = -1;
    p.fits = true;
    p.x = right + 256;
    p.y = top;
    return p;
}

}}   // namespace mgpu::game_window_away
