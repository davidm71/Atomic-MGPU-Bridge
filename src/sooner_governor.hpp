// sooner_governor.hpp - LR258 (SA7): SendSooner for DirectX 11 games - when to start it, and how far to go.
//
// In a D3D11 game the add-on submits the frame's copy itself, so a frame can be announced right after that. But the copy
// waits for the game's own D3D11 commands, and the driver sends those to the card in batches, when it likes: how soon
// differs from game to game. A Flush sends them at once and costs a little. So this is measured, not assumed:
//   settle   20 s of steady play as before LR258 (no loading, no menu, no panel)
//   compare  4 rounds of: off, sooner, sooner + push. Every second round runs backwards, so a slow drift cancels out and
//            the frame flow changes course only a few times. Each level is judged against "off" of its own round.
//   hold     the choice stays and is watched (LR259: with its own rules, not those of the comparison - a window with a
//            stall in it is useless for comparing, but it is exactly what has to be noticed here).
//            The push itself takes too long for 30 s: that is ours, back at once.
//            Hitches that keep coming, a slower game, less even frames, no time saved: could be the scene. So:
//   trial    30 s of "off", then 30 s of the choice again. Only what goes away without it and returns with it counts
//            against it. Otherwise the choice stays, "off" as just seen is the new reference, and the next trial has to
//            wait 5 minutes (10, 20, ... - every trial is two small bumps).
//   back     to a level that passed its own comparison, else to off (LR259; LR258 went to the next lower one, passed or
//            not). Never forward again.
// Cautious on purpose: a level is taken only when it saves time in nearly every round AND costs nothing that can be
// measured (the game's speed, the evenness of the shown frames, the render card's load, the game thread's time).
//
// Pure arithmetic, no locks, no D3D: tests/sooner_governor_test.cpp.
#pragma once
#include <cmath>

