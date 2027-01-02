// queue_trim.hpp - LR265 (QT1): a shorter queue on the game's card (QueueTrim).
//
// Without a frame cap a game hands over frames faster than its card draws them. They wait in line, and every frame in line
// is a frame of delay between the mouse and the picture. GP2's brake lets the game run up to three frames ahead. With
// QueueTrim the game's thread waits, at the end of its frame, until the card has finished the frame BEFORE this one. This
// frame's own drawing is already with the card by then, so the card does not run dry unless the game needs longer to prepare a
// frame than the card to draw one - and then there is no line and no wait either.
//
// Whether a game bears that is not assumed but measured (QueueTrim=1), with nothing but on/off comparisons of its own frames:
//   look      no wait. Is there a line at all? Fewer than 1 frame in 4 with a second frame still unfinished: nothing to do
//             (a game held by the Limiter ends here and never waits).
//   compare   4 pairs of short windows, off and on, every second pair the other way round (a slow drift cancels out). On is
//             kept if the game stays within 2% of its speed, does not hitch more, and the line really got shorter.
//             LR266: an interruption (a menu, the panel, loading) throws the pair away and starts it again with "off", so
//             that a wait nobody has judged yet can never stay on; the 8th interruption, or 90 s in all, ends the comparison.
//   keep      on; compared again after 5 minutes.
//   rest      off; compared again after 5, 10, 20, 40 minutes.
// QueueTrim=2 waits always. Every wait is bounded, and the card being far behind (loading) suspends it.
//
// The design is this project's own, on top of GP2's fence. Pure arithmetic: tests/queue_trim_test.cpp.
#pragma once

namespace mgpu
{
namespace queue_trim
{
constexpr double SKIP_S = 0.75, WIN_S = 3.0, LOOK_S = 5.0, KEEP_S = 300.0, REST_S = 300.0, REST_MAX_S = 2400.0;
constexpr double PAUSE_MS = 1000.0, HITCH_X = 2.5, HITCH_MS = 60.0, MAX_SLOWER = 1.02, LINE_SHARE = 0.25, MIN_SHORTER = 0.3;
constexpr int PAIRS = 4, MAX_REDO = 8;
constexpr double COMPARE_MAX_S = 90.0;               // undisturbed it takes 30
constexpr unsigned WAIT_MIN_MS = 30u, WAIT_MAX_MS = 100u, SUSPEND_FRAMES = 30u, MAX_TIMEOUTS = 10u;

enum class phase : int { look = 0, compare, keep, rest };
enum class said : int { none = 0, started, kept, refused, gave_up };

// ahead: frames handed over that the card had not finished when this frame ended, before any wait (1 = only the last one).
struct frame { double now_s = 0, interval_ms = 0; unsigned long long ahead = 0; bool steady = true; };

struct window
{
    double ms = 0, longest = 0, line = 0; unsigned n = 0, lined = 0, hitches = 0;
    void add(const frame &f)
    {
        ++n; line += (double)f.ahead; if (f.ahead >= 2ull) ++lined;
        const double mean = n > 10u ? ms / (double)(n - 1u) : 0.0;
        ms += f.interval_ms;
        if (f.interval_ms > longest) longest = f.interval_ms;
        if (f.interval_ms > HITCH_MS || (mean > 0.0 && f.interval_ms > HITCH_X * mean)) ++hitches;
    }
    double interval() const { return n ? ms / n : 0.0; }
    double queue() const { return n ? line / n : 0.0; }
    double share() const { return n ? (double)lined / n : 0.0; }
};

struct governor
{
    phase ph = phase::look;
    int pair = 0, half = 0, redo = 0;
    double t0 = -1.0, wait_until = 0.0, rest_s = REST_S, compare_t0 = 0.0;
    bool on_first = false, disturbed = false;            // this pair begins with "on"; the frame before was an interruption
    window w, off[PAIRS], on[PAIRS];
    double slower = 1.0, shorter = 0.0, off_ms = 0.0; int more_hitches = 0;   // the last verdict

    void reset() { *this = governor{}; }
    // Wait at the end of this frame?
    bool trimming() const { return ph == phase::keep || (ph == phase::compare && ((half == 0) == on_first)); }

