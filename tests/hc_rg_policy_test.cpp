// hc_rg_policy_test.cpp - LR158: failure injection for HC1 (partial submission) and
// RG1 (ring-check measurement failures). Portable: no D3D12.
#include "../src/hc_rg_policy.hpp"

#include <cstdio>
#include <vector>

using namespace mgpu;

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// A fake ring check: make() can fail at a given index; measure() returns a scripted result per ring.
struct script
{
    int make_fail_at = -1;              // make(i) fails when i == this
    std::vector<rgpolicy::measured> m;  // per ring index
    std::vector<int> made;              // indices made
    std::vector<int> measured;          // indices measured
};

static rgpolicy::plan run(int mode, double pct, script &s)
{
    return rgpolicy::check_rings(mode, pct,
        [&](unsigned i) { if ((int)i == s.make_fail_at) return false; s.made.push_back((int)i); return true; },
        [&](unsigned i, bool, bool) {
            s.measured.push_back((int)i);
            return i < s.m.size() ? s.m[i] : rgpolicy::measured{ true, rgpolicy::copy_end::done, 0.5 };
        });
}

static rgpolicy::measured ok(double spread) { return { true, rgpolicy::copy_end::done, spread }; }
static rgpolicy::measured bad(rgpolicy::copy_end e) { return { false, e, 0.0 }; }

// LR169: candidate 0 made and measured uneven, candidate 1 reports a removed device.
static void rg_removed_on_make_tests()
{
    using namespace mgpu;
    for (int mode : {2, 3}) {
        std::vector<int> made_list;
        const rgpolicy::plan p = rgpolicy::check_rings(mode, 3.0,
            [&](unsigned i) { if (i == 1) return rgpolicy::made::removed; made_list.push_back((int)i); return rgpolicy::made::ok; },
            [&](unsigned, bool, bool) { return rgpolicy::measured{ true, rgpolicy::copy_end::done, 20.0 }; });
        CHECK(p.removed && p.abort);
        CHECK(p.made == 1 && made_list.size() == 1);
        CHECK(p.release[0] && !p.quarantined[0]);       // ring 0 is freed, not used
    }
    {   // a plain failure on candidate 1 still keeps candidate 0
        const rgpolicy::plan p = rgpolicy::check_rings(2, 3.0,
            [&](unsigned i) { return i == 1 ? rgpolicy::made::failed : rgpolicy::made::ok; },
            [&](unsigned, bool, bool) { return rgpolicy::measured{ true, rgpolicy::copy_end::done, 20.0 }; });
        CHECK(!p.removed && !p.abort && p.chosen == 0 && p.made == 1 && !p.release[0]);
    }
    {   // removed while making the spare after a quarantine: nothing is used, everything freed
        const rgpolicy::plan p = rgpolicy::check_rings(2, 3.0,
            [&](unsigned i) { return i == 1 ? rgpolicy::made::removed : rgpolicy::made::ok; },
            [&](unsigned, bool, bool) { return rgpolicy::measured{ false, rgpolicy::copy_end::timed_out, 0.0 }; });
        CHECK(p.removed && p.abort && p.made == 1 && p.release[0] && !p.quarantined[0]);
    }
}

static void hc_tests()
{
    using namespace hcpolicy;
    // Queue Wait enqueued: package 2 goes, frame produced.
    CHECK(second_package(true, 1) == pkg2::send);
    frame_result r = finish(false, true, true);
    CHECK(r.produced && !r.halt_stream && !r.drop_view && !r.timing_discard);

    // Queue Wait failed, CPU saw the HUD copy finish: package 2 still goes (no race possible).
    CHECK(second_package(false, 0) == pkg2::send_after_cpu_wait);

    // Queue Wait failed and the copy never finished / device removed: withheld.
    CHECK(second_package(false, 1) == pkg2::withhold);
    CHECK(second_package(false, 2) == pkg2::withhold);

    // THE REVIEW FINDING: package 2 withheld, but the neural fence's Signal (after
    // package 1) succeeded and its wait completed. The frame must NOT count as produced.
    r = finish(true, true, true);
    CHECK(!r.produced);
    CHECK(r.halt_stream);       // resources were left in package 1's states
    CHECK(r.drop_view);         // the view must not show tex_ui of a half-made frame
    CHECK(r.timing_discard);    // the GPU-time end mark was in package 2

    // Withheld and the Signal failed too: still not produced, still halted.
    r = finish(true, false, false);
    CHECK(!r.produced && r.halt_stream);

    // Sent, but the wait timed out: not produced (the existing lost-frame path), not halted.
    r = finish(false, true, false);
    CHECK(!r.produced && !r.halt_stream && !r.drop_view);
    r = finish(false, false, false);
    CHECK(!r.produced && !r.halt_stream);
}