namespace mgpu
{
namespace sooner_governor
{
enum : int { OFF = 0, SOONER = 1, PUSH = 2, LEVELS = 3 };
enum class phase : int { settle = 0, compare, hold, trial };
enum class event : int { none = 0, collect, window };   // collect: clear the outside meters now; window: call close()
enum class said : int { none = 0, started, chosen, stepped_back, gave_up, fixed_on, trial_started, trial_cleared };

constexpr double SETTLE_S = 20.0, SETTLE_WIN_S = 2.0, CMP_SKIP_S = 1.5, CMP_WIN_S = 5.0, HOLD_WIN_S = 10.0;
constexpr int    ROUNDS = 4, MAX_REDO = 8, MAX_TRIES = 3, BAD_WINDOWS = 3;
constexpr double PUSH_OK_MS = 0.7;                 // under this the push counts as fine again; between the two: no change
constexpr double PAUSE_MS = 1000.0, HITCH_MS = 60.0, HITCH_X = 2.5;   // longer than PAUSE_MS: loading or a pause, not a hitch
constexpr int    HITCHES = 4; constexpr double HITCH_SUM_MS = 500.0;  // in 30 s, spread over two windows or more
constexpr int    TRIAL_MAX_WINDOWS = 12; constexpr double COOLDOWN_S = 300.0, COOLDOWN_MAX_S = 2400.0;
constexpr double MIN_GAIN_MS = 2.0, PUSH_EXTRA_MS = 1.5, MAX_SLOWER = 1.02, MAX_UNEVEN_MS = 0.35, MAX_LOAD_PTS = 5.0, MAX_PUSH_MS = 1.0;

struct frame { double now_s = 0; double arrive_ms = -1; double interval_ms = 0; bool early = false, vectors = false, blocked = false; };
// Measured outside, over the same window. n < 20 / load < 0 / push < 0: not known.
// LR264: calm_*: the same without the game's hitches (calm_meter.hpp).
struct outside { unsigned shown_n = 0; double shown_mean = 0, shown_sd = 0, load = -1, push_ms = -1; unsigned calm_n = 0; double calm_mean = 0, calm_sd = 0; };
struct result { double arrive = 0, interval = 0, shown_mean = 0, shown_sd = -1, load = -1, push_ms = -1; unsigned n = 0; double calm_mean = 0, calm_sd = -1; };
struct verdict { double gain = 0, slower = 1, uneven = 0, load = 0, push_ms = -1; int wins = 0; bool ok = false; const char *why = ""; };

// LR259: how play went over some windows (hold, trial).
struct health
{
    int windows = 0, hitch_windows = 0, hitches = 0, even_n = 0, load_n = 0; double hitch_ms = 0, arrive = 0, interval = 0, sd = 0, mean = 0, load = 0;
    void add(const health &h)
    {
        windows += h.windows; hitch_windows += h.hitch_windows; hitches += h.hitches; hitch_ms += h.hitch_ms;
        arrive += h.arrive; interval += h.interval; sd += h.sd; mean += h.mean; even_n += h.even_n; load += h.load; load_n += h.load_n;
    }
    double a() const { return windows ? arrive / windows : 0; }
    double i() const { return windows ? interval / windows : 0; }      // the game's frame time without its hitches
    double s() const { return even_n ? sd / even_n : -1; }
    double m() const { return even_n ? mean / even_n : 0; }
    double l() const { return load_n ? load / load_n : -1; }
    bool hitchy() const { return hitch_windows >= 2 && (hitches >= HITCHES || hitch_ms >= HITCH_SUM_MS); }
};
enum : unsigned { W_HITCH = 1u, W_SLOW = 2u, W_UNEVEN = 4u, W_NO_GAIN = 8u, W_LOAD = 16u, W_PUSH = 32u };
inline const char *why_name(unsigned w)
{
    return (w & W_PUSH) ? "the push takes too long on the game's thread" : (w & W_HITCH) ? "hitches that keep coming" : (w & W_SLOW) ? "the game runs slower"
         : (w & W_UNEVEN) ? "the shown frames are less even" : (w & W_NO_GAIN) ? "it no longer saves time" : (w & W_LOAD) ? "the render card is loaded more" : "?";
}
// What is worse with it (`on`) than without it (`off`), both just measured.
inline unsigned worse_with(const health &on, const health &off)
{
    unsigned w = 0;
    if (on.hitchy() && (off.hitches * 2 < on.hitches || off.hitch_ms * 2.0 < on.hitch_ms) && !off.hitchy()) w |= W_HITCH;
    if (off.i() > 0 && on.i() > off.i() * 1.04) w |= W_SLOW;
    if (on.s() >= 0 && off.s() >= 0 && on.s() > off.s() + 0.5 && on.s() > 1.3 * off.s()) w |= W_UNEVEN;
    if (off.a() - on.a() < 0.5) w |= W_NO_GAIN;
    if (on.l() >= 0 && off.l() >= 0 && on.l() > off.l() + 8.0) w |= W_LOAD;
    return w;
}

inline double median(const double *v, int n)
{
    double t[ROUNDS] = {}; int k = 0;
    for (int i = 0; i < n && i < ROUNDS; ++i) { int j = k++; while (j > 0 && t[j - 1] > v[i]) { t[j] = t[j - 1]; --j; } t[j] = v[i]; }
    return k == 0 ? 0.0 : (k & 1) ? t[k / 2] : 0.5 * (t[k / 2 - 1] + t[k / 2]);
}

struct governor
{
    int fixed = 0;                 // SendSoonerDX11: 0 automatic, 1 sooner, 2 sooner + push
    phase ph = phase::settle;
    int lvl = OFF, round = 0, step = 0, redo = 0, tries = 0, bad = 0;
    double t0 = -1, steady = 0;
    bool collecting = false, seen_vectors = false;
    double a_sum = 0, i_sum = 0, i_max = 0; unsigned a_n = 0, i_n = 0, n = 0, vec = 0, blocked = 0;
    result r[ROUNDS][LEVELS]; verdict v[LEVELS]; result base;   // base: "off" - the medians, then what the last trial saw
    // LR259: hold and trial
    double h_ms = 0; unsigned h_n = 0, h_pause = 0;             // this window's hitches, pauses
    double h_at[4] = { -9, -9, -9, -9 }; bool burst = false; int burst_windows = 0;   // 4 stalls within 2 s: loading, unless it goes on
    health last[BAD_WINDOWS], on1, off1, seg; unsigned first = 0; int last_n = 0, push_bad = 0, seg_windows = 0, trial_lvl = OFF;
    bool trial_off = false, switched = false; double quiet_until = 0, cooldown = COOLDOWN_S; unsigned why = 0;

