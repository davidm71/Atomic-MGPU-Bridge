// SF1 regression checks: failed queue waits, failed signals, shutdown
// timeouts and device removal, as decided by src/gpu_safety.hpp.
// Build: g++ -std=c++17 -I src tests/gpu_safety_test.cpp
#include "gpu_safety.hpp"
#include <cstdio>
#include <initializer_list>
#include <limits>

using namespace mgpu::gpusafe;

static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main()
{
    const int S_OK_ = 0, E_FAIL_ = (int)0x80004005u, DEV_REMOVED = (int)0x887A0005u, DEV_HUNG = (int)0x887A0006u;

    // ---- failed queue waits: the gated list is not submitted
    CHECK(gated_submit(S_OK_) == submit::go);
    CHECK(gated_submit(1) == submit::go);                 // S_FALSE is success
    CHECK(gated_submit(E_FAIL_) == submit::drop_frame);
    CHECK(gated_submit(DEV_REMOVED) == submit::drop_frame);
    CHECK(gated_submit(DEV_HUNG) == submit::drop_frame);

    // ---- failed signals: hold, never reset the allocator blind
    CHECK(on_signal(S_OK_) == after_signal::go);
    CHECK(on_signal(E_FAIL_) == after_signal::hold);
    CHECK(on_signal(DEV_REMOVED) == after_signal::hold);

    // ---- verdict table
    CHECK(verdict(true,  false) == teardown::free_all);
    CHECK(verdict(true,  true)  == teardown::free_all);
    CHECK(verdict(false, true)  == teardown::free_all);   // removed: nothing runs any more
    CHECK(verdict(false, false) == teardown::keep_all);   // the unsafe case: keep
    CHECK(may_close_event(true, false));
    CHECK(may_close_event(false, true));
    CHECK(!may_close_event(false, false));

    // ---- extension
    CHECK(extension_ms(true, false, 8000) == 0u);
    CHECK(extension_ms(false, true, 8000) == 0u);
    CHECK(extension_ms(false, false, 8000) == 8000u);

    // ---- shutdown: work already done -> free, no wait
    {
        sim_fence f; f.completed = 10; f.target = 10;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::free_all); CHECK(r.close_ok); CHECK(r.waited_ms == 0u);
    }
    // ---- shutdown: finishes inside the first wait
    {
        sim_fence f; f.completed = 9; f.target = 10; f.done_at_ms = 30;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::free_all); CHECK(r.close_ok);
    }
    // ---- shutdown: slow, finishes inside the extension (was: freed under the GPU at 5 s)
    {
        sim_fence f; f.completed = 9; f.target = 10; f.done_at_ms = 7000;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::free_all); CHECK(r.close_ok); CHECK(r.waited_ms == 5000u);
    }
    // ---- shutdown timeout: never finishes, device alive -> KEEP, event not closed
    {
        sim_fence f; f.completed = 9; f.target = 10; f.done_at_ms = 0xFFFFFFFFu;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::keep_all); CHECK(!r.close_ok); CHECK(r.waited_ms == 13000u);
    }
    // ---- work signals a LOWER value than asked (failed per-frame signal) -> keep
    {
        sim_fence f; f.completed = 8; f.target = 9; f.done_at_ms = 10;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::keep_all); CHECK(!r.close_ok);
    }
    // ---- device removal: no extension, free, event may close
    {
        sim_fence f; f.completed = 9; f.target = 10; f.done_at_ms = 0xFFFFFFFFu; f.removed = true;
        const drain_result r = sim_drain(f, 10, 5000, 8000);
        CHECK(r.what == teardown::free_all); CHECK(r.close_ok); CHECK(r.waited_ms == 0u);
        CHECK(f.completed == ~0ull);
    }

    // ======================= SF2 =======================
    const queue_state DONE{ false, true, false }, WAITED_DONE{ true, true, false },
                      TIMED_OUT{ true, false, false }, NOT_WAITED{ false, false, false },
                      REMOVED{ true, false, true };

    // LR164: staged-only speculative gate cancellation is NOT producer release.
    CHECK(staged_gate_cancellable(DONE,true,false,6019,6019));
    CHECK(!staged_gate_cancellable(DONE,false,false,6019,6019));
    CHECK(!staged_gate_cancellable(DONE,true,true,6019,6019));
    CHECK(!staged_gate_cancellable(DONE,true,false,6020,6019));
    CHECK(!staged_gate_cancellable(TIMED_OUT,true,false,6019,6019));
    CHECK(!staged_gate_cancellable(REMOVED,true,false,6019,6019));
    CHECK(!proven(producer_coverage(DONE,6020,6019,false)));

    // ---- repeated shutdown timeouts: the drain stays on, every launch waits (bounded) and keeps
    {
        bool drain = true;
        for (int launch = 0; launch < 5; ++launch)
        {
            sim_fence f; f.completed = 9; f.target = 10; f.done_at_ms = 0xFFFFFFFFu;   // the game's queue never finishes
            const unsigned w = g0_wait_ms(drain, f.completed >= 10);
            CHECK(w == 2000u);                                             // bounded, every time
            const drain_result r = sim_drain(f, 10, w, 0);
            CHECK(r.what == teardown::keep_all); CHECK(!r.close_ok);
            drain = next_drain_enabled(drain, true);
            CHECK(drain);                                                  // never switched off by a timeout
        }
    }
    // ---- disabled drain (DrainGpu0=0): no wait - but never a blind free
    CHECK(g0_wait_ms(false, false) == 0u);
    CHECK(g0_wait_ms(false, true) == 0u);
    CHECK(g0_wait_ms(true, true) == 0u);
    CHECK(g0_wait_ms(true, false) == 2000u);
    CHECK(!proven(NOT_WAITED));                                            // off + not done -> keep
    CHECK(!may_free(group::g0_transfer, NOT_WAITED, DONE, DONE, DONE));
    CHECK(may_free(group::g0_transfer, DONE, DONE, DONE, DONE));           // off + already done -> free
    CHECK(!next_drain_enabled(false, true));                               // and a setting of 0 stays 0
    // ---- failed fence signalling: a trailing Signal that failed proves nothing
    {
        const queue_state sig_failed{ false, false, false };
        CHECK(!proven(sig_failed));
        CHECK(!may_free(group::g1_all, DONE, DONE, sig_failed, DONE));
        CHECK(!may_free(group::g1_all, DONE, DONE, DONE, sig_failed));
        const queue_state sig_failed_removed{ false, false, true };
        CHECK(proven(sig_failed_removed));                                 // unless the device is gone
        CHECK(on_signal(DEV_REMOVED) == after_signal::hold);
    }
    // ---- the shared fence: a value read AFTER the CPU-side advance is not evidence
    {
        CHECK(fence_is_evidence(false));
        CHECK(!fence_is_evidence(true));
        sim_fence f; f.completed = 7; f.target = 7; f.done_at_ms = 0xFFFFFFFFu;   // game's queue stuck at 7
        const bool before = sim_wait(f, 9, 0, 0);       // read first (SF2 order): not reached
        f.completed = 12;                               // then the CPU advances the shared fence (R28-B)
        const bool after = sim_wait(f, 9, 0, 0);        // a late read would say "reached"
        CHECK(!before); CHECK(after);
        CHECK(!(after && fence_is_evidence(true)));     // ... and must not be believed
    }
    // ---- shared-resource lifetime: each group waits for every queue that may touch it
    CHECK(!may_free(group::g0_transfer, TIMED_OUT, DONE, DONE, DONE));     // game queue still writing gxfer
    CHECK(!may_free(group::g0_transfer, DONE, TIMED_OUT, DONE, DONE));     // staging queue still writing gxfer
    CHECK(!may_free(group::g0_staging, TIMED_OUT, WAITED_DONE, DONE, DONE)); // game queue still writing gstage
    CHECK(may_free(group::g0_staging, WAITED_DONE, WAITED_DONE, TIMED_OUT, TIMED_OUT)); // GPU 1 is not its owner
    CHECK(may_free(group::g1_all, TIMED_OUT, TIMED_OUT, WAITED_DONE, DONE));             // nor GPU 0 of GPU 1's
    CHECK(!may_free(group::g1_all, DONE, DONE, WAITED_DONE, TIMED_OUT));
    CHECK(may_free(group::g0_transfer, REMOVED, REMOVED, DONE, DONE));     // removed GPU 0 runs nothing
    CHECK(may_free(group::g1_all, DONE, DONE, REMOVED, REMOVED));

    // ---- removal is read BEFORE completion (a removed device's fence reads UINT64_MAX)
    CHECK(fence_now(~0ull, 10, false) == fence_read::removed);   // sentinel, even with the device call saying OK
    CHECK(fence_now(~0ull, ~0ull, false) == fence_read::removed);
    CHECK(fence_now(12, 10, true) == fence_read::removed);       // device says removed: not "finished"
    CHECK(fence_now(10, 10, false) == fence_read::reached);
    CHECK(fence_now(9, 10, false) == fence_read::pending);
    CHECK(fence_now(0, 0, false) == fence_read::reached);
    // the verdict still frees in both cases - only the label differs
    CHECK(may_free(group::g0_transfer, queue_state{ false, false, true }, DONE, DONE, DONE));

    // LR162-audit1: a successful old fence never proves newly recorded work.
    CHECK(proven(producer_coverage(DONE, 6, 6, false)));
    CHECK(!proven(producer_coverage(DONE, 7, 6, false)));
    CHECK(!proven(producer_coverage(DONE, 1, 0, false)));
    CHECK(!proven(producer_coverage(DONE, 6, 6, true)));
    CHECK(!proven(producer_coverage(TIMED_OUT, 6, 6, false)));
    CHECK(proven(producer_coverage(REMOVED, 7, 6, true)));
    CHECK(may_release_arrival_gate(producer_coverage(DONE, 6, 6, false)));
    CHECK(!may_release_arrival_gate(producer_coverage(DONE, 7, 6, false)));
    CHECK(!may_release_arrival_gate(producer_coverage(DONE, 6, 6, true)));
    CHECK(may_release_arrival_gate(REMOVED));
    // Failed speculative copy Signal: keep the actual enqueued frame high-water.
    CHECK(highest_submitted(12, 13) == 13);
    CHECK(highest_submitted(13, 12) == 13);
    CHECK(trailing_copy_target(12, 13) == 14);
    CHECK(trailing_copy_target(13, 12) == 14);
    CHECK(trailing_copy_target(0, 0) == 1);
    CHECK(trailing_copy_target(~0ull-1, 0) == 0);
    CHECK(trailing_copy_target(~0ull, 0) == 0);
    // A completed old value must not satisfy the fresh trailing drain.
    { sim_fence f; f.completed=12; f.target=14; f.done_at_ms=15;
      CHECK(sim_drain(f, trailing_copy_target(12,13), 10, 10).what == teardown::free_all); }
    { sim_fence f; f.completed=13; f.target=13; f.done_at_ms=0;
      CHECK(sim_drain(f, trailing_copy_target(12,13), 10, 10).what == teardown::keep_all); }

    // LR253 (FW7): one event for every wait, as the bridge has it. Work n takes work_ms[n] and signals n.
    // Frame 3 takes longer than the wait: its registration stays and sets the event later.
    for (int verified = 0; verified < 2; ++verified) for (int removed_at = 0; removed_at < 2; ++removed_at)
    {
        unsigned long long now = 0, fence = 0, done_at[40] = {}; bool regs[40] = {}, event = false; int reads = 0, waits = 0;
        auto advance = [&](unsigned long long t) {
            now = t;
            for (unsigned n = 1; n < 40; ++n)
                if (done_at[n] != 0 && done_at[n] <= now && fence < n) { fence = n; }
            for (unsigned n = 1; n < 40; ++n) if (regs[n] && fence >= n) { regs[n] = false; event = true; }
        };
        auto wait = [&](unsigned ms) {   // an auto-reset event
            ++waits;
            const unsigned long long end = now + ms;
            for (;;) { advance(now); if (event) { event = false; return wake::signalled; } if (now >= end) return wake::timed_out; ++now; }
        };
        auto read = [&] { ++reads; return fence; };
        int early = 0, good = 0, late = 0;
        for (unsigned n = 1; n < 30; ++n)
        {
            if (fence + 1 < n) advance(done_at[n - 1]);            // REV6: nothing is submitted before the last list has finished
            advance(now + 3);                                      // CPU work between two frames: the late one finishes here
            done_at[n] = now + (n == 3 ? 120u : 8u);
            regs[n] = true;                                        // SetEventOnCompletion
            const unsigned long long t0 = now; const int r0 = reads, w0 = waits;
            waited r = waited::done;
            if (verified) r = verified_wait(n, 50, [&] { return now; }, wait, read);
            else { const wake w = wait(50); r = w == wake::signalled ? waited::done : waited::timed_out; }
            CHECK(now - t0 <= 50);                                 // never past the first deadline
            if (r == waited::done) { if (fence >= n) ++good; else ++early; } else ++late;
            if (verified && n != 3 && n != 4) { CHECK(waits - w0 == 1); CHECK(reads - r0 == 1); }   // a normal wait: one wait, one read
        }
        CHECK(late == 1);
        if (verified) { CHECK(early == 0); CHECK(good == 28); }
        else CHECK(early >= 25);                                   // LR252: after ONE timeout every wait ends a frame early
        (void)removed_at;
    }
    {   // the ways out
        unsigned long long t = 0, v = 0; auto clk = [&] { return t; }; auto rd = [&] { return v; };
        int k = 0;
        CHECK(verified_wait(5, 100, clk, [&](unsigned left) { CHECK(left <= 100u); t += 30; return wake::signalled; }, rd) == waited::timed_out);
        CHECK(t == 120);                                           // woken early again and again: the first deadline still ends it
        t = 0; v = 5; CHECK(verified_wait(5, 100, clk, [&](unsigned) { t += 100; return wake::timed_out; }, rd) == waited::done);    // just in time
        v = 4; CHECK(verified_wait(5, 100, clk, [&](unsigned) { return wake::other; }, rd) == waited::other);
        CHECK(verified_wait(5, 100, clk, [&](unsigned) { return wake::failed; }, rd) == waited::failed);
        v = ~0ull; CHECK(verified_wait(5, 100, clk, [&](unsigned) { ++k; return wake::signalled; }, rd) == waited::failed); CHECK(k == 1);   // removed, not reached
        CHECK(verified_wait(5, 100, clk, [&](unsigned) { return wake::timed_out; }, rd) == waited::failed);
        bool touched = false;
        CHECK(verified_wait(5, 100, clk, [&](unsigned) { return wake::stopped; }, [&] { touched = true; return 9ull; }) == waited::failed); CHECK(!touched);
    }

    {   // LR254 (RB1): a rebuild releases only what three queues were seen to finish with
        const fence_read R = fence_read::reached, P = fence_read::pending, X = fence_read::removed;
        for (fence_read a : { R, P, X }) for (fence_read b : { R, P, X }) for (fence_read c : { R, P, X })
        {
            rebuild_gate g; const rebuild r = g.look(a, b, c, 1000, 5000);
            const bool gone = a == X || b == X || c == X, idle = a == R && b == R && c == R;
            CHECK(r == (gone ? rebuild::removed : idle ? rebuild::go : rebuild::later)); CHECK(g.holding == (!gone && !idle));
            // never idle: given up once, at the limit, and never "go"
            int ups = 0; for (unsigned long long t = 1004; t <= 6000; t += 4) { const rebuild q = g.look(a, b, c, t, 5000); if (!gone && !idle) CHECK(q != rebuild::go); ups += q == rebuild::give_up; if (ups) break; }
            CHECK(ups == ((!gone && !idle) ? 1 : 0)); if (ups) CHECK(!g.holding);
        }
        rebuild_gate g; CHECK(g.look(R, P, R, 10, 5000) == rebuild::later); CHECK(g.look(R, X, R, 20, 5000) == rebuild::removed); CHECK(!g.holding);
        CHECK(g.look(P, R, R, 90000, 5000) == rebuild::later);   // a new request gets its own 5 s
        CHECK(g.look(R, R, R, 90100, 5000) == rebuild::go); CHECK(!g.holding);
    }
    // The bridge with a copy ahead held until the game's next frame. A wait that keeps the lock keeps that frame away.
    for (int hold = 0; hold < 2; ++hold) for (int paused = 0; paused < 2; ++paused)
    {
        unsigned long long now = 0, game = 1, copy_for = 2, bridge = 1; bool released_busy = false, made = false, aborted = false; unsigned long long blocked = 0;
        rebuild_gate g; const int quality_before = 2; int quality = quality_before, wanted = 0;
        if (!hold)   // LR253: wait up to 2 s with the lock, then release whatever came of it
        { blocked = 2000; now += 2000; released_busy = game < copy_for; quality = wanted; made = true; }
        else for (; now < 20000 && !made && !aborted; now += 4)
        {
            if (!paused && now % 20 == 0) ++game;                                // never blocked
            const rebuild r = g.look(fence_read::reached, game >= copy_for ? fence_read::reached : fence_read::pending, fence_read::reached, now, 5000);
            if (r == rebuild::go) { released_busy = game < copy_for; quality = wanted; made = true; }
            if (r == rebuild::give_up) aborted = true;
            if (game > bridge) { ++bridge; if (!g.holding) copy_for = bridge + 1; }  // the old feature runs on; nothing ahead while holding
        }
        if (!hold) { CHECK(blocked == 2000); CHECK(released_busy); }                 // the fault, reproduced
        else if (!paused) { CHECK(made); CHECK(!released_busy); CHECK(now <= 60); CHECK(quality == wanted); }
        else { CHECK(aborted); CHECK(!made); CHECK(quality == quality_before); CHECK(now >= 5000 && now <= 5010); }
    }
    // LR254 (RB2): the first list
    CHECK(first_list_end(false, false, false) == first_list::never_sent);
    CHECK(first_list_end(true, false, false) == first_list::unknown);        // sent, its Signal failed
    CHECK(first_list_end(true, true, false) == first_list::unknown);         // sent, not seen to finish
    CHECK(first_list_end(true, true, true) == first_list::finished);
    CHECK(may_release_now(first_list::never_sent)); CHECK(!may_release_now(first_list::unknown)); CHECK(may_release_now(first_list::finished));
    // LR254: one deadline for the timer's part and the rest
    CHECK(left_ms(5000, 0) == 5000); CHECK(left_ms(5000, 1200) == 3800); CHECK(left_ms(5000, 5000) == 0); CHECK(left_ms(5000, ~0ull) == 0);
    for (unsigned lead : { 0u, 3u, 900u, 4999u, 9000u }) for (unsigned done : { 0u, 2u, 1000u, 4990u, 6000u })
    {
        unsigned long long now = 0; const unsigned long long t0 = now; auto clk = [&] { return now; };
        auto rd = [&] { return now >= done ? 7ull : 6ull; };
        waited r = waited::other;
        if (lead > 0) r = verified_wait(7, 5000, clk, [&](unsigned left) {
            const unsigned long long end = now + left, tm = t0 + lead, fin = done;
            const unsigned long long first = fin < tm ? fin : tm; now = first < end ? (first > now ? first : now) : end;
            return now >= fin ? wake::signalled : now >= tm ? wake::other : wake::timed_out; }, rd);
        if (r == waited::other) r = verified_wait(7, left_ms(5000, now - t0), clk, [&](unsigned left) {
            const unsigned long long end = now + left; if (done <= end) { if (done > now) now = done; return wake::signalled; } now = end; return wake::timed_out; }, rd);
        CHECK(now - t0 <= 5000); CHECK(r == (done <= 5000 ? waited::done : waited::timed_out));
    }

    {   // LR255 (SE1): go on, wait, or stop
        const fence_read R = fence_read::reached, P = fence_read::pending, X = fence_read::removed;
        hold_watch w;
        for (unsigned long long t = 0; t < 60000; t += 7) CHECK(w.look(false, R, t, 10000) == carry::go);   // normal play, never anything else
        CHECK(w.look(true, R, 1, 10000) == carry::stop); CHECK(w.look(true, P, 1, 10000) == carry::stop);     // no such Signal: at once
        w = {}; unsigned long long t = 500; CHECK(w.look(false, P, t, 10000) == carry::hold);
        CHECK(w.look(false, P, t + 9999, 10000) == carry::hold); CHECK(w.look(false, P, t + 10000, 10000) == carry::stop);
        w = {}; CHECK(w.look(false, P, 500, 10000) == carry::hold); CHECK(w.look(false, R, 9000, 10000) == carry::go);   // it got there late: plays on
        CHECK(w.look(false, P, 10600, 10000) == carry::hold);                                                       // and the next one starts from zero
        CHECK(w.look(false, X, 90000, 10000) == carry::go); CHECK(!w.holding);                                      // removed: ended by the present
    }
    // The queue of the bridge through a failed Signal. LR254 waited for a number nobody would ever send.
    for (int stop_on_fail = 0; stop_on_fail < 2; ++stop_on_fail)
    {
        unsigned long long value = 0, fence = 0; bool halted = false, reused_busy = false; int frames = 0, polls_waiting = 0;
        for (int poll = 0; poll < 5000 && !halted; ++poll)
        {
            if (fence < value) { ++polls_waiting; continue; }        // the allocator guard, as it is
            ++value; ++frames;
            const bool failed = frames == 100;
            if (!failed) fence = value; else if (stop_on_fail) halted = true;
            if (fence > value) reused_busy = true;                   // never advanced by hand
        }
        CHECK(frames == 100); CHECK(!reused_busy); CHECK(fence == 99); CHECK(value == 100);
        if (stop_on_fail) { CHECK(halted); CHECK(polls_waiting == 0); }
        else CHECK(polls_waiting == 4900);                           // the fault, reproduced
        CHECK(trailing_copy_target(value, value) == 101);            // the teardown's own Signal still goes past it
    }
    // LR255: the coarse late-latch wait ends with the shared 5 s too
    CHECK(capped_ms(3.5, 5000) == 3); CHECK(capped_ms(7200.5, 5000) == 5000); CHECK(capped_ms(7200.5, 40) == 40);
    CHECK(capped_ms(0.0, 5000) == 0); CHECK(capped_ms(-4.0, 5000) == 0); CHECK(capped_ms(12.0, 0) == 0); CHECK(capped_ms(1e18, 5000) == 5000);
    CHECK(capped_ms(std::numeric_limits<double>::quiet_NaN(), 5000) == 0);   // not 0.0 / 0.0: MSVC refuses it (C2124)
    for (double lead : { 0.4, 8.0, 4999.0, 5200.0, 90000.0 })
    {   // both parts together, a job that never ends
        unsigned long long now = 0; auto clk = [&] { return now; }; auto rd = [&] { return 6ull; };
        auto wt = [&](unsigned left) { now += left; return wake::timed_out; };
        const waited a = verified_wait(7, capped_ms(lead + 0.5, left_ms(5000, now)), clk, wt, rd); CHECK(a == waited::timed_out);
        const waited b = verified_wait(7, left_ms(5000, now), clk, wt, rd); CHECK(b == waited::timed_out); CHECK(now == 5000);
    }

    std::printf("gpu_safety_test: %d/%d passed\n", g_n - g_fail, g_n);
    return g_fail == 0 ? 0 : 1;
}
