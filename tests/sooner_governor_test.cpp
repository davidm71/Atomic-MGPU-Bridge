// LR258 (SA7): the choice for DirectX 11 games, against simulated games.
#include "sooner_governor.hpp"
#include "calm_meter.hpp"
#include <cstdio>
#include <random>
using namespace mgpu::sooner_governor;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct game
{
    double fps = 45, pickup = 11, push_cost = 0.1, base = 6;     // pickup: how long the driver keeps the commands by itself (ms)
    double sd = 0.6, sd_sooner = 0, sd_push = 0, load = 70, load_push = 1, slow_push = 1.0, slow_sooner = 1.0;
    double drift = 0;                                           // ms of extra GPU time per minute: the scene gets heavier
    double noise = 1.0; bool nvml = true, vectors = true; double hitch_every = 0;
    double hitch_push = 0, hitch_ms = 140;                      // LR259: every so many seconds, only while the push is on
};
static bool use_calm = true;                                     // LR264: false = as LR263
struct run_out { int lvl = 0; double t = 0; said last = said::none; int crossings = 0, sent_early = 0; double first_early = -1; double choose_t = -1; };

template <class F> static run_out run(governor &g, game m, double secs, unsigned seed, F &&each)
{
    std::mt19937 rng(seed); std::normal_distribution<double> N(0, 1); double next_p = 0;
    run_out o; double t = 0, next_h = m.hitch_every; outside x; double ss = 0, sq = 0, ls = 0, ps = 0; unsigned sn = 0, ln = 0, pn = 0; double load_t = 0; int prev = 0; mgpu::calm_meter cm; double cs_ = 0, cq = 0; unsigned cn = 0;
    while (t < secs)
    {
        bool blocked = false, vec = m.vectors; double extra = 0; each(t, m, blocked, vec, extra);
        const int l = g.level();
        const double T = 1000.0 / m.fps * (l == PUSH ? m.slow_push : l == SOONER ? m.slow_sooner : 1.0);
        double iv = T + 0.4 * N(rng) + extra;
        if (m.hitch_every > 0 && t > next_h) { iv += 140; next_h += m.hitch_every; }
        if (l == PUSH && m.hitch_push > 0 && t > next_p) { iv += m.hitch_ms; next_p = t + m.hitch_push; }
        t += iv / 1000.0;
        const double gpu = m.base + m.drift * t / 60.0;
        const double pick = m.pickup < T ? m.pickup : T;
        frame f; f.now_s = t; f.interval_ms = iv; f.vectors = vec; f.blocked = blocked;
        f.arrive_ms = gpu + (l == OFF ? T : l == SOONER ? pick : m.push_cost) + 0.3 * m.noise * std::fabs(N(rng));
        f.early = l != OFF;
        if (f.early) { ++o.sent_early; if (o.first_early < 0) o.first_early = t; }
        if ((l != OFF) != (prev != OFF)) ++o.crossings;
        prev = l;
        const double sd = m.sd + (l == SOONER ? m.sd_sooner : l == PUSH ? m.sd_push : 0);
        for (int i = 0; i < 4; ++i) { double q = T / 4 + sd * N(rng); if (i == 0 && iv > T + 30) q += iv - T; ss += q; sq += q * q; ++sn; if (cm.take(q)) { cs_ += q; cq += q * q; ++cn; } }
        if (l == PUSH) { ps += m.push_cost; ++pn; }
        if (t - load_t > 1.0) { load_t = t; ls += m.load + (l == PUSH ? m.load_push : 0) + 1.5 * m.noise * N(rng); ++ln; }
        const event e = g.add(f);
        if (e == event::window)
        {
            x.shown_n = sn; x.shown_mean = sn ? ss / sn : 0; x.shown_sd = sn ? std::sqrt(std::fmax(0, sq / sn - x.shown_mean * x.shown_mean)) : 0;
            x.calm_n = use_calm ? cn : 0; x.calm_mean = cn ? cs_ / cn : 0; x.calm_sd = cn ? std::sqrt(std::fmax(0, cq / cn - x.calm_mean * x.calm_mean)) : 0;
            x.load = m.nvml && ln ? ls / ln : -1; x.push_ms = pn ? ps / pn : -1;
            const said s = g.close(t, x); if (s != said::none) o.last = s; if (s == said::chosen || s == said::gave_up) o.choose_t = t;
        }
        if (e != event::none) { ss = sq = ls = ps = cs_ = cq = 0; sn = ln = pn = cn = 0; }
    }
    o.lvl = g.level(); o.t = t; return o;
}
static auto calm = [](double, game &, bool &, bool &, double &) {};
static int pick(game m, unsigned seed, int fixed = 0, double secs = 180) { governor g; g.reset(fixed); return run(g, m, secs, seed, calm).lvl; }

