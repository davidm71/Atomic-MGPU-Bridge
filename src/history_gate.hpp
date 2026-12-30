// history_gate.hpp - LR260 (HG1): when DLSS 5 must not build on its previous picture (HistoryGate).
//
// Neural rendering blends each frame with the one before. After a loading screen, a menu or a camera cut that picture
// belongs to something else. Two signs, both from the game's own DLSS (the calibrator's table), on the game's thread:
//   - its DLSS does not run: loading, a menu, a film. 3 frames in a row, because with work on several threads one call can
//     fall between two frame ends. History starts afresh there and when DLSS is back.
//   - it tells its own DLSS "history is invalid" (the Reset parameter): a cut, a teleport. Afresh, once per flagged frame.
//     A game that says so all the time is not believed.
// The bridge may skip frames, so a frame does not carry "reset" but the NUMBER of fresh starts so far: whoever sees a new
// number starts afresh, however many frames were left out in between.
// The idea of gating on the game's DLSS: upstream Neural-coprocessor 0.4.0 (R323, MIT). Written anew.
//
// Pure arithmetic: tests/history_gate_test.cpp.
#pragma once

namespace mgpu
{
namespace history_gate
{
enum class why : unsigned { none = 0, stopped, returned, cut };
inline const char *why_name(why w)
{
    return w == why::stopped ? "the game's DLSS stopped (loading, menu, film)" : w == why::returned ? "the game's DLSS is back"
         : w == why::cut ? "the game said: new scene" : "?";
}
constexpr unsigned GAP = 3u, PROVEN = 60u, HOLD_MAX = 3600u;   // HOLD_MAX: DLSS was switched off, not loading - history as usual again
constexpr unsigned FLAPS = 12u, FLAP_FRAMES = 1800u;           // stops and returns this often: the sign means nothing in this game
constexpr unsigned CUT_WINDOW = 120u, CUT_MAX = 30u;

// 32 bits per frame: the number, why, and whether DLSS is stopped right now.
struct stamp
{
    unsigned v = 0;
    static stamp of(unsigned epoch, why w, bool stopped) { stamp s; s.v = (epoch << 3) | ((unsigned)w << 1) | (stopped ? 1u : 0u); return s; }
    unsigned epoch() const { return v >> 3; }
    why reason() const { return (why)((v >> 1) & 3u); }
    bool stopped() const { return (v & 1u) != 0u; }
};

struct gate
{
    unsigned long long last = 0; bool have_last = false, proven = false, hold = false, flapping = false;
    unsigned run = 0, missing = 0, epoch = 0, returns = 0, frames = 0, cut_seen = 0, cut_n = 0; bool cut_noisy = false;
    why reason = why::none;

    // Once per game frame. have: the game has a DLSS table. evals: its calls so far. reset: the flag of the newest call.
    stamp frame(bool have, unsigned long long evals, bool reset)
    {
        if (!have) return stamp::of(epoch, reason, false);        // no DLSS in this game: cannot tell, nothing changes
        if (++frames >= FLAP_FRAMES) { frames = 0; returns = 0; }
        const bool ran = have_last && evals != last;
        last = evals; have_last = true;
        if (ran)
        {
            if (run < PROVEN && ++run == PROVEN) proven = true;
            if (missing >= GAP && proven && !flapping)
            {
                fresh(why::returned);
                if (++returns > FLAPS) flapping = true;
            }
            missing = 0; hold = false;
            if (reset) ++cut_seen;
            if (++cut_n >= CUT_WINDOW) { cut_noisy = cut_seen > CUT_MAX; cut_n = 0; cut_seen = 0; }
            if (reset && proven && !cut_noisy && cut_seen <= CUT_MAX) fresh(why::cut);
        }
        else
        {
            if (!proven) run = 0;
            if (missing < 0xFFFFFFFFu) ++missing;
            if (missing == GAP && proven && !flapping) { hold = true; fresh(why::stopped); }
            if (missing >= HOLD_MAX) hold = false;
        }
        return stamp::of(epoch, reason, hold);
    }
private:
    void fresh(why w) { ++epoch; reason = w; }
};

// The bridge's side. mode: HistoryGate 0 off, 1 afresh at every new number and all the while DLSS is stopped, 2 only at new numbers.
struct follower
{
    unsigned seen = 0; bool have = false;
    enum act : int { keep = 0, afresh, afresh_new };   // afresh_new: a new number (worth a log line)
    act next(int mode, stamp s)
    {
        const bool changed = have && s.epoch() != seen;
        seen = s.epoch(); have = true;                 // followed when off too: switching it on is not a new scene
        if (mode == 0) return keep;
        return changed ? afresh_new : (mode == 1 && s.stopped()) ? afresh : keep;
    }
};

// LR261: what mode 1 costs with NrInterval above 1. While DLSS is stopped every frame starts afresh, and a frame that starts
// afresh is a neural one, never a reused one. would_reuse(k, age): would this frame have been reused after k reused ones, with
// the last neural frame `age` game frames back? LR264: that is the neural frame there WOULD have been. The real one is always
// the frame before, so with frames left out by the bridge a kept frame too old to reuse still counted as reusable.
struct cost
{
    unsigned stopped = 0, extra = 0, k = 0;   // frames while stopped; neural only because of the gate
    unsigned long long kept = 0;              // the game frame of the last neural frame there would have been
    // now: this frame, counted in game frames. real_age: how far back the real kept frame is (0: there is none).
    template <class F> void frame(unsigned long long now, unsigned long long real_age, F &&would_reuse)
    {
        ++stopped;
        if (kept == 0ull && real_age != 0ull && real_age < now) kept = now - real_age;   // the first one: still the real one
        if (would_reuse(k, kept != 0ull && now > kept ? now - kept : 0ull)) { ++extra; ++k; } else { k = 0; kept = now; }
    }
    void clear() { *this = cost{}; }
};
}   // namespace history_gate
}   // namespace mgpu
