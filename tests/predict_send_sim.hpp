// predict_send_sim.hpp - LR123: the simulator behind tests/predict_send_test.cpp.
//
//   game     finishes frame k at t_k (interval I(t), jitter, hitches, stalls)
//   bus      frame k is available to the second card at t_k + lag (jitter)
//   2nd card when ready, takes the NEWEST sent frame that has landed; busy for
//            its work W(t) (jitter); with vsync the next look waits for the
//            next refresh R(t); stalls (alt-tab, device hiccup) on top
//   clock    the lag is MEASURED as in the add-on: the landing time on the GPU
//            clock (which can jump), converted with the latest calibration
//            pair, refreshed every 500 ms by the producer
//
// Time in ms; the rule is fed microsecond ticks. The same seed gives the same
// game, bus and card, so a run with PredictSend and one without differ only
// by what was held back.
#pragma once
#include "../src/predict_send.hpp"
#include <cstdio>
#include <cmath>
#include <vector>
#include <random>
#include <algorithm>
#include <functional>

namespace sim
{
struct span { double at, len; };
struct jump { double at, ms; };     // the GPU clock jumps by `ms` at `at`

struct scenario
{
    const char *name = "";
    int frames = 6000;
    std::function<double(double t)> interval;   // game frame interval at time t (ms)
    std::function<double(double t)> lag;        // true copy lag at time t (ms)
    std::function<double(double t)> work;       // 2nd card's work per frame it takes (ms)
    std::function<double(double t)> refresh;    // FG off + vsync: present at the next vblank (0 = none)
    double jI = 0.10, jL = 1.0, jW = 0.08;      // jitter: fraction of I, ms of lag, fraction of W
    int hitch_every = 0;                        // a 5x game frame every N frames
    std::vector<span> consumer_stalls, producer_stalls;
    std::vector<jump> clock_jumps;
    double cal_period = 500;
    double frame_mb = 26.0;                     // MB that cross per frame (1440p colour+depth+vectors)
    bool ignore_clock_jumps = false;            // LR122 behaviour: no jump check on recalibration
};

struct result
{
    int sent = 0, used = 0, held = 0;
    double idle_ms = 0, busy_ms = 0, end_t = 0;
    std::vector<double> take_t, age;   // take times; game-finish -> take (ms)
    unsigned why[predict_send::REASONS] = {};
    int lag_resets = 0;
    int older_picks = 0;      // took a frame while a newer one had landed but was held back
    int hold_waits = 0;       // found nothing although a held frame had landed

    double waste_pct() const { return sent ? 100.0 * (sent - used) / sent : 0; }
    double idle_pct() const { return 100.0 * idle_ms / std::max(1e-9, idle_ms + busy_ms); }
    double mean_age() const { double a = 0; for (double x : age) a += x; return age.empty() ? 0 : a / age.size(); }
    double p95_age() const { if (age.empty()) return 0; std::vector<double> v = age; std::sort(v.begin(), v.end()); return v[(size_t)(v.size() * 0.95)]; }
    // pacing: how uneven the gaps between frames taken are (std dev, ms) and the worst gap
    double pace_sd() const
    {
        if (take_t.size() < 3) return 0;
        double m = 0; for (size_t i = 1; i < take_t.size(); ++i) m += take_t[i] - take_t[i - 1];
        m /= (take_t.size() - 1);
        double v = 0; for (size_t i = 1; i < take_t.size(); ++i) { const double d = take_t[i] - take_t[i - 1] - m; v += d * d; }
        return std::sqrt(v / (take_t.size() - 1));
    }
    double worst_gap() const { double w = 0; for (size_t i = 1; i < take_t.size(); ++i) w = std::max(w, take_t[i] - take_t[i - 1]); return w; }
};

inline double clock_offset(const scenario &sc, double t)
{
    double o = 0;
    for (auto &j : sc.clock_jumps) if (t >= j.at) o += j.ms;
    return o;
}

// One run. predict=false: every frame sent (today). Same seed = same numbers.
inline result run(const scenario &sc, bool predict, unsigned seed, const predict_send::params *base = nullptr,
                  double margin_ms = 2.0)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    const int N = sc.frames;
    std::vector<double> t(N), arr(N);
    double now = 0;
    for (int k = 0; k < N; ++k)
    {
        double d = sc.interval(now) * (1.0 + sc.jI * u(rng));
        if (sc.hitch_every && k % sc.hitch_every == sc.hitch_every - 1) d = sc.interval(now) * 5.0;
        for (auto &st : sc.producer_stalls) if (now < st.at && now + d >= st.at) d += st.len;
        now += d;
        t[k] = now;
        arr[k] = now + std::max(0.2, sc.lag(now) + sc.jL * u(rng));
    }
    std::vector<double> wj(N * 2);
    for (auto &x : wj) x = u(rng);

