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

// ---- LR256 (GW2): BACK AGAIN WHEN THE PICTURE HAS STOPPED ----
// Without the picture the game's own window is all there is to see, and it may be on another monitor or on none.
inline bool same_place(const rect &a, const rect &b) { return a.l == b.l && a.t == b.t; }
// Enough of it on some monitor to see and grab.
inline bool visible(const rect *mon, int n, const rect &w)
{
    for (int i = 0; i < n; ++i)
    {
        const long cl = w.l > mon[i].l ? w.l : mon[i].l, cr = w.r < mon[i].r ? w.r : mon[i].r;
        const long ct = w.t > mon[i].t ? w.t : mon[i].t, cb = w.b < mon[i].b ? w.b : mon[i].b;
        if (cr - cl >= 64 && cb - ct >= 64) return true;
    }
    return false;
}

enum class back { none, later, send, home, left_alone, gone, gave_up };
struct returning
{
    bool moved = false;          // we moved a window and have not brought it back
    rect home{}, put{};          // where it was before our last move, and where we put it
    unsigned sent = 0;
    static constexpr unsigned MAX_SENDS = 5;

    // Before each move. If it came back by itself in between, that place is the user's or the game's own choice: the new home.
    void note_move(const rect &before, long x, long y)
    {
        moved = true; sent = 0; home = before;
        put = rect{ x, y, x + width(before), y + height(before) };
    }
    // Once a second after the stop. ours: the same live window, of this process and thread. *x, *y: where it goes on `send`.
    back next(bool ours, bool minimised, bool maximised, const rect &cur, const rect *mon, int n, long *x, long *y)
    {
        if (!moved) return back::none;
        if (!ours) { moved = false; return back::gone; }
        if (minimised) return back::later;                              // its place reads as (-32000,-32000): when it is up again
        if (maximised) { moved = false; return back::left_alone; }      // someone did that, and it fills a monitor
        rect to = home;
        if (n > 0 && !visible(mon, n, to))                              // that monitor is gone: the middle of the main one
        {
            int m = 0;
            for (int i = 0; i < n; ++i) if (mon[i].l <= 0 && mon[i].t <= 0 && mon[i].r > 0 && mon[i].b > 0) { m = i; break; }
            const long w = width(cur), h = height(cur), dx = (width(mon[m]) - w) / 2, dy = (height(mon[m]) - h) / 2;
            to.l = mon[m].l + (dx > 0 ? dx : 0); to.t = mon[m].t + (dy > 0 ? dy : 0); to.r = to.l + w; to.b = to.t + h;
        }
        if (same_place(cur, to) && sent != 0) { moved = false; return back::home; }
        // Moved since by the user or the game, and to be seen there: theirs. At `to` with nothing sent, our own
        // (asynchronous) move may still be on its way: sent after it.
        if (!same_place(cur, put) && !same_place(cur, to) && visible(mon, n, cur)) { moved = false; return sent != 0 ? back::home : back::left_alone; }
        if (sent >= MAX_SENDS) { moved = false; return back::gave_up; }
        ++sent; *x = to.l; *y = to.t;
        return back::send;
    }
};

}}   // namespace mgpu::game_window_away