static void classify_tests()
{
    using namespace rgpolicy;
    CHECK(classify({ false, false, false, 0 }) == copy_end::done);          // nothing executed
    CHECK(classify({ true, true, true, 0 }) == copy_end::done);
    CHECK(classify({ true, true, false, 0 }) == copy_end::done);            // event failed, polling reached it
    CHECK(classify({ true, true, false, 1 }) == copy_end::timed_out);       // event failed, polling timed out
    CHECK(classify({ true, true, true, 1 }) == copy_end::timed_out);        // the event wait timed out
    CHECK(classify({ true, false, true, 0 }) == copy_end::unobservable);    // THE REVIEW FINDING: Signal failed
    CHECK(classify({ true, false, false, 1 }) == copy_end::unobservable);
    CHECK(classify({ true, true, true, 2 }) == copy_end::removed);
    CHECK(classify({ true, true, false, 2 }) == copy_end::removed);
    CHECK(quarantine(copy_end::timed_out) && quarantine(copy_end::unobservable));
    CHECK(!quarantine(copy_end::done) && !quarantine(copy_end::removed));
    CHECK(may_release_test_objects(copy_end::done) && may_release_test_objects(copy_end::removed));
    CHECK(!may_release_test_objects(copy_end::timed_out) && !may_release_test_objects(copy_end::unobservable));
}

static void ring_tests()
{
    using namespace rgpolicy;
    { // mode 2, first ring even: one ring, used.
        script s; s.m = { ok(1.0) };
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 0 && !p.abort && p.made == 1 && !p.release[0]);
    }
    { // mode 2, uneven then even: second used, first freed.
        script s; s.m = { ok(4.5), ok(2.7) };
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 1 && p.made == 2 && p.release[0] && !p.release[1]);
    }
    { // mode 2, all uneven: the most even of 4 used, the rest freed.
        script s; s.m = { ok(14.1), ok(5.3), ok(19.8), ok(21.6) };
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 1 && p.made == 4 && p.release[0] && p.release[2] && p.release[3] && !p.release[1]);
    }
    { // mode 3: even first ring, one more made anyway, the more even kept.
        script s; s.m = { ok(1.3), ok(4.0), ok(1.6) };
        plan p = run(3, 3.0, s);
        CHECK(p.made == 3 && p.chosen == 0 && p.release[1] && p.release[2]);
    }
    { // mode 1: measure only, kept even if uneven.
        script s; s.m = { ok(9.0) };
        plan p = run(1, 3.0, s);
        CHECK(p.made == 1 && p.chosen == 0 && !p.abort);
    }
    { // LR161: faster but slightly less uniform candidate wins over a uniformly slow one.
        script s; s.m = {{true,copy_end::done,1.0,13.0},{true,copy_end::done,2.0,11.0}};
        plan p=run(3,3.0,s);
        CHECK(p.chosen==1 && p.made==2 && p.release[0]);
    }
    { // LR161: do not retry solely on high absolute cost (no hardware-independent target).
        script s; s.m = {{true,copy_end::done,1.0,30.0}};
        plan p=run(2,3.0,s);
        CHECK(p.chosen==0 && p.made==1);
    }
    { // INJECTED: the first ring's test copy times out -> quarantined; a spare ring is made and used.
        script s; s.m = { bad(copy_end::timed_out) };
        plan p = run(2, 3.0, s);
        CHECK(p.quarantined[0] && !p.release[0]);
        CHECK(p.chosen == 1 && p.made == 2 && !p.abort);
        CHECK(s.measured.size() == 1);   // measuring stops after a quarantine
    }
    { // INJECTED: Signal fails after Execute on the second ring -> quarantined; the measured first ring is used.
        script s; s.m = { ok(4.5), bad(copy_end::unobservable) };
        plan p = run(2, 3.0, s);
        CHECK(p.quarantined[1] && !p.release[1]);
        CHECK(p.chosen == 0 && p.made == 2 && !p.abort);
    }
    { // INJECTED: quarantine and the spare cannot be made -> no usable ring: the arm fails.
        script s; s.m = { bad(copy_end::unobservable) }; s.make_fail_at = 1;
        plan p = run(2, 3.0, s);
        CHECK(p.abort && p.chosen < 0 && p.quarantined[0] && !p.release[0]);
    }
    { // INJECTED: quarantine in mode 1 (measure only) -> never use the quarantined ring.
        script s; s.m = { bad(copy_end::timed_out) };
        plan p = run(1, 3.0, s);
        CHECK(p.quarantined[0] && p.chosen == 1 && !p.abort);
    }
    { // INJECTED: device removed during the check -> abort, everything released.
        script s; s.m = { ok(4.5), bad(copy_end::removed) };
        plan p = run(2, 3.0, s);
        CHECK(p.abort && p.removed && p.chosen < 0 && p.release[0] && p.release[1] && !p.quarantined[1]);
    }
    { // INJECTED: setup failed before any copy ran (ok=false, end=done) -> ring usable, unmeasured.
        script s; s.m = { bad(copy_end::done) };
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 0 && !p.abort && !p.quarantined[0] && p.made == 1);
    }
    { // INJECTED: the first make fails -> nothing to use, the arm fails.
        script s; s.make_fail_at = 0;
        plan p = run(2, 3.0, s);
        CHECK(p.abort && p.made == 0);
    }
    { // INJECTED: a re-roll's make fails -> the measured ring stays in use.
        script s; s.m = { ok(4.5) }; s.make_fail_at = 1;
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 0 && !p.abort && p.made == 1);
    }
    { // A quarantined ring is never chosen even if it reported the smallest spread before.
        script s; s.m = { ok(5.0), { false, copy_end::timed_out, 0.1 } };
        plan p = run(2, 3.0, s);
        CHECK(p.chosen == 0 && p.quarantined[1]);
    }
}