    // Once per game frame. The answer is what to log.
    said add(const frame &f)
    {
        if (!f.steady || f.interval_ms > PAUSE_MS || f.interval_ms <= 0.0)   // a menu, loading, the panel: this window says nothing
        {
            const bool first = !disturbed;
            disturbed = true;
            open(f.now_s);
            if (ph != phase::compare) return said::none;
            half = 0; on_first = false;
            if ((first && ++redo >= MAX_REDO) || f.now_s - compare_t0 > COMPARE_MAX_S) { go_rest(f.now_s); return said::gave_up; }
            return said::none;
        }
        disturbed = false;
        if (t0 < 0.0) open(f.now_s);
        if (ph == phase::compare && f.now_s - compare_t0 > COMPARE_MAX_S) { go_rest(f.now_s); return said::gave_up; }
        switch (ph)
        {
        case phase::keep: case phase::rest:
            if (f.now_s < wait_until) return said::none;
            ph = phase::look; open(f.now_s);
            return said::none;
        case phase::look:
            w.add(f);
            if (f.now_s - t0 < LOOK_S) return said::none;
            if (w.share() < LINE_SHARE) { open(f.now_s); return said::none; }
            ph = phase::compare; pair = half = redo = 0; on_first = false; compare_t0 = f.now_s; open(f.now_s);
            return said::started;
        case phase::compare: break;
        }
        const double age = f.now_s - t0;
        if (age < SKIP_S) return said::none;             // the line needs a moment to fill or empty
        w.add(f);
        if (age < SKIP_S + WIN_S) return said::none;
        (trimming() ? on : off)[pair] = w;
        open(f.now_s);
        if (++half < 2) return said::none;
        half = 0;
        ++pair; on_first = (pair & 1) != 0;
        if (pair < PAIRS) return said::none;
        return judge(f.now_s);
    }

private:
    void open(double now) { t0 = now; w = window{}; }
    void go_rest(double now)
    {
        ph = phase::rest; wait_until = now + rest_s; open(now);
        rest_s = rest_s * 2.0 > REST_MAX_S ? REST_MAX_S : rest_s * 2.0;
    }
    static double middle(double *v)                      // of PAIRS values: the mean without the lowest and the highest
    {
        double lo = v[0], hi = v[0], s = 0.0;
        for (int i = 0; i < PAIRS; ++i) { s += v[i]; if (v[i] < lo) lo = v[i]; if (v[i] > hi) hi = v[i]; }
        return (s - lo - hi) / (double)(PAIRS - 2);
    }
    said judge(double now)
    {
        double r[PAIRS], d[PAIRS], o[PAIRS]; int h = 0;
        for (int i = 0; i < PAIRS; ++i)
        {
            o[i] = off[i].interval(); r[i] = o[i] > 0.0 ? on[i].interval() / o[i] : 1.0;
            d[i] = off[i].queue() - on[i].queue(); h += (int)on[i].hitches - (int)off[i].hitches;
        }
        slower = middle(r); shorter = middle(d); off_ms = middle(o); more_hitches = h;
        if (slower <= MAX_SLOWER && h <= 1 && shorter >= MIN_SHORTER)
        {
            ph = phase::keep; wait_until = now + KEEP_S; rest_s = REST_S; open(now);
            return said::kept;
        }
        go_rest(now);
        return said::refused;
    }
};

// The waits themselves: one that ran out suspends them for a while, ten end them for the session.
struct guard
{
    unsigned suspended = 0, timeouts = 0;
    bool may_wait() { if (timeouts >= MAX_TIMEOUTS) return false; if (suspended != 0u) { --suspended; return false; } return true; }
    bool timed_out() { suspended = SUSPEND_FRAMES; return ++timeouts == MAX_TIMEOUTS; }   // true once: say so
};

// How long a wait may last: the first one finds up to three frames in line, so four of the game's own frame times; never
// longer than GP2's brake (100 ms).
struct wait_limit
{
    double ms = 0.0;
    unsigned next(double interval_ms)
    {
        if (interval_ms > 0.0 && interval_ms < 200.0) ms = ms <= 0.0 ? interval_ms : ms * 0.95 + interval_ms * 0.05;
        const double v = ms * 4.0;
        return v < (double)WAIT_MIN_MS ? WAIT_MIN_MS : v > (double)WAIT_MAX_MS ? WAIT_MAX_MS : (unsigned)v;
    }
};
// Frames announced and not finished. announced is signalled on the game's own queue, so it completes without anything
// more from the game's thread: waiting for it cannot lock up. UINT64_MAX is a lost device.
inline unsigned long long frames_ahead(unsigned long long announced, unsigned long long finished)
{
    return finished == ~0ull || announced <= finished ? 0ull : announced - finished;
}

// LR266: everything the feature remembers between frames. A change of the setting starts it all over - also off and on
// again, which no frame in between has seen, because nothing runs while it is off: `change` counts the changes. Only the
// guard's count of waits that ran out stays for the session.
struct session
{
    governor g; guard gd; wait_limit wl;
    double prev_s = -1.0, stat_s = -1.0; unsigned long long waits = 0, wait_us = 0, longest_us = 0, frames = 0;
    unsigned change = 0; bool started = false;
    // true: started over
    bool follow(unsigned now_change)
    {
        if (started && now_change == change) return false;
        const unsigned kept = gd.timeouts;
        *this = session{};
        gd.timeouts = kept; change = now_change; started = true;
        return true;
    }
    bool ended() const { return gd.timeouts >= MAX_TIMEOUTS; }
    double interval(double now_s) { const double iv = prev_s >= 0.0 ? (now_s - prev_s) * 1000.0 : 0.0; prev_s = now_s; return iv; }
};
}   // namespace queue_trim
}   // namespace mgpu
