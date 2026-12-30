// gpu_safety.hpp - SF1. The decisions behind the bridge's GPU error paths,
// kept free of D3D12 so tests/gpu_safety_test.cpp can drive them.
//
// Three rules, one principle ("never free or reuse what the GPU may still
// touch; when that cannot be established, keep it"):
//   1. A submission gated on a queue Wait is NOT made when the Wait failed:
//      the frame is dropped (counted) instead of running unordered.
//   2. A fence Signal that failed leaves the list's completion unknowable:
//      its allocator must not be reset - the stream holds.
//   3. Teardown frees GPU objects only when completion was observed or the
//      device is gone (a removed device runs nothing). Otherwise they are
//      kept (leaked) on purpose - recoverable, unlike freeing under the GPU.
//      An event handle registered with SetEventOnCompletion is closed only
//      under the same condition: the driver may still set it later, and a
//      closed handle value can be reused by something else.
#pragma once

namespace mgpu
{
namespace gpusafe
{
// HRESULT as a 32-bit int so the header needs no Windows headers (long is 64-bit on
// Linux, where the tests run; HRESULT is 32-bit everywhere).
inline bool hr_failed(int hr) { return hr < 0; }

// Rule 1.
enum class submit { go, drop_frame };
inline submit gated_submit(int wait_hr) { return hr_failed(wait_hr) ? submit::drop_frame : submit::go; }

// Rule 2. After a per-frame Signal: go on, or hold until the fence passes
// (it never will on a failed Signal unless something else signals past it).
enum class after_signal { go, hold };
inline after_signal on_signal(int signal_hr) { return hr_failed(signal_hr) ? after_signal::hold : after_signal::go; }

// Rule 3.
enum class teardown { free_all, keep_all };
inline teardown verdict(bool drained, bool device_removed)
{
    return (drained || device_removed) ? teardown::free_all : teardown::keep_all;
}
inline bool may_close_event(bool signalled, bool device_removed) { return signalled || device_removed; }

// Bounded drain with one extension: the first wait, then `ext_ms` more unless
// it already finished or the device is gone (then waiting is pointless).
inline unsigned extension_ms(bool first_ok, bool device_removed, unsigned ext_ms)
{
    return (first_ok || device_removed) ? 0u : ext_ms;
}

// ---- SF2: READING A FENCE AT TEARDOWN ----
// A removed device's fences read UINT64_MAX - which is >= any target, so a
// plain "completed >= target" calls removal "finished". Removal is checked
// FIRST: the free/keep answer is the same, but the log must say which.
enum class fence_read { reached, removed, pending };
constexpr unsigned long long FENCE_REMOVED_VALUE = ~0ull;   // UINT64_MAX
inline fence_read fence_now(unsigned long long completed, unsigned long long target, bool device_removed)
{
    if (device_removed || completed == FENCE_REMOVED_VALUE) return fence_read::removed;
    return completed >= target ? fence_read::reached : fence_read::pending;
}

// ---- LR253 (FW7): AN EVENT IS A HINT, THE FENCE VALUE IS THE ANSWER ----
// A wait that timed out leaves its registration behind: when that value is reached later, the driver sets
// the (auto-reset) event with nobody waiting, and the NEXT wait returns at once - its own registration then
// sets the event for the one after it, so every wait from there on ends a frame early. So after each wake
// the value is read. An early wake uses up what is left of the same deadline; a normal one costs one read.
enum class wake { signalled, timed_out, failed, stopped, other };   // stopped: released while we waited; other: another handle of the wait
enum class waited { done, timed_out, failed, other };
template <class Now, class Wait, class Read>
waited verified_wait(unsigned long long value, unsigned timeout_ms, Now now_ms, Wait wait, Read completed)
{
    const unsigned long long t0 = now_ms();
    unsigned left = timeout_ms;
    for (;;)
    {
        const wake w = wait(left);
        if (w == wake::stopped) return waited::failed;   // the fence may be gone: not read
        const unsigned long long c = completed();
        if (c == FENCE_REMOVED_VALUE) return waited::failed;
        if (c >= value) return waited::done;             // also when it got there as the time ran out
        if (w == wake::other) return waited::other;
        if (w == wake::timed_out) return waited::timed_out;
        if (w == wake::failed) return waited::failed;
        const unsigned long long gone = now_ms() - t0;
        if (gone >= timeout_ms) return waited::timed_out;
        left = timeout_ms - (unsigned)gone;
    }
}

// One deadline over several waits: what is left of `total_ms` after `gone_ms`.
inline unsigned left_ms(unsigned total_ms, unsigned long long gone_ms)
{
    return gone_ms >= total_ms ? 0u : total_ms - (unsigned)gone_ms;
}

// A wait of `want_ms` that must also end with the shared deadline.
inline unsigned capped_ms(double want_ms, unsigned left)
{
    if (!(want_ms > 0.0)) return 0u;
    return want_ms >= (double)left ? left : (unsigned)want_ms;
}

// ---- LR255 (SE1): WHEN THE NEURAL CARD CANNOT GO ON ----
// Its lists reuse one allocator, so nothing is recorded while the last one may still run. After a wait that ran out
// that is a pause: the fence can still get there. A Signal that FAILED never will - the stream has to stop, or it
// waits for good behind a picture that stands still. The same after `limit_ms` without an end.
enum class carry { go, hold, stop };
struct hold_watch
{
    unsigned long long since = 0; bool holding = false;
    carry look(bool signal_failed, fence_read last_list, unsigned long long now_ms, unsigned long long limit_ms)
    {
        if (signal_failed) return carry::stop;
        if (last_list != fence_read::pending) { holding = false; return carry::go; }   // removed: the present's own failure ends the bridge
        if (!holding) { holding = true; since = now_ms; }
        return now_ms - since >= limit_ms ? carry::stop : carry::hold;
    }
};

// ---- LR254 (RB1): REBUILDING A FEATURE WHILE THE GAME RUNS ----
// Its objects go only when all three queues were SEEN to finish. Never waited for: the copy ahead may be held on
// the GPU until the game hands over its next frame, and the game cannot while the wait keeps the stream lock.
// Instead nothing more is copied ahead and each poll looks again; the old feature runs on meanwhile.
enum class rebuild { go, later, give_up, removed };
struct rebuild_gate
{
    bool holding = false;          // nothing is copied ahead while this is set
    unsigned long long since = 0;
    rebuild look(fence_read neural, fence_read copy, fence_read hud, unsigned long long now_ms, unsigned long long limit_ms)
    {
        if (neural == fence_read::removed || copy == fence_read::removed || hud == fence_read::removed)
        { holding = false; return rebuild::removed; }
        if (neural == fence_read::reached && copy == fence_read::reached && hud == fence_read::reached)
        { holding = false; return rebuild::go; }
        if (!holding) { holding = true; since = now_ms; return rebuild::later; }
        if (now_ms - since < limit_ms) return rebuild::later;
        holding = false;
        return rebuild::give_up;
    }
};

// ---- LR254 (RB2): A FEATURE WHOSE FIRST LIST FAILED ----
// Never submitted: the GPU knows nothing of it, it may go now. Submitted, but the Signal or the wait failed: the
// list may still run and uses the feature, so it is kept for the teardown, which drains the queue first (rule 3).
enum class first_list { finished, never_sent, unknown };
inline first_list first_list_end(bool sent, bool signalled, bool seen_done)
{
    if (!sent) return first_list::never_sent;
    return signalled && seen_done ? first_list::finished : first_list::unknown;
}
inline bool may_release_now(first_list e) { return e != first_list::unknown; }

// ---- SF2: GPU 0 TEARDOWN AND RESOURCE OWNERSHIP ----
// What teardown learnt about one queue.
struct queue_state
{
    bool waited;    // a bounded wait was made (false: no wait - already done, or the drain is off)
    bool drained;   // its completion was OBSERVED
    bool removed;   // its device is gone
};
inline bool proven(const queue_state &q) { return q.drained || q.removed; }

// GPU 0's game-queue wait: 2 s, or none when it already passed or the drain
// is off (DrainGpu0=0 skips the WAIT, never the check).
inline unsigned g0_wait_ms(bool drain_enabled, bool done_now)
{
    return (!drain_enabled || done_now) ? 0u : 2000u;
}

// A timeout never changes the setting (R275 used to write DrainGpu0=0, after
// which every launch freed with no check).
inline bool next_drain_enabled(bool current, bool /*timed_out*/) { return current; }

// The shared fence's value is evidence of GPU 0's completion only if it was
// read BEFORE the add-on advanced that same fence from the CPU (R28-B).
inline bool fence_is_evidence(bool cpu_advanced_before_read) { return !cpu_advanced_before_read; }

// Who may touch what, and so what each resource waits for:
//   GPU 0 transfer buffer (gxfer), its heap, the shared fence - the GAME's
//     queue (producer copies) and GPU 0's staging copy queue (writes gxfer).
//   GPU 0 staging buffer (gstage) and staging queue objects - the staging
//     copy queue (reads gstage), the game's queue (writes it).
//   GPU 1 transfer view (nxfer), heap view, textures, NGX features - GPU 1's
//     copy queue and NR queue.
enum class group { g0_transfer, g0_staging, g1_all };
inline bool may_free(group g, const queue_state &game_q, const queue_state &stage_q,
                     const queue_state &g1_copy, const queue_state &g1_nr)
{
    switch (g)
    {
    case group::g0_transfer: return proven(game_q) && proven(stage_q);
    case group::g0_staging:  return proven(game_q) && proven(stage_q);
    case group::g1_all:      return proven(g1_copy) && proven(g1_nr);
    }
    return false;
}

// LR162-audit1: the submitted frame is tracked even when its completion
// Signal fails. The highest attempted frame also bounds the shutdown arrival
// gate and the fresh trailing fence value.
inline unsigned long long highest_submitted(unsigned long long previous, unsigned long long frame)
{
    return previous > frame ? previous : frame;
}
inline unsigned long long trailing_copy_target(unsigned long long signalled, unsigned long long issued)
{
    const auto high = highest_submitted(signalled, issued);
    // Never use the device-removed sentinel as a real completion target.
    return high >= FENCE_REMOVED_VALUE - 1 ? 0 : high + 1;
}
// Only a queue Wait actually enqueued can leave a speculative arrival gate
// behind. Never advance that gate from the CPU while GPU0's writes are not
// proven finished; in that case teardown must retain the blocked queue.
inline bool may_release_arrival_gate(const queue_state &producer)
{
    return proven(producer);
}
// A staged producer writes only its private staging buffer. When every
// submitted staging DMA has completed and no staging submission is unknown,
// an abandoned early game-list write cannot modify the shared transfer buffer.
// This permits cancellation of the consumer's speculative arrival gate at
// terminal teardown only; it does NOT establish game-list completion or
// authorize freeing any producer resources.
inline bool staged_gate_cancellable(const queue_state &arrival,bool staged,
    bool unobservable,unsigned long long staged_through,unsigned long long signalled){
    return staged && !unobservable && staged_through==signalled && arrival.drained && !arrival.removed;
}
// A completed arrival fence covers recorded producer work only through the
// last value actually signalled. Early HUD/MVec recording may precede a seal.
// Failed staging/arrival signals invalidate the normal completion proof.
inline queue_state producer_coverage(queue_state q, unsigned long long recorded,
                                     unsigned long long signalled, bool unobservable)
{
    if (!q.removed && (unobservable || recorded > signalled)) q.drained = false;
    return q;
}

// A fake fence + queue for the tests and for reasoning: work completes at
// `done_at` (ms from the start of the wait), or never (UINT_MAX-ish).
struct sim_fence
{
    unsigned long long completed = 0;
    unsigned long long target = 0;     // the value the work signals when done
    unsigned done_at_ms = 0;           // when it gets there
    bool removed = false;              // device removed: completed reads ~0ull
};

// What a bounded wait of `ms` (starting at t0_ms) observes.
inline bool sim_wait(sim_fence &f, unsigned long long value, unsigned t0_ms, unsigned ms)
{
    if (f.removed) { f.completed = ~0ull; return true; }   // a removed device "completes" everything
    if (f.completed >= value) return true;
    if (f.done_at_ms <= t0_ms + ms && f.target >= value) { f.completed = f.target; return true; }
    return false;
}

// The full teardown drain as the bridge runs it: first wait, optional
// extension, removal check, verdict. `close_ok` reports whether the event used
// may be closed.
struct drain_result { teardown what; bool close_ok; unsigned waited_ms; };
inline drain_result sim_drain(sim_fence &f, unsigned long long value, unsigned first_ms, unsigned ext_ms)
{
    bool ok = sim_wait(f, value, 0u, first_ms);
    unsigned waited = ok ? 0u : first_ms;
    const unsigned ext = extension_ms(ok, f.removed, ext_ms);
    if (ext != 0u)
    {
        ok = sim_wait(f, value, first_ms, ext);
        waited += ok ? 0u : ext;
    }
    const bool removed = f.removed;
    return { verdict(ok, removed), may_close_event(ok, removed), waited };
}
}
}
