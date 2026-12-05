// ---------------------------------------------------------------------------
// predict_send.hpp - LR122: predictive frame transport (PredictSend=1).
//
// The game's card copies every frame it renders across PCIe to the second card,
// which always takes the NEWEST frame that has arrived when it is free. When
// the second card needs longer per frame than the game (heavy neural rendering
// at a high game frame rate), the frames that arrive while it is busy and are
// overtaken by a newer one before it is free crossed the bus for nothing. One
// user's dual-5090 rig on a PCIe 4.0 x4 link: 65% of the frames sent were never
// used.
//
// This decides, for each game frame, at the moment the game finishes it,
// whether it is worth sending. It is not sent only when the NEXT game frame
// will clearly reach the second card before the second card is free to take
// one - then this frame would be overtaken anyway, and the second card ends up
// with the same frame it would have taken. In every other case it is sent:
//
//   - the second card keeps up (its cycle is not clearly longer than a game
//     frame) - nothing would be wasted;
//   - any estimate is missing, too new (warm-up) or old (stalled);
//   - the frame lands more than three of its cycles ahead (too far to say);
//   - already `max_run` frames in a row were held back (never starve it).
//
// The estimates, all measured (the caller keeps them up to date):
//   game_interval   time between game frames (producer, every frame)
//   arrival_lag     time from "game finished the frame" to "frame available to
//                   the second card": GPU timestamps of the copy's end,
//                   converted to the CPU clock (see lag_sample below)
//   cycle           the second card's time from taking a frame to being ready
//                   for the next one (measured every frame)
//   last_take       when it last took a frame
//
// Times are in one unit (QPC ticks in the add-on, plain numbers in the test).
// No Windows calls here: tests/predict_send_test.cpp simulates producer,
// transport and consumer with jitter and checks the second card takes the same
// frames (or newer) while far fewer cross the bus.
// ---------------------------------------------------------------------------
#pragma once
#include <cstdint>
#include <cmath>