    using namespace predict_send;
    state ps;
    params pp = base ? *base : params{};
    pp.margin_abs = margin_ms * 1000.0;   // ticks = microseconds
    pp.max_age = 500000;
    configure(ps, pp);
    clock_map cal;                        // GPU clock -> CPU clock (both in us here; GPU "ticks" = us + offset)
    double cal_at = -1e9;
    const auto us = [](double ms) { return (int64_t)std::llround(ms * 1000.0); };

    result r;
    std::vector<char> sent(N, 0);
    int k = 0, last_pick = -1, wi = 0;
    double free_at = 0;
    for (;;)
    {
        const double tp = (k < N) ? t[k] : 1e300;
        if (tp <= free_at)
        {
            // ---- the producer, game frame k finished at tp
            on_game_frame(ps, us(tp));
            if (predict && tp - cal_at >= sc.cal_period)
            {   // calibration: a (GPU, CPU) pair now
                cal_at = tp;
                const double g = tp + clock_offset(sc, tp);
                if (cal.update((uint64_t)us(g + 1e6), (uint64_t)us(tp + 1e6), us(tp), 1.0, 1000.0) && !sc.ignore_clock_jumps) { ps.lag.reset(); ++r.lag_resets; }
            }
            const reason why = decide(ps, pp, predict, us(tp));
            r.why[why]++;
            sent[k] = (why != SEND_HOLD) ? 1 : 0;
            (sent[k] ? r.sent : r.held)++;
            ++k;
            continue;
        }
        if (k >= N && last_pick >= N - 1) break;
        if (k >= N && free_at > t[N - 1] + 2000) break;
        // ---- the 2nd card is ready at free_at
        const double tc = free_at;
        on_ready(ps, us(tc));
        int best = -1;
        for (int j = k - 1; j > last_pick && j >= 0; --j)
            if (sent[j] && arr[j] <= tc) { best = j; break; }
        {   // diagnostics: did a HELD frame land that is newer than what is available?
            int newest_landed = -1;
            for (int j = k - 1; j > last_pick && j >= 0; --j) if (arr[j] <= tc) { newest_landed = j; break; }
            if (newest_landed >= 0 && !sent[newest_landed]) { if (best >= 0) ++r.older_picks; else ++r.hold_waits; }
        }
        if (best < 0)
        {
            on_idle(ps, us(tc));
            double na = 1e300;
            for (int j = last_pick + 1; j < k; ++j) if (sent[j]) na = std::min(na, arr[j]);
            const double nx = std::min(na, tp);      // a sent frame lands, or the producer makes the next decision
            if (nx >= 1e299) break;
            const double step = std::max(nx, tc + 0.01);
            r.idle_ms += step - tc;
            free_at = step;
            continue;
        }
        on_take(ps, us(tc));
        // the lag sample, through the timestamp path: arrival measured on the
        // GPU clock and converted with the latest calibration
        if (predict && cal.valid)
        {
            const double g_arr = arr[best] + clock_offset(sc, arr[best]);
            double conv;
            if (cal.to_cpu((uint64_t)us(g_arr + 1e6), conv, us(tc), 1000000))
                lag_sample(ps, conv - (double)us(1e6) - (double)us(t[best]), us(tc), 200000.0);   // both clocks carry +1e6 ms
        }
        ++r.used;
        r.take_t.push_back(tc);
        r.age.push_back(tc - t[best]);
        last_pick = best;
        double busy = sc.work(tc) * (1.0 + sc.jW * wj[(wi++) % wj.size()]);
        double ready = tc + busy;
        const double R = sc.refresh ? sc.refresh(tc) : 0.0;
        if (R > 0) ready = std::ceil(ready / R) * R;
        for (auto &st : sc.consumer_stalls) if (tc < st.at + st.len && ready > st.at) ready = std::max(ready, st.at + st.len);
        r.busy_ms += ready - tc;
        free_at = ready;
        if (last_pick >= N - 1) break;
    }
    r.end_t = free_at;
    return r;
}
} // namespace sim