    void reset(int fixed_mode) { *this = governor{}; fixed = fixed_mode >= 1 && fixed_mode <= 2 ? fixed_mode : 0; }
    int level() const { return lvl; }
    double settled_s() const { return steady; }

    // One frame that arrived. Returns what the caller has to do.
    event add(const frame &f)
    {
        if (t0 < 0) { open(f.now_s); return event::collect; }
        event e = event::none;
        if (!collecting && f.now_s - t0 >= skip()) { collecting = true; clear(); e = event::collect; }
        if (collecting)
        {
            ++n; if (f.vectors) ++vec; if (f.blocked) ++blocked;
            if (f.interval_ms > 0)
            {
                i_sum += f.interval_ms; ++i_n; if (f.interval_ms > i_max) i_max = f.interval_ms;
                if (f.interval_ms > PAUSE_MS) ++h_pause;
                else if (f.interval_ms > HITCH_MS && f.interval_ms > HITCH_X * base.interval) 
                {
                    ++h_n; h_ms += f.interval_ms;
                    for (int k = 3; k > 0; --k) h_at[k] = h_at[k - 1];
                    h_at[0] = f.now_s; if (h_at[0] - h_at[3] < 2.0) burst = true;
                }
            }
            if (f.arrive_ms >= 0 && f.early == (lvl != OFF)) { a_sum += f.arrive_ms; ++a_n; }   // only frames sent the way this window is about
        }
        else if (ph == phase::compare && f.interval_ms > 250.0) { ++blocked; }
        return f.now_s - t0 >= span() ? event::window : e;
    }