static void hc3_gp6_tests()
{
    using namespace hcpolicy;
    // HC3: a failed HUD-copy Signal halts the stream; a good one is tracked.
    copy_signal a = after_copy_signal(true);
    CHECK(a.track && !a.hc_off && !a.halt_stream);
    copy_signal b = after_copy_signal(false);
    CHECK(!b.track && b.hc_off && b.halt_stream);
    // Inline guard: none, arrived and pending, finished, not arrived (gated), unobservable.
    CHECK(inline_hud_guard(0, 10, 0) == 0);
    CHECK(inline_hud_guard(5, 10, 4) == 1);
    CHECK(inline_hud_guard(5, 10, 5) == 0);
    CHECK(inline_hud_guard(12, 10, 4) == 0);
    CHECK(inline_hud_guard(~0ull, 10, 4) == 2);
    CHECK(inline_hud_guard(~0ull, ~0ull, ~0ull - 1) == 2);   // never "arrived" or "finished" by accident

    using namespace gppolicy;
    // Empty pool: fills slot 0.
    { ctx_view v[8] = {}; pick p = choose(v, 8); CHECK(p.index == 0 && p.fill); }
    // Resize of the same object, same class: takes its own context back, nothing rewritten.
    { ctx_view v[8] = {}; v[0] = { true, false, true, true }; pick p = choose(v, 8); CHECK(p.index == 0 && !p.fill); }
    // A new object of the same class: shares an identical context, nothing rewritten.
    { ctx_view v[8] = {}; v[0] = { true, false, true, false }; pick p = choose(v, 8); CHECK(p.index == 0 && !p.fill); }
    // Prefers the object's own context over another identical one.
    { ctx_view v[8] = {}; v[0] = { true, false, true, false }; v[1] = { true, false, true, true };
      pick p = choose(v, 8); CHECK(p.index == 1 && !p.fill); }
    // A different table never reuses a used context: fills the first unused.
    { ctx_view v[8] = {}; v[0] = { true, false, false, true }; v[1] = { true, false, false, false };
      pick p = choose(v, 8); CHECK(p.index == 2 && p.fill); }
    // Exhausted with different tables: declined (no context is ever refilled, however long idle).
    { ctx_view v[8]; for (auto &x : v) x = { true, false, false, false }; pick p = choose(v, 8); CHECK(p.index == -1); }
    // A live context is never taken, even if identical.
    { ctx_view v[2] = { { true, true, true, true }, { true, true, true, false } }; pick p = choose(v, 2); CHECK(p.index == -1); }
    // fill is only ever true for an unused context.
    for (unsigned mask = 0; mask < 256; ++mask)
    {
        ctx_view v[2];
        for (unsigned i = 0; i < 2; ++i)
            v[i] = { (mask >> (4 * i)) & 1u ? true : false, (mask >> (4 * i + 1)) & 1u ? true : false,
                     (mask >> (4 * i + 2)) & 1u ? true : false, (mask >> (4 * i + 3)) & 1u ? true : false };
        pick p = choose(v, 2);
        CHECK(p.index < 0 || (p.fill ? !v[p.index].used : (v[p.index].used && !v[p.index].live && v[p.index].same_table)));
    }
}

int main()
{
    rg_removed_on_make_tests();
    hc_tests();
    hc3_gp6_tests();
    classify_tests();
    ring_tests();
    std::printf("hc_rg_policy_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