int main()
{
    for (unsigned s = 1; s <= 20; ++s)
    {
        for (double fps : { 30.0, 45.0, 60.0 })
        {
            game m; m.fps = fps;
            m.pickup = 0.3;  CHECK(pick(m, s) == SOONER);                 // the driver sends at once: no push needed
            m.pickup = 11;   CHECK(pick(m, s) == PUSH);
            m.pickup = 99;   CHECK(pick(m, s) == PUSH);                   // only with the next frame: sooner alone saves nothing
        }
        game m; m.pickup = 99;
        { game x = m; x.push_cost = 1.6; CHECK(pick(x, s) == OFF); }       // costs the game's thread too much
        { game x = m; x.slow_push = 1.05; CHECK(pick(x, s) == OFF); }
        { game x = m; x.load_push = 12; CHECK(pick(x, s) == OFF); x.nvml = false; CHECK(pick(x, s) == PUSH); }
        { game x; x.pickup = 5; x.sd = 0.46; x.sd_push = 0.84; CHECK(pick(x, s) == SOONER); x.sd_sooner = 0.84; CHECK(pick(x, s) == OFF); }   // Shadow of the Tomb Raider's 0.46 -> 1.3
        { game x; x.drift = 2.0; CHECK(pick(x, s) == PUSH); x.pickup = 99; x.push_cost = 21; CHECK(pick(x, s) == OFF); }   // the scene gets heavier meanwhile: nobody's fault, nobody's merit
        { game x; x.drift = -2.0; x.pickup = 99; x.push_cost = 21.9; x.base = 12; CHECK(pick(x, s) == OFF); }
        CHECK(pick(m, s, 1) == SOONER); CHECK(pick(m, s, 2) == PUSH);      // set by hand
        {   // nothing before 20 s of steady play; the choice after about 80 s; few changes of course
            governor g; g.reset(0); const run_out o = run(g, m, 180, s, calm);
            CHECK(o.first_early > 20.0 && o.first_early < 30.0); CHECK(o.choose_t > 78 && o.choose_t < 90); CHECK(o.crossings <= 5); CHECK(o.last == said::chosen);
            governor h; h.reset(2); const run_out p = run(h, m, 60, s, calm); CHECK(p.first_early >= 20.0);
        }
        {   // loading, a menu (no vectors) and the panel do not count as play
            governor g; g.reset(0);
            const run_out o = run(g, m, 60, s, [](double t, game &, bool &b, bool &v, double &x) { if (t < 12) x = 200 * (int(t * 10) % 7 == 0); if (t > 25 && t < 35) v = false; if (t > 40 && t < 50) b = true; });
            CHECK(o.sent_early == 0);
        }
        {   // a change of scene inside a round: that round again, the same answer
            governor g; g.reset(0); game x = m;
            const run_out o = run(g, x, 240, s, [](double t, game &y, bool &, bool &, double &e) { if (t > 33 && t < 33.03) e = 400; if (t > 50) y.base = 9; if (t > 61 && t < 61.03) e = 400; });
            CHECK(o.lvl == PUSH); CHECK(g.v[PUSH].gain > 18 && g.v[PUSH].gain < 25);
        }
        {   // never steady: nothing is ever switched on
            governor g; g.reset(0); game x = m; x.hitch_every = 9; const run_out o = run(g, x, 600, s, calm); CHECK(o.lvl == OFF); CHECK(o.sent_early == 0);
        }
        {   // steady first, then hitches all the time: it gives up instead of switching for ever
            governor g; g.reset(0); const run_out o = run(g, m, 3000, s, [](double t, game &, bool &, bool &, double &e) { static int k = 0; const bool quiet = fmod(t, 300.0) < 30.0; if (!quiet && ++k % 100 == 0) e = 150; });
            CHECK(o.lvl == OFF); CHECK(o.last == said::gave_up);
        }
        {   // later clearly less even: one level back after 30 s, not at once, and it stays there
            governor g; g.reset(0); int at100 = -1, at125 = -1, at170 = -1;
            const run_out o = run(g, game{}, 400, s, [&](double t, game &y, bool &, bool &, double &) { if (t > 110) y.sd_push = 2.0; if (t > 105 && at100 < 0) at100 = g.level(); if (t > 127 && at125 < 0) at125 = g.level(); if (t > 230 && at170 < 0) at170 = g.level(); if (t > 260) y.sd_push = 0; });
            CHECK(at100 == PUSH); CHECK(at125 == PUSH); CHECK(at170 == SOONER); CHECK(o.lvl == SOONER);
        }
        {   // another multiplier, another cap, a heavy scene: not a reason to go back
            governor g; g.reset(0); const run_out o = run(g, game{}, 400, s, [](double t, game &y, bool &, bool &, double &) { if (t > 110) { y.fps = 30; y.sd = 2.5; } }); CHECK(o.lvl == PUSH);
        }
#include "sooner_governor_lr259.inl"
        { governor g; g.reset(0); game x; x.pickup = 99; run(g, x, 180, s, calm); CHECK(g.level() == PUSH); g.reset(0); CHECK(g.level() == OFF && g.ph == phase::settle); }
    }
    printf("sooner_governor_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