    said close(double now_s, const outside &o)
    {
        const bool ok = clean();
        burst_windows = burst || (i_n != 0u && h_ms > 0.4 * i_sum) ? burst_windows + 1 : 0;
        result w; w.n = a_n;
        w.arrive = a_n ? a_sum / a_n : 0; w.interval = i_n ? i_sum / i_n : 0;
        if (o.shown_n >= 20u) { w.shown_mean = o.shown_mean; w.shown_sd = o.shown_sd; }
        if (o.calm_n >= 100u && o.calm_n * 2u >= o.shown_n) { w.calm_mean = o.calm_mean; w.calm_sd = o.calm_sd; }   // LR264
        w.load = o.load; w.push_ms = o.push_ms;
        if (ok && n != 0u && vec * 10u >= n * 9u) seen_vectors = true;
        said s = said::none;
        if (ph == phase::settle)
        {
            steady = ok ? steady + SETTLE_WIN_S : 0.0;
            if (steady >= SETTLE_S)
            {
                if (fixed != 0) { lvl = fixed; ph = phase::hold; s = said::fixed_on; }
                else { ph = phase::compare; round = step = redo = 0; lvl = order(0, 0); s = said::started; }
            }
        }
        else if (ph == phase::compare)
        {
            if (!ok)
            {   // the scene changed under the round: the whole round again, its three belong together
                step = 0;
                if (++redo > MAX_REDO)
                {
                    lvl = OFF; steady = 0; redo = 0;
                    if (++tries >= MAX_TRIES) { ph = phase::hold; s = said::gave_up; } else ph = phase::settle;
                }
                else lvl = order(round, 0);
            }
            else
            {
                r[round][lvl] = w;
                if (++step == LEVELS) { step = 0; ++round; }
                if (round == ROUNDS) { choose(); ph = phase::hold; bad = 0; s = said::chosen; }
                else lvl = order(round, step);
            }
        }
        else if (ph == phase::hold) { if (fixed == 0 && lvl != OFF) s = watch(now_s, w); }
        else s = trial(now_s, w);
        open(now_s);
        return s;
    }

private:
    static int order(int rd, int st) { return (rd & 1) ? LEVELS - 1 - st : st; }
    double skip() const { return ph == phase::compare || switched ? CMP_SKIP_S : 0.0; }
    double span() const { return ph == phase::settle ? SETTLE_WIN_S : ph == phase::compare ? CMP_WIN_S : HOLD_WIN_S; }
    void clear() { a_sum = i_sum = i_max = h_ms = 0; a_n = i_n = n = vec = h_n = h_pause = 0; }
    void open(double now) { t0 = now; collecting = skip() <= 0.0; switched = false; blocked = 0; burst = false; clear(); }
    // Is this window play at all? No panel, no other window in front, no menu or film (no vectors), no pause, and not
    // loading (stalls in a row, or 40% of the window) - unless that has gone on for over 30 s: then it is a game that
    // runs badly, and a trial tells. Single hitches are allowed: they are what is looked for.
    bool playing() const
    {
        if (blocked != 0u || h_pause != 0u || n < 20u || i_n < 20u || a_n == 0u) return false;
        if (burst_windows > 0 && burst_windows <= BAD_WINDOWS) return false;
        if (i_n - h_n < 20u || (i_sum - h_ms) / (i_n - h_n) > 70.0) return false;
        return !(seen_vectors && vec * 10u < n * 9u);   // stricter than clean(): a menu's own stutter must not count
    }
    health measure(const result &w) const
    {
        health h; h.windows = 1; h.hitches = (int)h_n; h.hitch_windows = h_n != 0u; h.hitch_ms = h_ms;
        h.arrive = w.arrive; h.interval = (i_sum - h_ms) / (i_n - h_n);
        if (h_n == 0u && w.shown_sd >= 0) { h.sd = w.shown_sd; h.mean = w.shown_mean; h.even_n = 1; }   // a hitch is not unevenness: counted once
        else if (h_n != 0u && w.calm_sd >= 0) { h.sd = w.calm_sd; h.mean = w.calm_mean; h.even_n = 1; }                 // LR264: what lies between the hitches is
        if (w.load >= 0) { h.load = w.load; h.load_n = 1; }
        return h;
    }
    void forget() { last_n = 0; bad = push_bad = 0; }
    said back(double now, unsigned reason)   // the level in use has failed
    {
        why = reason;
        if (lvl > OFF) v[lvl].ok = false;
        lvl = lvl == PUSH && v[SOONER].ok ? SOONER : OFF;
        ph = phase::hold; switched = true; forget();
        if (quiet_until < now + 60.0) quiet_until = now + 60.0;
        return said::stepped_back;
    }
    said watch(double now, const result &w)
    {
        if (!playing())                         // neither good nor bad: what was seen before it still counts
        {
            if (burst_windows == 1 && last_n > 0 && last[0].hitches != 0)   // but the first stalls of this loading fell into the window before
            {
                for (int i = 0; i + 1 < BAD_WINDOWS; ++i) last[i] = last[i + 1];
                --last_n;
            }
            return said::none;
        }
        if (lvl == PUSH && w.push_ms >= 0)      // ours, and measured directly: no trial needed
        {
            if (w.push_ms > MAX_PUSH_MS) ++push_bad; else if (w.push_ms < PUSH_OK_MS) push_bad = 0;
            if (push_bad >= BAD_WINDOWS) return back(now, W_PUSH);
        }
        const health h = measure(w);
        for (int i = BAD_WINDOWS - 1; i > 0; --i) last[i] = last[i - 1];
        last[0] = h; if (last_n < BAD_WINDOWS) ++last_n;
        const bool same = std::fabs(h.interval / base.interval - 1.0) <= 0.15;   // the reference still fits (cap, scene)
        const bool uneven = h.even_n != 0 && near15(h.mean, base.shown_mean) && h.sd > base.shown_sd + 1.0 && h.sd > 1.5 * base.shown_sd;
        bad = h.interval > base.interval * 1.10 || (same && (uneven || h.arrive > base.arrive + 3.0)) ? bad + 1 : 0;
        if (last_n < BAD_WINDOWS || now < quiet_until) return said::none;
        health sum; for (const health &x : last) sum.add(x);
        if (bad < BAD_WINDOWS && !sum.hitchy()) return said::none;
        why = sum.hitchy() ? W_HITCH : h.interval > base.interval * 1.10 ? W_SLOW : uneven ? W_UNEVEN : W_NO_GAIN;
        on1 = sum; trial_lvl = lvl; lvl = OFF; trial_off = true; seg = health{}; seg_windows = 0; ph = phase::trial; switched = true;
        return said::trial_started;
    }
    // "Off" as a trial just saw it is the new reference. LR261: the evenness only when it was seen - with a hitch in every
    // window it was not, and a mean of 0 written here switched the evenness watch off for good. Both values or neither.
    void rebase(const health &off)
    {
        base.arrive = off.a(); base.interval = off.i();
        if (off.even_n > 0) { base.shown_mean = off.m(); base.shown_sd = off.s(); }
    }
    said keep(double now, const health *off)   // not its fault, or not to be told
    {
        if (off != nullptr)
        {
            rebase(*off);
        }
        if (lvl != trial_lvl) switched = true;
        lvl = trial_lvl; ph = phase::hold; forget();
        quiet_until = now + cooldown; if (cooldown < COOLDOWN_MAX_S) cooldown *= 2.0;
        return said::trial_cleared;
    }
    said trial(double now, const result &w)
    {
        ++seg_windows;
        if (playing()) seg.add(measure(w));
        if (seg.windows < BAD_WINDOWS) return seg_windows >= TRIAL_MAX_WINDOWS ? keep(now, nullptr) : said::none;
        if (trial_off)
        {
            off1 = seg; first = worse_with(on1, off1);
            if (first == 0u) return keep(now, &off1);
            lvl = trial_lvl; trial_off = false; seg = health{}; seg_windows = 0; switched = true;
            return said::none;
        }
        const unsigned both = first & worse_with(seg, off1);
        if (both == 0u) return keep(now, &off1);
        const said s = back(now, both);
        rebase(off1);
        return s;
    }
    bool clean() const
    {
        if (blocked != 0u || n < 20u || i_n < 20u || a_n * 10u < n * 9u) return false;
        const double m = i_sum / i_n;
        if (m > 70.0 || i_max > 100.0 || i_max > 3.0 * m) return false;   // loading, a stall, a cut
        return !(seen_vectors && vec * 2u < n);                           // menus and films carry no motion vectors
    }
    void choose()
    {
        double x[ROUNDS], y[ROUNDS], z[ROUNDS], q[ROUNDS];
        for (int i = 0; i < ROUNDS; ++i) { x[i] = r[i][0].arrive; y[i] = r[i][0].interval; z[i] = r[i][0].shown_mean; q[i] = r[i][0].shown_sd; }
        base.arrive = median(x, ROUNDS); base.interval = median(y, ROUNDS); base.shown_mean = median(z, ROUNDS); base.shown_sd = median(q, ROUNDS);
        for (int l = SOONER; l < LEVELS; ++l)
        {
            verdict &d = v[l]; d = verdict{};
            double g[ROUNDS], sl[ROUNDS], un[ROUNDS], ld[ROUNDS], pu[ROUNDS]; int nu = 0, nl = 0, np = 0;
            for (int i = 0; i < ROUNDS; ++i)
            {
                const result &a = r[i][0], &b = r[i][l];
                g[i] = a.arrive - b.arrive; if (g[i] > 0.5) ++d.wins;
                sl[i] = a.interval > 0 ? b.interval / a.interval : 1.0;
                if (a.shown_sd >= 0 && b.shown_sd >= 0) un[nu++] = b.shown_sd - a.shown_sd;
                if (a.load >= 0 && b.load >= 0) ld[nl++] = b.load - a.load;
                if (b.push_ms >= 0) pu[np++] = b.push_ms;
            }
            d.gain = median(g, ROUNDS); d.slower = median(sl, ROUNDS); d.uneven = median(un, nu); d.load = median(ld, nl);
            d.push_ms = np ? median(pu, np) : -1.0;
            d.why = d.gain < MIN_GAIN_MS || d.wins < ROUNDS - 1 ? "saves too little"
                  : d.slower > MAX_SLOWER ? "slows the game"
                  : nu < ROUNDS - 1 ? "evenness not measured"
                  : d.uneven > MAX_UNEVEN_MS ? "frames less even"
                  : nl >= 3 && d.load > MAX_LOAD_PTS ? "loads the render card more"
                  : d.push_ms > MAX_PUSH_MS ? "the push takes too long" : "good";
            d.ok = d.why[0] == 'g';
        }
        lvl = v[PUSH].ok && (!v[SOONER].ok || v[PUSH].gain - v[SOONER].gain >= PUSH_EXTRA_MS) ? PUSH : v[SOONER].ok ? SOONER : OFF;
    }
    static bool near15(double a, double b) { return b > 0 && std::fabs(a / b - 1.0) <= 0.15; }
};
}   // namespace sooner_governor
}   // namespace mgpu
