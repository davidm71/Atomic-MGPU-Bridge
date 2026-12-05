// predict_send_test.cpp - LR122/LR123: the predictive frame transport rule
// (src/predict_send.hpp).
//
//   1. the rule and its estimators on their own (holds, every "send" reason,
//      the outlier gate, the clock map's jump check and staleness)
//   2. the LR122 defects, shown and fixed (tests/predict_send_sim.hpp):
//      a. the one-sided margin: a floor of "bad picks" no margin removed
//      b. one long stall of the second card poisoning its cycle estimate
//      c. a GPU clock jump feeding wrong lags until the next calibration
//   3. 18 scenarios, PredictSend off vs on (the defaults), each with limits on
//      what it may cost: frames taken, bad picks, frame age, idle, pacing
//   4. the benchmark table: PCIe MB/s, frames taken, GPU 1 idle, pacing,
//      latency - off vs on, printed for the report
//
// "Bad pick": the second card takes an older frame than it would have, or
// waits, because a newer frame was held back. "Waste": frames that crossed
// PCIe and were never taken.
#include "predict_send_sim.hpp"

static int g_checks = 0, g_fails = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fails; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace sim;

static double bad_pct(const result &r) { return r.used ? 100.0 * (r.older_picks + r.hold_waits) / r.used : 0.0; }

static scenario base_sc(const char *name)
{
    scenario s;
    s.name = name;
    s.interval = [](double) { return 6.25; };   // a 160 fps game
    s.lag = [](double) { return 9.0; };
    s.work = [](double) { return 17.5; };       // GPU 1: 2.8 game frames per frame it takes
    return s;
}
static std::function<double(double)> K(double v) { return [v](double) { return v; }; }
static std::function<double(double)> step(double a, double b, double at) { return [=](double t) { return t < at ? a : b; }; }

static predict_send::params lr122()
{
    predict_send::params p;
    p.two_sided = false;
    p.gate_factor = 0;
    return p;
}

