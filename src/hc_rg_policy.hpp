// hc_rg_policy.hpp - LR158: the decisions behind HC1 (HudCopyLast) and RG1 (RingRecheck),
// kept free of D3D12 so the failure paths can be tested on any platform
// (tests/hc_rg_policy_test.cpp). gpu1_context.cpp calls these; it does not
// re-implement them.
#pragma once

#include <cstddef>
#include <cmath>

namespace mgpu
{
// ---------------------------------------------------------------------------
// HC1: the neural job goes out as two packages. Package 2 (HUD put-back, frame
// generation, the barriers back to rest) reads tex_ui, which the copy queue's
// second list writes under cqf_ui. Package 1 is already submitted when this is
// decided.
namespace hcpolicy
{
enum class pkg2
{
    send,                 // the queue Wait on cqf_ui was enqueued: send package 2 behind it
    send_after_cpu_wait,  // the queue Wait failed, but the CPU saw cqf_ui reach f: the copy is
                          // finished, so package 2 cannot race it - send it (no Wait needed)
    withhold              // neither: package 2 must not run unordered against the copy
};

// cpu_wait: result of the bounded CPU wait for cqf_ui >= f, used only when the
// queue Wait failed. 0 = reached, 1 = timed out, 2 = the device was removed.
inline pkg2 second_package(bool queue_wait_ok, int cpu_wait)
{
    if (queue_wait_ok) return pkg2::send;
    return cpu_wait == 0 ? pkg2::send_after_cpu_wait : pkg2::withhold;
}

struct frame_result
{
    bool produced;        // the frame may be published (fg_ready, history, view)
    bool halt_stream;     // resources were left mid-frame (package 2 withheld): stop the stream
    bool drop_view;       // clear tex_ui_show - the view must not read a half-made frame
    bool timing_discard;  // the GPU-time slot's end mark was in package 2: retire it unread
};

// withheld: package 2 was not sent. signal_ok: the neural fence Signal after the
// packages succeeded. wait_ok: its completion was observed (not timed out, not removed).
inline frame_result finish(bool withheld, bool signal_ok, bool wait_ok)
{
    frame_result r{};
    r.produced = !withheld && signal_ok && wait_ok;
    r.halt_stream = withheld;
    r.drop_view = withheld;
    r.timing_discard = withheld;
    return r;
}

// LR158b (HC3): the HUD copy list was executed on the copy queue, then its fence Signal failed.
// Its completion can no longer be observed, so nothing may write tex_ui on another queue after
// it: the stream halts (the same halt as a withheld second package). track: cqf_ui_value can be
// set to the signalled value (false = it holds UINT64_MAX, "unobservable").
struct copy_signal { bool track; bool hc_off; bool halt_stream; };
inline copy_signal after_copy_signal(bool signal_ok)
{
    copy_signal r{};
    r.track = signal_ok;
    r.hc_off = !signal_ok;
    r.halt_stream = !signal_ok;
    return r;
}

// The inline (neural-queue) unpack and a HUD copy still on the copy queue. value: cqf_ui_value
// (0 none, UINT64_MAX unobservable). Returns: 0 nothing to wait for, 1 queue-wait for value,
// 2 must not write (unobservable copy - only reachable if the HC3 halt were bypassed).
inline int inline_hud_guard(unsigned long long value, unsigned long long arrived, unsigned long long completed)
{
    if (value == 0) return 0;
    if (value == ~0ull) return 2;
    if (value > arrived || completed >= value) return 0;
    return 1;
}
} // namespace hcpolicy

// ---------------------------------------------------------------------------
// GP6: GP5's hook contexts. A context's table and Windows' table pointer are written once, when it
// is first filled, and never again for the session (contexts are static storage, never freed or
// refilled). So whatever context a call finds - even one being retired at that moment - holds
// exactly what it held when the call found it. An attach may take back a used, not-live context
// only if the table it would build is identical to the one stored (same Windows table, same
// entries): nothing is rewritten. Otherwise it fills an unused one, or is declined.
namespace gppolicy
{
struct ctx_view { bool used; bool live; bool same_table; bool same_obj; };
struct pick { int index; bool fill; };
inline pick choose(const ctx_view *c, unsigned n)
{
    int same = -1, other = -1;
    for (unsigned i = 0; i < n; ++i)
        if (c[i].used && !c[i].live && c[i].same_table)
        {
            if (c[i].same_obj) { if (same < 0) same = (int)i; }
            else if (other < 0) other = (int)i;
        }
    if (same >= 0) return { same, false };
    if (other >= 0) return { other, false };
    for (unsigned i = 0; i < n; ++i)
        if (!c[i].used) return { (int)i, true };
    return { -1, false };
}
// PS5 (LR244): own-window mode - is the game's window completely behind the picture, so its Present can be
// skipped? The panel is drawn ON the picture, which stays on top. Not while the game runs at another size:
// then the picture is up only for the panel and the game's frames are not being handed over.
inline bool picture_covers(bool on_top, bool panel, bool skip_with_panel, bool size_differs)
{
    return on_top && (!panel || (skip_with_panel && !size_differs));
}
} // namespace gppolicy

// ---------------------------------------------------------------------------
// RG1: timing copies out of a candidate ring before the game uses it.
namespace rgpolicy
{
// How one test copy ended.
enum class copy_end
{
    done,          // completion observed (or nothing was executed)
    timed_out,     // executed, waited, never completed: may still be reading the ring
    removed,       // the device was removed: nothing will complete, and nothing needs to
    unobservable   // executed, but its Signal failed: completion can never be established
};

struct copy_step
{
    bool executed;     // ExecuteCommandLists was called
    bool signal_ok;    // the queue Signal after it succeeded
    bool event_ok;     // SetEventOnCompletion succeeded (else: bounded fence polling)
    int  wait;         // 0 completed, 1 timed out, 2 device removed (event or polling)
};

inline copy_end classify(const copy_step &s)
{
    if (!s.executed) return copy_end::done;
    if (!s.signal_ok) return copy_end::unobservable;
    if (s.wait == 2) return copy_end::removed;
    if (s.wait == 1) return copy_end::timed_out;
    return copy_end::done;
}

// A ring whose test copy may still be reading it is never used and never freed.
inline bool quarantine(copy_end e) { return e == copy_end::timed_out || e == copy_end::unobservable; }

// The test objects (queue, list, buffers, the neural card's view of the heap) may
// be released only when no executed copy is outstanding.
inline bool may_release_test_objects(copy_end e) { return e == copy_end::done || e == copy_end::removed; }

// One measurement of one ring.
struct measured
{
    bool ok;          // every copy completed; spread is valid
    copy_end end;     // how the measurement ended (done when ok)
    double spread;    // % (slowest - fastest) / fastest, when ok
    double score = 0.0; // LR161: absolute cost, zero = legacy selection
    bool unproven = false; // RG7 (LR226): uneven, but no slot was proven slow - kept
    bool close = false; // RB3 (LR219): the slowest and the fastest slot are too close in ms to matter
};

// RB3: 3 % of a 9 ms copy is 0.27 ms, 3 % of a 0.57 ms copy is 0.02 ms - below what timing can tell apart.
// A gap under min_us microseconds counts as even whatever its percentage. 0 = percentage only.
inline bool gap_is_close(double fastest_ms, double slowest_ms, int min_us)
{
    return min_us > 0 && fastest_ms > 0.0 && slowest_ms >= fastest_ms && (slowest_ms - fastest_ms) * 1000.0 < (double)min_us;
}
// RB3: the two settings with an automatic value (-1): on for a ring made in the background (RingBackground=1,
// where the game runs beside the timing), as before for a ring made on the game's thread.
// GPU time: 0 CPU, 1 CPU + GPU in the log, 2 GPU (needs timestamps), 3 GPU where the card has them, else CPU.
inline int gpu_time_mode(int key, bool background)
{
    if (key == 1 || key == 2) return key;
    return key < 0 && background ? 3 : 0;
}
inline int min_gap_us(int key, bool background)
{
    if (key < 0) return background ? 100 : 0;
    return key > 1000 ? 1000 : key;
}

// LR221: one slot's time from its three timed passes. A slot that is really slow (its memory) is slow in every
// pass; a game running beside the check can only make a pass slower. So for a ring made in the background the
// fastest pass counts; on the game's thread, where nothing runs beside it, the median as before.
inline double slot_ms(double a, double b, double c, bool background)
{
    const double lo = a < b ? (a < c ? a : c) : (b < c ? b : c);
    if (background) return lo;
    const double hi = a > b ? (a > c ? a : c) : (b > c ? b : c);
    return (a != lo && a != hi) ? a : (b != lo && b != hi) ? b : (c != lo && c != hi) ? c : (a == b || a == c) ? a : b;
}

// RG6 (LR225, RingRecheckConfirm=1, rings made in the background only): the slots an uneven check would blame.
// The three passes run in the same order at a steady pace, and so does the game beside them: the same slot can meet
// the game's copy in every pass and look slow without being slow. Those slots alone are timed again, out of step;
// a slot whose memory is slow stays slow. Returns how many are over the limit; mark[k] says which.
inline unsigned slow_slots(const double *ms, unsigned n, double pct, int min_us, bool *mark)
{
    double lo = 0.0;
    for (unsigned k = 0; k < n; ++k) { mark[k] = false; if (ms[k] > 0.0 && (lo == 0.0 || ms[k] < lo)) lo = ms[k]; }
    unsigned c = 0;
    if (lo <= 0.0) return 0;
    for (unsigned k = 0; k < n; ++k)
        if (ms[k] > lo * (1.0 + pct / 100.0) && !gap_is_close(lo, ms[k], min_us)) { mark[k] = true; ++c; }
    return c;
}

// RG7 (LR226): when may a ring be given up? LR225 timed a slow slot again once or twice and still blamed two good
// rings in RoboCop: the card was busy with our own start-up and the game's loading, so most copies of ANY slot were
// slow. A slot is now blamed only on evidence: the fastest slot is timed just before and just after it, and the
// round counts against the slot only if both of those were at full speed. STRIKES such rounds without one
// full-speed copy = its memory is slow. One full-speed copy clears it at any time. Neither within the time there
// is = not proven: the ring is kept (the ring's own slot choice, ARSM, goes on watching it in play).
class slow_proof
{
    static const unsigned N = 64;
    unsigned strikes_[N] = {};
    double pct_; int min_us_;
public:
    static const unsigned STRIKES = 4;
    slow_proof(double pct, int min_us) : pct_(pct), min_us_(min_us) {}
    bool at_speed(double ms, double best, double slack) const
    {
        return ms > 0.0 && (ms <= best * (1.0 + slack * pct_ / 100.0) || gap_is_close(best, ms, min_us_));
    }
    // One round for slot k. True: proven slow.
    bool round(unsigned k, double before, double slot, double after, double best)
    {
        if (k >= N || best <= 0.0 || slot <= 0.0) return false;
        if (at_speed(slot, best, 1.0)) { strikes_[k] = 0; return false; }
        if (at_speed(before, best, 2.0) && at_speed(after, best, 2.0)) ++strikes_[k];   // a quiet moment, and still slow
        return strikes_[k] >= STRIKES;
    }
    unsigned strikes(unsigned k) const { return k < N ? strikes_[k] : 0u; }
};
// How long the evidence may take: nobody waits while the arm is still held for the game's vectors.
inline unsigned long long proof_ms(bool arm_waits) { return arm_waits ? 300ull : 1500ull; }

// RG8 (LR227): a ring kept without proof is judged later from the timings ARSM takes of the real frames anyway - no
// extra copies. A slot whose memory is slow is slow in every window, so the calmest window tells. Only a verdict for
// the log; moving a slow slot out of use is ARSM's job, with its own limits.
class later
{
    bool on_ = false; unsigned n_ = 0; double spread_ = 1e30, gap_ = 1e30;
public:
    static const unsigned WINDOWS = 10;
    void arm() { *this = later(); on_ = true; }
    // The medians of one complete window. True once: the verdict is in.
    bool window(const double *ms, unsigned n)
    {
        if (!on_ || n < 2) return false;
        double lo = ms[0], hi = ms[0];
        for (unsigned k = 1; k < n; ++k) { if (ms[k] < lo) lo = ms[k]; if (ms[k] > hi) hi = ms[k]; }
        if (!(lo > 0.0)) return false;
        const double sp = 100.0 * (hi - lo) / lo;
        if (sp < spread_) { spread_ = sp; gap_ = hi - lo; }
        if (++n_ < WINDOWS) return false;
        on_ = false;
        return true;
    }
    double spread() const { return spread_; }
    double gap_ms() const { return gap_; }
    bool even() const { return spread_ <= 3.0 || gap_ * 1000.0 < 100.0; }
    // LR228: bad enough for a line on the picture: over 15 % and a millisecond in the calmest window.
    bool worth_saying() const { return spread_ > 15.0 && spread_ < 1e29 && gap_ > 1.0; }
};

const unsigned MAX_RINGS = 8;

struct plan
{
    int chosen;                   // index of the ring to use, -1 = none (abort the arm)
    bool abort;                   // the arm must fail (device removed, or no usable ring)
    bool removed;                 // the device was removed during the check
    unsigned made;                // rings made, indices 0..made-1
    bool quarantined[MAX_RINGS];  // never used, never released (an outstanding test copy)
    bool release[MAX_RINGS];      // free these
    bool measured_ok[MAX_RINGS];
    double spread[MAX_RINGS];
    double score[MAX_RINGS];
    bool unproven[MAX_RINGS];     // RG7
    bool settled[MAX_RINGS];      // even, or not proven uneven
};

// The ring check. mode 1 = measure only, 2 = replace an uneven ring (up to 3 new),
// 3 = test: always one more ring as well. make(i) makes ring i (false = failed),
// measure(i, last, force) measures it (and logs). Rules:
//   - a ring whose test copy did not provably finish is quarantined: excluded, kept;
//   - after a quarantine the check stops measuring; a ring already measured is used,
//     else one new ring is made and used unmeasured, else the arm fails;
//   - a removed device fails the arm (every ring may then be released);
//   - a measurement that failed before any copy ran leaves its ring usable, unmeasured.
// LR169: make(i) may also say the device was removed - never an ordinary "could not make" (which keeps the
// best ring so far): a removed device ends the check like a removed measurement, every ring is freed.
enum class made { ok, failed, removed };
inline made as_made(bool b) { return b ? made::ok : made::failed; }
inline made as_made(made m) { return m; }
template <class Make, class Measure>
plan check_rings(int mode, double pct, Make make, Measure measure)
{
    plan p{};
    p.chosen = -1;
    const unsigned tries = (mode >= 2) ? 4u : 1u;
    bool need_spare = false;
    for (unsigned t = 0; t < tries && p.made < MAX_RINGS; ++t)
    {
        const made r = as_made(make(p.made));
        if (r == made::removed) { p.removed = true; p.abort = true; break; }
        if (r != made::ok) break;
        const unsigned i = p.made++;
        const bool last = (t + 1u == tries);
        const bool force = (mode == 3 && t == 0);
        const measured m = measure(i, last, force);
        if (m.end == copy_end::removed) { p.removed = true; p.abort = true; break; }
        if (quarantine(m.end)) { p.quarantined[i] = true; need_spare = true; break; }
        p.measured_ok[i] = m.ok;
        p.spread[i] = m.ok ? m.spread : 1e30;
        p.score[i] = m.ok && std::isfinite(m.score) && m.score > 0.0 ? m.score : 0.0;
        if (!m.ok) break;                                  // measuring is not possible here: stop
        const bool even = m.close || m.spread <= pct || m.unproven;
        p.unproven[i] = m.unproven; p.settled[i] = even;
        if ((even && !force) || mode == 1 || last) break;
    }
    if (!p.removed)
    {
        for (unsigned i = 0; i < p.made; ++i)
        {
            if (p.quarantined[i]) continue;
            if (p.chosen < 0) { p.chosen = (int)i; continue; }
            const unsigned c = (unsigned)p.chosen;
            // Prefer valid measurements, then absolute transfer cost when both have it.
            // Preserve the legacy spread policy for old callers / unavailable scores.
            if (p.measured_ok[i] != p.measured_ok[c]) {
                if (p.measured_ok[i]) p.chosen = (int)i;
            } else if ((p.unproven[i] || p.unproven[c]) && p.settled[i] != p.settled[c]) {
                if (p.settled[i]) p.chosen = (int)i;       // RG7: a ring proven slow never wins on its number
            } else if (p.score[i] > 0.0 && p.score[c] > 0.0) {
                if (p.score[i] < p.score[c] || (p.score[i] == p.score[c] && p.spread[i] < p.spread[c])) p.chosen = (int)i;
            } else if (p.spread[i] < p.spread[c]) p.chosen = (int)i;
        }
        if (p.chosen < 0 && need_spare && p.made < MAX_RINGS)
        {
            const made r = as_made(make(p.made));
            if (r == made::removed) { p.removed = true; p.abort = true; }
            else if (r == made::ok)
            {
                p.chosen = (int)p.made;   // made after a quarantine: used unmeasured
                p.spread[p.made] = 1e30;
                ++p.made;
            }
        }
        if (p.chosen < 0) p.abort = true;
    }
    for (unsigned i = 0; i < p.made; ++i)
        p.release[i] = !p.quarantined[i] && (int)i != p.chosen;
    if (p.removed)   // nothing will run again on a removed device: free even quarantined ones
        for (unsigned i = 0; i < p.made; ++i) { p.release[i] = true; p.quarantined[i] = false; }
    return p;
}
} // namespace rgpolicy
} // namespace mgpu
