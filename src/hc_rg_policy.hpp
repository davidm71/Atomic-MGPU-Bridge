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
        const bool even = m.spread <= pct;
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