int main()
{
    using namespace predict_send;
    // ------------------------------------------------------------ 1. the rule
    {
        state s; params p; p.margin_abs = 2000; p.max_age = 500000;   // microsecond ticks
        CHECK(decide(s, p, false, 1000) == SEND_OFF);
        CHECK(decide(s, p, true, 1000) == SEND_WARMUP);
        int64_t t = 0;
        for (int i = 0; i < 40; ++i) { t += 6250; on_game_frame(s, t); lag_sample(s, 12000, t, 200000); }
        CHECK(decide(s, p, true, t) == SEND_WARMUP);      // no cycle yet
        for (int i = 0; i < 40; ++i) { on_take(s, t - 40000 + i * 1000); on_ready(s, t - 40000 + i * 1000 + 1000); }
        CHECK(decide(s, p, true, t) == SEND_KEEPS_UP);    // a 1 ms cycle keeps up
        // a slow card: 16 ms cycle at a 6.25 ms game interval, lag 12 ms
        state h = s; h.cycle.reset(); for (int i = 0; i < 40; ++i) h.cycle.add(16000, t);
        h.last_take = t;          // free at t+16; this lands t+12, the next t+18.25: this one is taken
        CHECK(decide(h, p, true, t) == SEND_FREE_IN_TIME);
        h.last_take = t + 9000;   // free at t+25; next lands t+18.25 + margin 2.625 = 20.9 <= 25: held
        CHECK(decide(h, p, true, t) == SEND_HOLD);
        CHECK(decide(h, p, true, t) == SEND_HOLD);
        CHECK(decide(h, p, true, t) == SEND_RUN_CAP);     // floor(16 / 6.25) = 2 in a row at most
        // two-sided: a frame landing just after a PREDICTED free moment is sent
        state ts = s; ts.cycle.reset(); for (int i = 0; i < 40; ++i) ts.cycle.add(10000, t);
        ts.lag.reset(); for (int i = 0; i < 40; ++i) ts.lag.add(21000, t);
        ts.last_take = t;   // free at t+10, t+20, t+30; lands t+21 (1 ms after the 2nd) - next t+27.25
        ts.cycle.v = 10000; ts.interval.v = 6250;
        params one = p; one.two_sided = false;
        state ts2 = ts;
        CHECK(decide(ts2, one, true, t) == SEND_HOLD);           // LR122 held it
        CHECK(decide(ts, p, true, t) == SEND_FREE_IN_TIME);      // LR123: too close to the predicted moment
        state w = h; w.run = 0; on_idle(w, t); CHECK(decide(w, p, true, t) == SEND_IDLE);
        state st = h; st.run = 0; CHECK(decide(st, p, true, t + 600000) == SEND_STALE);
        state far = h; far.run = 0; far.lag.reset(); for (int i = 0; i < 40; ++i) far.lag.add(80000, t);
        CHECK(decide(far, p, true, t) == SEND_TOO_FAR);
        state hi = s; const double before = hi.interval.v; on_game_frame(hi, hi.last_frame + 100000);
        CHECK(hi.interval.v == before);                          // a hitch stays out of the interval
        for (unsigned r = 0; r < REASONS; ++r) CHECK(reason_name(r)[0] != '?');
    }
    {   // the outlier gate
        state s; configure(s, params{});
        int64_t t = 0;
        on_take(s, t);
        for (int i = 0; i < 20; ++i) { t += 17500; on_ready(s, t); on_take(s, t); }
        const double c0 = s.cycle.v;
        t += 500000; on_ready(s, t); on_take(s, t);              // one 500 ms stall
        CHECK(s.cycle.v == c0);                                  // left out
        for (int i = 0; i < 2; ++i) { t += 17500; on_ready(s, t); on_take(s, t); }
        CHECK(std::fabs(s.cycle.v - 17500) < 1.0);
        // three slow cycles in a row are a new normal
        for (int i = 0; i < 3; ++i) { t += 80000; on_ready(s, t); on_take(s, t); }
        CHECK(s.cycle.v == 80000);
        // the lag: out-of-range samples dropped; an outlier held back
        state l; configure(l, params{});
        for (int i = 0; i < 20; ++i) lag_sample(l, 9000, i, 200000);
        lag_sample(l, -5, 30, 200000); lag_sample(l, 300000, 31, 200000);
        CHECK(l.lag.n == 20);
        lag_sample(l, 60000, 32, 200000);
        CHECK(l.lag.v == 9000);
    }
    {   // the clock map
        clock_map m;
        double out = 0;
        CHECK(!m.to_cpu(100, out, 0, 1000));                     // no pair yet
        CHECK(!m.update(1000000, 5000000, 0, 10.0, 10000.0));    // first pair: no jump possible
        CHECK(m.to_cpu(1000100, out, 10, 1000) && out == 5001000.0);
        CHECK(m.to_cpu(999900, out, 10, 1000) && out == 4999000.0);   // a timestamp BEFORE the pair
        // a pair 500 GPU ticks later on a continuous clock: 5000 CPU ticks later
        CHECK(!m.update(1000500, 5005000, 500, 10.0, 10000.0));
        // the GPU clock jumped 2000 ticks (20000 CPU ticks) forward: caught
        CHECK(m.update(1003000, 5010000, 1000, 10.0, 10000.0));
        CHECK(!m.to_cpu(1003000, out, 3000, 1000));              // the pair is older than max_age
        // 64-bit wrap of the GPU counter: still signed, still continuous
        clock_map w;
        w.update(0xFFFFFFFFFFFFFF00ull, 1000000, 0, 1.0, 100.0);
        CHECK(!w.update(0x0000000000000100ull, 1000512, 1, 1.0, 100.0));
        CHECK(w.to_cpu(0xFFFFFFFFFFFFFFF0ull, out, 1, 100) && out == 1000512.0 - 0x110);
    }

    // ------------------------------------------------- 2. the LR122 defects
    {
        std::printf("-- LR122 defect a: the one-sided margin (ordinary jitter)\n");
        scenario s = base_sc("jitter");
        const result o = run(s, false, 77);
        const params old = lr122();
        double floor_bad = 100;
        for (double m : {2.0, 3.0, 4.0}) floor_bad = std::min(floor_bad, bad_pct(run(s, true, 77, &old, m)));
        const result n = run(s, true, 77);
        std::printf("   LR122 best bad picks at 2-4 ms margin %.2f%%; LR123 %.2f%% (waste %.1f%% -> %.1f%%)\n", floor_bad, bad_pct(n),
                    o.waste_pct(), n.waste_pct());
        CHECK(floor_bad > 4.0);          // the defect: a floor no margin removed
        CHECK(bad_pct(n) < 0.5);         // fixed
        CHECK(n.used >= o.used);
    }
    {
        std::printf("-- LR122 defect b: one long GPU 1 stall poisons the cycle estimate\n");
        scenario s = base_sc("stalls");
        s.consumer_stalls = {{6000, 500}, {12000, 500}, {18000, 500}, {24000, 500}, {30000, 500}};
        const result o = run(s, false, 77);
        params nogate; nogate.gate_factor = 0;
        const result a = run(s, true, 77, &nogate), b = run(s, true, 77);
        std::printf("   no gate: %+d frames, %.2f%% bad; gate: %+d frames, %.2f%% bad\n", a.used - o.used, bad_pct(a), b.used - o.used, bad_pct(b));
        CHECK(a.used < o.used - 5);      // the defect
        CHECK(b.used >= o.used && bad_pct(b) < 0.2);
    }
    {
        std::printf("-- LR122 defect c: GPU clock jumps (+20 ms, 5 times)\n");
        scenario s = base_sc("clock");
        s.clock_jumps = {{6000, 20}, {12000, 20}, {18000, 20}, {24000, 20}, {30000, 20}};
        s.ignore_clock_jumps = true;
        params nogate; nogate.gate_factor = 0;
        const result a = run(s, true, 77, &nogate);
        s.ignore_clock_jumps = false;
        const result b = run(s, true, 77);
        std::printf("   no jump check or gate: %.2f%% bad; LR123: %.2f%% bad, %d lag restarts\n", bad_pct(a), bad_pct(b), b.lag_resets);
        CHECK(bad_pct(a) > 0.5);
        CHECK(bad_pct(b) < 0.1 && b.lag_resets == 5);
    }

    // ---------------------------------------------- 3. scenarios, with limits
    struct lim { double used_loss_pct, bad, age_ms, idle_pts, pace_ms, min_cut_pts; };
    struct item { scenario sc; lim l; };
    std::vector<item> L;
    const lim normal{0.10, 0.5, 0.10, 0.10, 0.10, 10.0};
    auto add = [&](const char *n, std::function<void(scenario &)> f, lim l) { scenario s = base_sc(n); f(s); L.push_back({s, l}); };
    add("jitter", [](scenario &) {}, normal);
    add("heavy jitter", [](scenario &s) { s.jI = 0.25; s.jL = 3; s.jW = 0.2; }, {0.5, 10.0, 0.4, 0.3, 0.1, 10.0});
    add("hitches every 300", [](scenario &s) { s.hitch_every = 300; }, {0.5, 2.5, 0.10, 0.3, 0.5, 10.0});
    add("long pipeline 30 ms", [](scenario &s) { s.lag = K(30); s.jL = 2; }, {0.1, 3.0, 0.15, 0.1, 0.1, 10.0});
    add("vsync 60 Hz, NR 5 ms", [](scenario &s) { s.work = K(5); s.refresh = K(16.667); }, normal);
    add("refresh 60 -> 144 Hz", [](scenario &s) { s.work = K(5); s.refresh = step(16.667, 6.944, 18000); }, normal);
    add("refresh 144 -> 60 Hz", [](scenario &s) { s.work = K(5); s.refresh = step(6.944, 16.667, 18000); }, normal);
    add("GPU 1 load up 5 -> 17.5 ms", [](scenario &s) { s.work = step(5, 17.5, 18000); }, normal);
    add("GPU 1 load down 17.5 -> 5 ms", [](scenario &s) { s.work = step(17.5, 5, 18000); }, normal);
    add("FG 2x -> 4x (12 -> 19 ms)", [](scenario &s) { s.work = step(12, 19, 18000); }, normal);
    add("FG 4x -> 2x (19 -> 12 ms)", [](scenario &s) { s.work = step(19, 12, 18000); }, normal);
    add("GPU 1 stalls 500 ms x5", [](scenario &s) { s.consumer_stalls = {{6000,500},{12000,500},{18000,500},{24000,500},{30000,500}}; }, {0.1, 0.5, 0.10, 0.1, 0.5, 10.0});
    add("game stalls 400 ms x5", [](scenario &s) { s.producer_stalls = {{6000,400},{12000,400},{18000,400},{24000,400},{30000,400}}; }, {0.1, 0.5, 0.10, 0.1, 0.5, 10.0});
    add("GPU clock +20 ms x5", [](scenario &s) { s.clock_jumps = {{6000,20},{12000,20},{18000,20},{24000,20},{30000,20}}; }, normal);
    add("GPU clock -6 ms x5", [](scenario &s) { s.clock_jumps = {{6000,-6},{12000,-6},{18000,-6},{24000,-6},{30000,-6}}; }, normal);
    add("x2 passes, 120 fps", [](scenario &s) { s.interval = K(8.33); s.lag = K(11); s.work = K(15); }, {0.1, 0.5, 0.10, 0.1, 0.1, 0.5});
    add("ratio 1.5", [](scenario &s) { s.work = K(9.4); }, {0.1, 0.5, 0.10, 0.1, 0.1, -1.0});
    add("keeps up (NR 5 ms, 40 fps)", [](scenario &s) { s.interval = K(25); s.lag = K(12); s.work = K(5); }, {0, 0, 0, 0, 0, -1.0});

    std::printf("\n-- 4. PredictSend OFF vs ON (defaults: 2 ms + 10%%, two-sided, gate). 26 MB per frame crossing.\n");
    std::printf("%-29s %-4s %9s %6s %6s %6s %9s %10s %11s %6s\n", "scenario", "", "PCIe MB/s", "taken", "waste", "idle", "pace sd", "worst gap", "age mean/95", "bad");
    for (auto &it : L)
    {
        const result o = run(it.sc, false, 77), n = run(it.sc, true, 77);
        for (int v = 0; v < 2; ++v)
        {
            const result &r = v ? n : o;
            std::printf("%-29s %-4s %9.0f %6d %5.1f%% %5.2f%% %7.2fms %8.1fms %5.1f/%5.1fms %5.2f%%\n", v ? "" : it.sc.name, v ? "ON" : "off",
                        r.sent * it.sc.frame_mb / (r.end_t / 1000.0), r.used, r.waste_pct(), r.idle_pct(), r.pace_sd(), r.worst_gap(),
                        r.mean_age(), r.p95_age(), bad_pct(r));
        }
        const lim &l = it.l;
        CHECK(n.used >= o.used * (1.0 - l.used_loss_pct / 100.0) - 0.5);
        CHECK(bad_pct(n) <= l.bad);
        CHECK(n.mean_age() <= o.mean_age() + l.age_ms);
        CHECK(n.idle_pct() <= o.idle_pct() + l.idle_pts);
        CHECK(n.pace_sd() <= o.pace_sd() + l.pace_ms);
        CHECK(n.worst_gap() <= o.worst_gap() + 15.0);           // never a long extra freeze
        if (l.min_cut_pts >= 0) CHECK(o.waste_pct() - n.waste_pct() >= l.min_cut_pts);
        if (l.min_cut_pts < 0 && o.waste_pct() == 0) { CHECK(n.held == 0); CHECK(n.sent == o.sent); }
    }

    std::printf("predict_send: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