namespace predict_send
{
enum reason : unsigned
{
    SEND_HOLD = 0,       // not sent (the only "hold" outcome)
    SEND_OFF,            // switched off
    SEND_WARMUP,         // estimates not ready yet
    SEND_STALE,          // an estimate has not been updated recently
    SEND_KEEPS_UP,       // the second card is not slower than the game
    SEND_IDLE,           // the second card is waiting for a frame right now
    SEND_FREE_IN_TIME,   // it will be free before the next frame lands: this one is used
    SEND_TOO_FAR,        // lands too many of its cycles ahead to predict
    SEND_RUN_CAP,        // held back max_run in a row already
    REASONS
};

inline const char *reason_name(unsigned r)
{
    static const char *const n[REASONS] = { "held", "off", "warm-up", "stale", "keeps up", "idle",
                                            "free in time", "too far", "run cap" };
    return r < REASONS ? n[r] : "?";
}

// An exponential average that knows how many samples it has and when it was
// last fed. 1/8 weight: follows a change within ~10 samples, rides out one-offs.
struct ema
{
    double v = 0.0;
    uint64_t n = 0;
    int64_t at = 0;     // time of the last sample
    unsigned out = 0;   // outliers in a row (see gate)
    void add(double x, int64_t now)
    {
        v = (n == 0) ? x : v + (x - v) * 0.125;
        ++n;
        at = now;
        out = 0;
    }
    void reset() { v = 0.0; n = 0; at = 0; out = 0; }
    // LR123: a sample more than `factor` x the average (or under 1/factor of
    // it) is an outlier - one stall, one hitch, one clock glitch - and is left
    // out; `accept` of them in a row are a new normal: start again from it.
    // Before `min_n` samples there is no average to judge by. True = used.
    bool gate(double x, int64_t now, double factor, unsigned accept, uint64_t min_n)
    {
        if (factor > 0.0 && n >= min_n && (x > v * factor || x * factor < v))
        {
            if (++out < accept) return false;
            reset();
        }
        add(x, now);
        return true;
    }
    bool ready(uint64_t min_n, int64_t now, int64_t max_age) const { return n >= min_n && now - at <= max_age; }
};

struct params
{
    uint64_t min_samples = 30;     // per estimate, before anything is held back
    double   keep_up = 1.10;       // cycle <= keep_up x game interval = keeps up: send all
    double   margin_abs = 0.0;     // the caller sets it (PredictMarginMs, default 2 ms, in ticks)
    double   margin_rel = 0.10;    // + this fraction of a game interval
    // LR123: the default margin, 2 ms + 10% of a game frame, from the 18
    // scenarios in tests/predict_send_test.cpp: at 2.8 game frames per frame the
    // second card takes, frames sent for nothing fall from 64% to ~47%, and
    // "bad picks" (it takes an older frame, or waits, because of a hold) are 0%
    // with ordinary jitter, ~0.7% averaged over all 18 (hitches, stalls, clock
    // jumps, refresh/load/FG changes), ~8% only with extreme jitter (+-25% game
    // frame, +-3 ms copy, +-20% GPU 1 time). LR122's 1 ms one-sided rule: 7%
    // bad picks averaged, and never under ~6% with jitter at any margin.
    unsigned max_run = 0;          // 0 = derived: floor(cycle / interval), at least 1
    unsigned max_cycles_ahead = 3;
    int64_t  max_age = 0;          // the caller sets it (500 ms in ticks)
    // LR123 (LR122's behaviour: two_sided false, gate_factor 0)
    bool two_sided = true;         // a margin on BOTH sides of a predicted free moment (see decide)
    double gate_factor = 3.0;      // cycle and lag outliers: > 3x or < 1/3 of the average
    unsigned gate_accept = 3;      // ... 3 in a row = the new normal
    uint64_t gate_min = 8;         // the gate works once this many samples exist
};

struct state
{
    ema interval;        // game frame interval
    ema lag;             // arrival lag
    ema cycle;           // the second card's busy-bound cycle
    int64_t last_take = 0;
    int64_t idle_since = 0;   // the second card found nothing to take at this time (0 = not idle)
    int64_t last_frame = 0;   // the producer's previous frame time
    unsigned run = 0;         // frames held back in a row
    bool take_open = false;   // a frame was taken; its cycle ends at the next on_ready
    // LR123: the gate settings, copied from params by configure() (the
    // feeders have no params argument)
    double p_gate_factor = 3.0;
    unsigned p_gate_accept = 3;
    uint64_t p_gate_min = 8;
};

// Copies the gate settings into the state (call after changing params).
inline void configure(state &s, const params &p)
{
    s.p_gate_factor = p.gate_factor; s.p_gate_accept = p.gate_accept; s.p_gate_min = p.gate_min;
}

// LR123: a GPU clock -> CPU clock map from GetClockCalibration pairs. Each new
// pair is checked against the previous one: if the GPU clock is not where the
// previous pair and the elapsed CPU time say it should be, its timestamps
// jumped (D3D12 does not promise them continuous across power-state changes)
// and every lag measured with the old pair is suspect - update() says so and
// the caller starts the lag estimate again.
struct clock_map
{
    uint64_t gpu = 0, cpu = 0;
    double cpu_per_gpu = 0.0;
    int64_t at = 0;
    bool valid = false;
    bool update(uint64_t g, uint64_t c, int64_t now, double cpu_per_gpu_tick, double tol_cpu)
    {
        bool jumped = false;
        if (valid && cpu_per_gpu_tick > 0.0)
        {
            const double expect = (double)cpu + (double)(int64_t)(g - gpu) * cpu_per_gpu_tick;
            jumped = std::fabs((double)c - expect) > tol_cpu;
        }
        gpu = g; cpu = c; cpu_per_gpu = cpu_per_gpu_tick; at = now;
        valid = (g != 0 && c != 0 && cpu_per_gpu_tick > 0.0);
        return jumped;
    }
    // A GPU timestamp on the CPU clock. False with no pair, or one older than
    // max_age (a stale pair drifts; the lag would be off by the drift).
    bool to_cpu(uint64_t ts, double &out, int64_t now, int64_t max_age) const
    {
        if (!valid || ts == 0 || now - at > max_age) return false;
        out = (double)cpu + (double)(int64_t)(ts - gpu) * cpu_per_gpu;
        return true;
    }
};

// The producer: one game frame finished at `now`. Feeds the interval estimate.
inline void on_game_frame(state &s, int64_t now)
{
    if (s.last_frame != 0)
    {
        const double d = (double)(now - s.last_frame);
        // A hitch (load, alt-tab) is not the game's rhythm: more than 4x the
        // average is left out of it, so one long frame does not unlock holds.
        if (d > 0 && (s.interval.n == 0 || d < s.interval.v * 4.0)) s.interval.add(d, now);
    }
    s.last_frame = now;
}

// The second card is ready for its next frame at `now` (it looks, whether or
// not one is there). Its cycle = from taking a frame to being ready again,
// measured every time - so a card that gets faster is seen at once, not only
// when frames happen to be waiting.
inline void on_ready(state &s, int64_t now)
{
    // LR123: through the outlier gate - one stall (alt-tab, a device hiccup, a
    // loading screen on the second card) used to enter the average whole and
    // make it look slow for dozens of frames, holding back frames it wanted.
    if (s.take_open && now > s.last_take)
        s.cycle.gate((double)(now - s.last_take), now, s.p_gate_factor, s.p_gate_accept, s.p_gate_min);
    s.take_open = false;
}

// The second card took a frame at `now`.
inline void on_take(state &s, int64_t now)
{
    s.last_take = now;
    s.take_open = true;
    s.idle_since = 0;
}

// The second card looked and found nothing new.
inline void on_idle(state &s, int64_t now) { if (s.idle_since == 0) s.idle_since = now; }

// One measured arrival lag (frame available - frame finished). Out-of-range
// samples (clock calibration glitches, a frame stuck behind a hitch) dropped.
inline void lag_sample(state &s, double lag, int64_t now, double max_lag)
{
    // LR123: and through the outlier gate (a timestamp from a reused slot, a
    // clock glitch the calibration check has not caught yet)
    if (lag > 0.0 && lag < max_lag)
        s.lag.gate(lag, now, s.p_gate_factor, s.p_gate_accept, s.p_gate_min);
}

// The decision for the game frame finished at `now` (call on_game_frame first).
// Returns SEND_HOLD to hold it back, any other value = send (and why).
inline reason decide(state &s, const params &p, bool on, int64_t now)
{
    auto send = [&](reason r) { s.run = 0; return r; };
    if (!on) return send(SEND_OFF);
    if (s.interval.n < p.min_samples || s.lag.n < p.min_samples || s.cycle.n < p.min_samples || s.last_take == 0)
        return send(SEND_WARMUP);
    // Every estimate must be fresh. The lag and the cycle are fed by the second
    // card: when it has not taken a frame for a while, something changed (menu,
    // hitch, load) - do not trust them.
    if (now - s.interval.at > p.max_age || now - s.cycle.at > p.max_age || now - s.lag.at > p.max_age ||
        now - s.last_take > p.max_age)
        return send(SEND_STALE);

    const double I = s.interval.v, C = s.cycle.v, L = s.lag.v;
    if (I <= 0.0 || C <= I * p.keep_up) return send(SEND_KEEPS_UP);
    if (s.idle_since != 0) return send(SEND_IDLE);

    unsigned cap = p.max_run;
    if (cap == 0) { const double r = C / I; cap = (r >= 2.0) ? (unsigned)r : 1u; }
    if (s.run >= cap) return send(SEND_RUN_CAP);

    // When will this frame land, and when is the second card next free after that?
    const double a0 = (double)now + L;
    const double t0 = (double)s.last_take;
    double k = (a0 - t0) / C;                // free times: t0 + j*C, j >= 1
    unsigned j = (k <= 1.0) ? 1u : (unsigned)k + ((k > (double)(unsigned)k) ? 1u : 0u);
    if (j == 0) j = 1;
    if (j > p.max_cycles_ahead) return send(SEND_TOO_FAR);
    const double free_at = t0 + (double)j * C;

    // Held back only if the NEXT frame lands, with a margin, before that moment:
    // then the second card takes that one, never this one.
    const double margin = p.margin_abs + p.margin_rel * I;
    if (a0 + I + margin > free_at) return send(SEND_FREE_IN_TIME);
    // LR123: AND this frame must land clearly AFTER the previous free moment.
    // LR122 only checked the far side: a frame landing just after a PREDICTED
    // free moment was held, but if the second card was in fact a little later
    // it took an older frame instead of this one, or waited ("bad pick"). The
    // simulation showed it as a floor no margin removed (~6% of frames with
    // ordinary jitter). j == 1: the previous moment is the take itself,
    // observed, not predicted - no margin needed there.
    if (p.two_sided && j >= 2 && a0 < t0 + (double)(j - 1) * C + margin) return send(SEND_FREE_IN_TIME);
    ++s.run;
    return SEND_HOLD;
}
} // namespace predict_send
