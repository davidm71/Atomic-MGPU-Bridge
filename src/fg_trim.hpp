// ---------------------------------------------------------------------------
// STATUS (LR130, 2026-12-01): EXPERIMENTAL and SUSPENDED pending measurement
// validation. The caller feeds note_stats() with SyncQPCTime as the screen time;
// hardware logs showed that is the scheduler's last clock sample (paired with
// SyncRefreshCount), not the time the frame appeared (PresentRefreshCount). The
// logic below is tested and kept; its input is not yet valid. docs/fp5/FP5_STATUS.md.
//
// fg_trim.hpp - FP5 (LR128, hardened LR129). Per-slot screen trim for the
// present thread's timetable (off the even frame clock). Portable; tested in
// tests/fg_trim_test.cpp.
//
// THE MEASUREMENT. PresentMon on Black Myth, 40 x 4, bridge vsync off,
// Independent Flip (2026-11-29, 27,000 frames): the gap ON SCREEN by slot was
// gen1 7.07, gen2 6.00, gen3 5.36, real 6.48 ms against 6.25. Two causes:
// the CPU timetable (gen1 6.59 / gen2 5.99 / gen3 6.17 / real 6.21 between
// Present calls), and the time from Present to the screen, which differs by
// slot - gen1 2.29, gen2 2.30, gen3 1.49, real 1.76 ms: gen1 and gen2 wait
// behind other work on the neural card. LR125-LR127 only touched the CPU side.
//
// THE FIX. Windows reports when a present reached the screen
// (IDXGISwapChain::GetFrameStatistics: PresentCount + SyncQPCTime, matched to
// GetLastPresentCount after each Present). For every matched frame:
//     R = screen time - (t0 + the slot's planned time)
// The frames are evenly spaced on screen when R is the same for every slot.
// Every update (once each slot has min_samples) each slot's offset moves by
// -gain * (median R of the slot - mean of the medians); then all offsets are
// shifted so the smallest is 0 (the group's first frame is shown at the
// hand-off and cannot move earlier) and each is capped. A slot's frame is then
// presented at t0 + planned + applied(slot). Moving a frame later moves its
// screen time later by about as much, so the loop settles where R is equal.
//
// THE COST. Frames are only delayed, never brought forward, so average latency
// rises by the mean offset (about 0.5 ms on the measurement above).
//
// LR129 HARDENING - what the offsets do when the measurement goes wrong:
//  - CAP AT USE. applied() caps every offset at min(cap_ms, cap_frac x the
//    CURRENT step) each time it is read, so a jump in base frame rate (a
//    shorter step, same multiplier) cannot leave a learned offset above the
//    new cap for even one frame. update() caps the stored value too.
//  - WATCHDOG. Every slot must get a usable report at least every loss_ms.
//    When any slot does not, the measurement is LOST: samples are dropped and
//    the offsets fall to zero at decay_ms_per_s (2 ms/s: from the cap to zero
//    in under a second), never held at a value nothing confirms any more.
//    When every slot reports again, calibration RESTARTS from fresh samples.
//  - DISJOINT. DXGI_ERROR_FRAME_STATISTICS_DISJOINT (Windows: the statistics
//    are not continuous with the last ones - a display mode change, another
//    output) is counted apart from "no report" and drops the samples and the
//    screen-gap continuity; "no report" only drops that one sample.
//  - DISCONTINUITIES. Samples taken under other timing are dropped: a hand-off
//    gap over gap_ms (pause, loading, the even-clock path in between - the
//    watchdog's clocks restart too: a pause is not a lost measurement), a step
//    that moved more than step_change from the samples' step, and a LATENCY
//    JUMP - jump_n usable reports in a row at least jump_ms from their slot's
//    running level (Independent Flip <-> Composed: every frame's time to the
//    screen moves by about a refresh). A recreated swap chain (reset_chain:
//    present counts start over) drops everything, offsets included.
//  None of this waits or blocks: it is bookkeeping on the present thread.
// ---------------------------------------------------------------------------
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mgpu
{
namespace fg_trim
{
constexpr unsigned MAX_SLOTS = 8;   // in-between frames + the real frame
constexpr unsigned RING = 32;       // recent presents kept for matching
constexpr unsigned SAMPLES = 64;    // per slot per update

struct params
{
    unsigned min_samples = 24;      // per slot before an update (~1 s at 160 fps)
    double gain = 0.5;              // share of the measured difference corrected per update
    double cap_ms = 2.0;            // no offset over this ...
    double cap_frac = 0.3;          // ... nor over this share of the current step
    double r_lo = -2.0;             // R outside [r_lo, r_hi] ms is not a frame of this group
    double r_hi = 30.0;
    double loss_ms = 1000.0;        // a slot without a usable report this long: measurement lost
    double decay_ms_per_s = 2.0;    // while lost, offsets fall toward zero this fast
    double gap_ms = 250.0;          // hand-offs further apart: timing discontinuity
    double step_change = 0.2;       // the step moved more than this share from the samples' step
    double jump_ms = 3.0;           // a usable report this far from its slot's running level ...
    unsigned jump_n = 8;            // ... this many in a row: the latency regime changed
};

// What GetFrameStatistics gave after a present.
enum class report { ok, none, disjoint };

struct state
{
    struct ent { uint32_t pc = 0; unsigned slot = 0; bool used = false; long long t0 = 0; double planned = 0.0; };
    ent ring[RING];
    unsigned rpos = 0;
    unsigned ng = 0;                          // in-between frames per group this state is for
    double r[MAX_SLOTS][SAMPLES] = {};
    unsigned rn[MAX_SLOTS] = {};
    double off[MAX_SLOTS] = {};               // ms added to each slot's planned time (stored, capped at update)
    double last_r[MAX_SLOTS] = {};            // the medians of the last update (for the log)
    double samp_step = 0.0;                   // the step the current samples were taken at (0: none yet)
    double last_t0 = -1.0;                    // ms, the last group's hand-off
    double last_valid[MAX_SLOTS] = {};        // ms, each slot's last usable report (-1: clock not started)
    double last_upd = -1.0;                   // ms, the last update() call
    double level[MAX_SLOTS] = {};             // running level of R per slot (latency-jump detector)
    bool level_ok[MAX_SLOTS] = {};
    unsigned jump_run = 0;                    // consecutive outliers across all slots
    unsigned slot_jump_run[MAX_SLOTS] = {};  // consecutive outliers within each slot
    int slot_jump_sign[MAX_SLOTS] = {};
    bool lost = false;                        // the watchdog has the measurement as lost
    // Report window (cleared by clear_counts).
    double gsum[MAX_SLOTS] = {};
    unsigned long long gn[MAX_SLOTS] = {};
    unsigned long long presents = 0, matched = 0, nostat = 0, disjoint = 0, stale = 0, range = 0, updates = 0;
    unsigned long long disc_gap = 0, disc_step = 0, disc_jump = 0, chains = 0, lost_events = 0, restarts = 0;
    unsigned long long spikes = 0;            // LR137: reports far from their slot's level, ignored (not in medians)
    uint32_t prev_pc = 0;
    long long prev_sync = 0;

    state() { for (unsigned i = 0; i < MAX_SLOTS; ++i) last_valid[i] = -1.0; }

    void reset(unsigned groups_ng)
    {
        *this = state{};
        ng = groups_ng;
    }
    void clear_counts()
    {
        for (unsigned i = 0; i < MAX_SLOTS; ++i) { gsum[i] = 0.0; gn[i] = 0; }
        presents = matched = nostat = disjoint = stale = range = updates = 0;
        disc_gap = disc_step = disc_jump = chains = lost_events = restarts = 0;
        spikes = 0;
    }
    // Invalidate pending matches as well as samples: reports from the old
    // calibration epoch must never seed the next one. Offsets/watchdog clocks stay.
    void drop_samples()
    {
        for (unsigned i = 0; i < RING; ++i) ring[i] = ent{};
        rpos = 0;
        for (unsigned i = 0; i < MAX_SLOTS; ++i) { rn[i] = 0; level_ok[i] = false; slot_jump_run[i] = 0; slot_jump_sign[i] = 0; }
        samp_step = 0.0;
        jump_run = 0;
        prev_pc = 0; prev_sync = 0;
    }
    // A new swap chain: its present counts start over - nothing measured on the
    // old one applies. Back to no offsets, as at the start.
    void reset_chain()
    {
        drop_samples();
        for (unsigned i = 0; i < MAX_SLOTS; ++i) { off[i] = 0.0; last_valid[i] = -1.0; last_r[i] = 0.0; }
        lost = false;
        last_upd = -1.0;
        ++chains;
    }

    static double cap_for(double step_ms, const params &p)
    {
        double c = p.cap_frac * step_ms;
        if (!(c > 0.0)) return 0.0;   // also NaN
        return c > p.cap_ms ? p.cap_ms : c;
    }
    // The offset as stored (diagnostics, tests).
    double offset(unsigned slot) const { return (slot <= ng && slot < MAX_SLOTS) ? off[slot] : 0.0; }
    // The offset to USE now: capped at the current step's cap every time.
    double applied(unsigned slot, double step_ms, const params &p) const
    {
        const double o = offset(slot);
        const double c = cap_for(step_ms, p);
        return o > c ? c : (o > 0.0 ? o : 0.0);
    }
    double screen_gap(unsigned slot) const { return (slot < MAX_SLOTS && gn[slot]) ? gsum[slot] / (double)gn[slot] : 0.0; }

    // At each group's start (FGScreenTrim on): its in-between frames, step and
    // hand-off time in ms. Drops samples taken under other timing.
    void begin_group(unsigned groups_ng, double step_ms, double t0_ms, const params &p)
    {
        if (groups_ng != ng) { reset(groups_ng); last_t0 = t0_ms; samp_step = step_ms; return; }
        if (last_t0 >= 0.0 && t0_ms - last_t0 > p.gap_ms)
        {
            // A pause is not a loss: the watchdog's clocks start again with this group.
            drop_samples();
            for (unsigned i = 0; i < MAX_SLOTS; ++i) last_valid[i] = -1.0;
            last_upd = -1.0;
            ++disc_gap;
        }
        if (samp_step > 0.0 && std::fabs(step_ms - samp_step) > p.step_change * samp_step) { drop_samples(); ++disc_step; }
        // Keep the epoch step even between updates, so a change cannot hide
        // in an empty sample window.
        if (!(samp_step > 0.0)) samp_step = step_ms;
        last_t0 = t0_ms;
    }

    // A present of slot `slot` (0..ng-1 in-between frames, ng the real frame),
    // its swap-chain present count, the group's hand-off t0 (QPC) and the
    // slot's planned time in ms after t0 (without the offset).
    void note_present(uint32_t pc, unsigned slot, long long t0, double planned)
    {
        if (pc == 0u || slot >= MAX_SLOTS) return;
        ent &e = ring[rpos % RING];
        e.pc = pc; e.slot = slot; e.used = false; e.t0 = t0; e.planned = planned;
        ++rpos;
        ++presents;
    }

    // What Windows reported after a present: kind, the present count of the
    // last frame on screen, its QPC time; qpc_per_ms = QPC frequency / 1000;
    // now_ms = the present thread's clock in ms (the watchdog's).
    void note_stats(report kind, uint32_t st_pc, long long sync, double qpc_per_ms, const params &p, double now_ms)
    {
        if (kind == report::disjoint) { ++disjoint; drop_samples(); return; }
        if (kind != report::ok || st_pc == 0u || sync == 0 || !(qpc_per_ms > 0.0)) { ++nostat; return; }
        ent *e = nullptr;
        for (unsigned i = 0; i < RING; ++i)
            if (ring[i].pc == st_pc) { e = &ring[i]; break; }
        if (e == nullptr) { ++stale; return; }   // older than the ring, or a frame not of a group
        if (e->used) return;                     // the same frame as the last report
        e->used = true;
        ++matched;
        if (prev_pc != 0u && st_pc == prev_pc + 1u && sync > prev_sync)
        {
            const double gap = (double)(sync - prev_sync) / qpc_per_ms;
            if (gap < 100.0) { gsum[e->slot] += gap; ++gn[e->slot]; }
        }
        prev_pc = st_pc; prev_sync = sync;
        const double rr = (double)(sync - e->t0) / qpc_per_ms - e->planned;
        take(e->slot, rr, p, now_ms);
    }

    // LR137 (FP6): a sample measured some other way - R in ms for slot `slot`
    // (0..ng-1 in-between frames, ng the real frame), e.g. from GPU timestamps.
    // Everything after the match in note_stats applies: range, watchdog liveness,
    // spike / jump rejection, the medians.
    void note_sample(unsigned slot, double rr, const params &p, double now_ms)
    {
        if (slot >= MAX_SLOTS || slot > ng || !(rr == rr)) return;
        ++matched;
        take(slot, rr, p, now_ms);
    }

private:
    void take(unsigned k, double rr, const params &p, double now_ms)
    {
        if (!(rr >= p.r_lo && rr <= p.r_hi)) { ++range; return; }
        last_valid[k] = now_ms;
        // While lost, accept fresh liveness reports, not calibration samples.
        if (lost) return;
        // Freeze the reference for a candidate jump. Otherwise the EMA follows
        // a borderline step and can hide it before jump_n is reached. Track
        // per-slot runs too: normal reports from other slots must not mask a
        // persistent change in just one slot. Suspect samples never enter medians.
        const double delta = rr - level[k];
        if (level_ok[k] && std::fabs(delta) >= p.jump_ms)
        {
            const int sign = delta > 0.0 ? 1 : -1;
            if (slot_jump_sign[k] != sign) slot_jump_run[k] = 0;
            slot_jump_sign[k] = sign;
            ++slot_jump_run[k];
            ++jump_run;
            ++spikes;
            if (jump_run >= p.jump_n || slot_jump_run[k] >= p.jump_n)
            {
                ++disc_jump;
                drop_samples();   // discard the triggering report and all pending old matches
            }
            return;
        }
        jump_run = 0;
        slot_jump_run[k] = 0;
        slot_jump_sign[k] = 0;
        level[k] = level_ok[k] ? level[k] + 0.1 * delta : rr;
        level_ok[k] = true;
        if (rn[k] < SAMPLES) r[k][rn[k]++] = rr;
    }

public:

    // After each group's real frame. groups_ng: in-between frames of this
    // group; step_ms: its step; apply: move the offsets (FGScreenTrim=2) or only
    // measure (1); now_ms as in note_stats. Returns true when the offsets were
    // updated from new medians.
    bool update(unsigned groups_ng, double step_ms, const params &p, bool apply, double now_ms)
    {
        if (groups_ng != ng || groups_ng + 1u > MAX_SLOTS) { reset(groups_ng); return false; }
        const unsigned n = ng + 1u;
        const double dt = last_upd >= 0.0 && now_ms > last_upd ? now_ms - last_upd : 0.0;
        last_upd = now_ms;
        // Watchdog.
        bool gone = false;
        for (unsigned i = 0; i < n; ++i)
        {
            if (last_valid[i] < 0.0) last_valid[i] = now_ms;   // the clock starts with the first group
            if (now_ms - last_valid[i] > p.loss_ms) gone = true;
        }
        if (gone)
        {
            // Clear pending matches on entry, not on every lost group.
            // Reports often arrive a group late; repeated clearing would
            // prevent the watchdog ever observing every slot again.
            if (!lost) { lost = true; ++lost_events; drop_samples(); }
            const double d = p.decay_ms_per_s * dt / 1000.0;
            for (unsigned i = 0; i < MAX_SLOTS; ++i) off[i] = off[i] > d ? off[i] - d : 0.0;
            return false;
        }
        if (lost)   // every slot reports again: calibrate afresh from here
        {
            lost = false;
            ++restarts;
            drop_samples();
            return false;
        }
        for (unsigned i = 0; i < n; ++i)
            if (rn[i] < p.min_samples || slot_jump_run[i] != 0u) return false;
        double med[MAX_SLOTS] = {}, mean = 0.0;
        for (unsigned i = 0; i < n; ++i)
        {
            double *a = r[i];
            const unsigned m = rn[i];
            std::nth_element(a, a + m / 2u, a + m);
            med[i] = a[m / 2u];
            if ((m % 2u) == 0u) med[i] = 0.5 * (med[i] + *std::max_element(a, a + m / 2u));
            mean += med[i];
            last_r[i] = med[i];
            rn[i] = 0;
        }
        mean /= (double)n;
        ++updates;
        if (!apply) { for (unsigned i = 0; i < MAX_SLOTS; ++i) off[i] = 0.0; return true; }
        double lo = 1e9;
        for (unsigned i = 0; i < n; ++i) { off[i] -= p.gain * (med[i] - mean); lo = std::min(lo, off[i]); }
        const double cap = cap_for(step_ms, p);
        for (unsigned i = 0; i < n; ++i)
        {
            off[i] -= lo;
            if (off[i] > cap) off[i] = cap;
            if (!(off[i] > 0.0)) off[i] = 0.0;
        }
        return true;
    }
};
}  // namespace fg_trim
}  // namespace mgpu
