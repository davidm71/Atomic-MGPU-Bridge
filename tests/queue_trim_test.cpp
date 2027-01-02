// LR265 (QT1): a shorter queue on the game's card - played against a small model of a game and its card.
#include "queue_trim.hpp"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <random>
#include <vector>
using namespace mgpu::queue_trim;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
// The game's thread needs cpu ms to prepare a frame, its card gpu ms to draw it; at most LIMIT frames ahead otherwise (GP2).
struct sim
{
    double cpu, gpu, jitter, cap_ms; unsigned seed; int mode = 1;   // mode: QueueTrim
    double bubble = 0;                                             // extra card time per frame while trimmed: a game that suffers
    governor g; guard gd; wait_limit wl; int timeouts = 0; int starts = 0, keeps = 0, refusals = 0;
    double fps = 0, delay = 0, waits = 0; long long longest_us = 0;
    void play(double seconds, bool loading = false)
    {
        std::mt19937 r(seed); std::normal_distribution<double> nd(0, 1);
        double t = 0, card = 0, prev = 0, due = 0; std::deque<double> done; unsigned long long n = 0, fin = 0; double dsum = 0; unsigned long long dn = 0; double tail = seconds * 0.5;
        while (t < seconds * 1000)
        {
            const double start = t;
            t += std::max(0.2, cpu * (1 + jitter * nd(r)));
            const bool tr = mode == 2 || (mode == 1 && g.trimming());
            card = std::max(card, start + cpu * 0.3) + std::max(0.2, gpu * (1 + jitter * nd(r))) + (tr ? bubble : 0);   // drawing starts while the frame is still being prepared
            if (card < t) card = t;
            // end of the frame: `done` holds the frames before this one, all announced
            while (!done.empty() && done.front() <= t) { done.pop_front(); ++fin; }
            const unsigned long long ahead = frames_ahead(n, fin);
            const double iv = n ? t - prev : 0; prev = t; const unsigned lim = wl.next(iv);
            if (mode == 1) { const said s = g.add(frame{ t / 1000, iv, ahead, !loading }); starts += s == said::started; keeps += s == said::kept; refusals += s == said::refused; }
            if (tr && ahead >= 1 && !loading && gd.may_wait() && done.back() > t) { const double w = std::min((double)lim, done.back() - t); waits += w; t += w; if (w >= lim) { gd.timed_out(); ++timeouts; } }
            done.push_back(card); ++n;
            while (done.size() > 3) { t = std::max(t, done.front()); done.pop_front(); ++fin; }
            if (cap_ms > 0) { due = std::max(due + cap_ms, t); t = due; }
            if (t > tail * 1000) { dsum += card - start; ++dn; }
        }
        fps = dn / (seconds * 0.5); delay = dsum / dn;
    }
};
int main()
{
    int kept = 0, runs = 0; double saved = 0;
    for (unsigned s = 1; s <= 40; ++s)   // the card is the limit: a line forms, shortening it costs nothing
    {
        sim a{ 7, 16, 0.05, 0, s, 0 }, b{ 7, 16, 0.05, 0, s, 1 }, c{ 7, 16, 0.05, 0, s, 2 };
        a.play(120); b.play(120); c.play(120);
        ++runs; kept += b.g.ph == phase::keep; saved += a.delay - b.delay;
        CHECK(b.fps > a.fps * 0.975); CHECK(c.fps > a.fps * 0.975); CHECK(c.delay < a.delay - 8);
        if (s == 1) printf("card limited: off %.1f fps %.1f ms, auto %.1f fps %.1f ms, always %.1f fps %.1f ms\n", a.fps, a.delay, b.fps, b.delay, c.fps, c.delay);
    }
    CHECK(kept >= 38); CHECK(saved / runs > 8); printf("kept %d of %d, %.1f ms saved on average\n", kept, runs, saved / runs);
    for (unsigned s = 1; s <= 40; ++s)   // held by the Limiter, or the game's own thread is the limit: never even starts
    {
        sim a{ 7, 16, 0.05, 25, s, 1 }; a.play(120); CHECK(a.starts == 0 && a.waits == 0);
        sim b{ 16, 7, 0.05, 0, s, 1 }; b.play(120); CHECK(b.starts == 0 && b.waits == 0);
        sim c{ 16, 7, 0.05, 0, s, 2 }; c.play(120); sim d{ 16, 7, 0.05, 0, s, 0 }; d.play(120); CHECK(c.fps > d.fps * 0.99);
    }
    int wrong = 0;
    for (unsigned s = 1; s <= 40; ++s) { sim a{ 7, 16, 0.05, 0, s, 1 }; a.bubble = 1.2; a.play(200); if (a.keeps) ++wrong; CHECK(a.g.ph == phase::rest); }   // it costs this game 7%: refused
    CHECK(wrong == 0);
    for (double gpu : { 5.0, 9.0, 16.0, 25.0, 33.0 }) for (int m = 1; m <= 2; ++m)   // any speed: the wait's limit never gets in the way
    { sim a{ gpu * 0.4, gpu, 0.05, 0, 9, m }; a.play(120); CHECK(a.timeouts == 0); if (m == 1) CHECK(a.g.ph == phase::keep); }
    { sim a{ 7, 16, 0.05, 0, 3, 1 }; a.play(60, true); CHECK(a.starts == 0); }           // never steady
    { governor g; double t = 0; for (int i = 0; i < 400000; ++i) { t += 0.016; g.add(frame{ t, 16, 3, true }); } CHECK(g.ph == phase::rest || g.ph == phase::compare || g.ph == phase::look); CHECK(g.rest_s == REST_MAX_S); }   // the line does not get shorter: pointless, seldom tried
    { governor g; double t = 0; said last = said::none; for (int i = 0; i < 20000 && last != said::gave_up; ++i) { const bool p = i % 100 == 0; t += p ? 1.5 : 0.016; const said x = g.add(frame{ t, p ? 1500.0 : 16.0, 3, true }); if (x != said::none) last = x; if (g.ph == phase::look && i % 100 == 0) { g.ph = phase::compare; } } CHECK(last == said::gave_up); CHECK(!g.trimming()); }   // constant loading
    // LR268: the 8th interruption ends the comparison, the 7th does not.
    { governor g; double t = 0; for (int i = 0; i < 20000 && g.ph != phase::compare; ++i) { t += 0.016; g.add(frame{ t, 16, 3, true }); } CHECK(g.ph == phase::compare);
      for (int k = 1; k <= MAX_REDO; ++k) { t += 0.016; const said w = g.add(frame{ t, 16, 3, false }); CHECK((w == said::gave_up) == (k == MAX_REDO)); CHECK((g.ph == phase::compare) == (k < MAX_REDO)); for (int i = 0; i < 5; ++i) { t += 0.016; g.add(frame{ t, 16, 3, true }); } } }
    // LR266 (1): interruptions of any rhythm. A game that is 50% slower with the wait: it must not stay on unjudged.
    for (double every : { 0.5, 1.0, 2.4, 3.0, 4.0, 4.5, 6.0, 7.4, 9.0 }) for (int kind = 0; kind < 2; ++kind) for (double begin : { 0.0, 4.9, 8.8, 12.0 })
    {
        governor g; double t = 0, on = 0, run = 0, longest = 0, next = begin + every;
        while (t < 240)
        {
            const bool tr = g.trimming(); double ms = tr ? 24 : 16; bool st = true;
            t += ms / 1000; if (tr) { on += ms / 1000; run += ms / 1000; if (run > longest) longest = run; } else run = 0;
            if (t > begin && t >= next) { next = t + every; if (kind) ms = 1500; else st = false; }
            CHECK(g.add(frame{ t, ms, 3, st }) != said::kept);
        }
        CHECK(longest <= 2 * (SKIP_S + WIN_S) + 0.1); CHECK(on < 60); if (on >= 60) printf("  every %.1f kind %d from %.1f: on %.0f s\n", every, kind, begin, on);
    }
    { governor g; double t = 0; bool tr = false; for (int i = 0; i < 3000 && !(g.ph == phase::compare && g.pair == 1); ++i) { t += 0.016; g.add(frame{ t, 16, 3, true }); }   // the pair that begins with "on"
      CHECK(g.trimming()); t += 0.016; g.add(frame{ t, 16, 3, false }); CHECK(!g.trimming() && g.pair == 1 && g.half == 0 && g.redo == 1);
      for (int i = 0; i < 200; ++i) { t += 0.016; g.add(frame{ t, 16, 3, false }); tr |= g.trimming(); } CHECK(!tr && g.redo == 1);                  // one long interruption is one
      for (int i = 0; i < 200; ++i) { t += 0.016; g.add(frame{ t, 16, 3, true }); tr |= g.trimming(); } CHECK(!tr);                                   // off first
      for (int i = 0; i < 6000 && g.ph == phase::compare; ++i) { t += 0.016; g.add(frame{ t, 16, 3, false }); } CHECK(g.ph == phase::rest); }         // the clock ends it
    { governor g; double t = 0; for (int i = 0; i < 3000; ++i) { t += 0.016; g.add(frame{ t, 16, g.trimming() ? 1ull : 3ull, i % 500 != 499 }); } CHECK(g.ph == phase::keep); }   // a few interruptions: still decided
    // LR266 (2): off and on again starts everything over, only the count of waits that ran out stays
    { session q; CHECK(q.follow(0)); CHECK(!q.follow(0)); double t = 5; for (int i = 0; i < 1200; ++i) { t += 0.016; const double iv = q.interval(t); q.wl.next(iv); q.g.add(frame{ t, iv, 3, true }); ++q.frames; ++q.waits; }
      CHECK(q.g.ph == phase::compare); q.gd.timed_out(); q.gd.timed_out(); CHECK(q.gd.suspended != 0);
      CHECK(q.follow(2)); CHECK(q.g.ph == phase::look && !q.g.trimming() && q.g.pair == 0 && q.g.redo == 0 && q.g.t0 < 0); CHECK(q.wl.ms == 0 && q.prev_s < 0 && q.stat_s < 0 && q.waits == 0 && q.frames == 0);
      CHECK(q.gd.timeouts == 2 && q.gd.suspended == 0); CHECK(q.interval(t + 600) == 0); CHECK(!q.follow(2));
      for (int i = 0; i < 20; ++i) q.gd.timed_out(); CHECK(q.ended()); CHECK(q.follow(4)); CHECK(q.ended() && !q.gd.may_wait()); }
    { guard d; unsigned waits = 0, says = 0; for (int i = 0; i < 100000; ++i) if (d.may_wait()) { ++waits; says += d.timed_out(); } CHECK(waits == MAX_TIMEOUTS && says == 1); }
    CHECK(frames_ahead(5, 4) == 1); CHECK(frames_ahead(5, 5) == 0); CHECK(frames_ahead(5, 9) == 0); CHECK(frames_ahead(5, ~0ull) == 0); CHECK(frames_ahead(5, 2) == 3);
    printf("queue_trim: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
