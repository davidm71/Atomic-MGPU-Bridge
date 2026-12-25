// NI1: g++ -std=c++17 -Isrc tests/nr_early_test.cpp
#include "nr_early.hpp"
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace mgpu::nrearly;
static int bad = 0, good = 0;
#define CHECK(x) do { if (x) ++good; else { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
int main()
{
    facts f; f.setting = 1; f.mvec_mode = 2; f.driver_ok = true;
    CHECK(refusal(f) == nullptr);                                   // the pattern lab
    CHECK(refusal(facts()) != nullptr && !std::strcmp(refusal(facts()), "off"));
    { facts g = f; g.setting = 0; CHECK(!std::strcmp(refusal(g), "off")); }
    for (int m : { 0, 1, 3 }) { facts g = f; g.mvec_mode = m; CHECK(refusal(g) != nullptr); }
    { facts g = f; g.driver_ok = false; CHECK(refusal(g) != nullptr); }
    { facts g = f; g.game_ngx = true; CHECK(refusal(g) != nullptr); }
    { facts g = f; g.dlss_loaded = true; CHECK(refusal(g) != nullptr); }   // RoboCop with MVec=2: Streamline is there
    { facts g = f; g.dlss_beside = true; CHECK(refusal(g) != nullptr); }
    { facts g = f; g.recovery = true; CHECK(refusal(g) != nullptr); }
    { facts g = f; g.probe_first = true; CHECK(refusal(g) != nullptr); }
    {   // NL1
        lazy_facts z; z.setting = 1; z.neural = false; z.frame_gen = 3;
        CHECK(lazy_refusal(z) == nullptr);                          // the lab: AMD frame generation, Neural=0
        CHECK(!std::strcmp(lazy_refusal(lazy_facts()), "off"));
        { lazy_facts y = z; y.neural = true; CHECK(lazy_refusal(y) != nullptr); }
        { lazy_facts y = z; y.super_res = true; CHECK(lazy_refusal(y) != nullptr); }
        { lazy_facts y = z; y.frame_gen = 4; CHECK(lazy_refusal(y) != nullptr); }
        for (int m : { 0, 1, 2, 3, 5 }) { lazy_facts y = z; y.frame_gen = m; CHECK(lazy_refusal(y) == nullptr); }
        { lazy_facts y = z; y.nv_warp = true; CHECK(lazy_refusal(y) != nullptr); }
        { lazy_facts y = z; y.probe = true; CHECK(lazy_refusal(y) != nullptr); }
    }
    {   // LR227: a request lapses, is renewed, can be cleared
        request q; CHECK(!q.on(5000)); q.ask(5000); CHECK(q.on(5000) && q.on(6000) && !q.on(6001)); q.ask(6500); CHECK(q.on(7000));
        q.clear(); CHECK(!q.on(7000)); q.ask(0); CHECK(q.on(0));
    }
    {   // LR227: the panel switch over a load that takes 40 frames. on(f) = the switch, dg(f) = NVIDIA FG asks, fail = create fails
        struct run_r { int launches = 0, creates = 0, created_at = -1; bool failed = false, deferred = true; };
        auto run = [](auto on, auto dg, bool fail) {
            run_r r; bool started = false; int began = 0; request q;
            for (int f = 0; f < 600; ++f) {
                const unsigned long long now = 1000ull + 16ull * (unsigned)f;
                if (r.deferred && !r.failed && dg(f)) q.ask(now);
                load_facts x; x.deferred = r.deferred; x.stage_ok = true; x.failed = r.failed; x.started = started;
                x.wanted = on(f) || q.on(now); x.busy = started && f - began < 40;
                switch (next_load(x)) {
                case load_step::launch: ++r.launches; started = true; began = f; break;
                case load_step::create: ++r.creates; r.created_at = f; if (fail) r.failed = true; else r.deferred = false; break;
                default: break; }
            }
            return r; };
        auto never = [](int) { return false; };
        { const auto r = run(never, never, false); CHECK(r.launches == 0 && r.creates == 0 && r.deferred); }
        { const auto r = run([](int f) { return f >= 10; }, never, false); CHECK(r.launches == 1 && r.creates == 1 && r.created_at == 50); }
        { const auto r = run([](int f) { return f >= 10 && f < 20; }, never, false); CHECK(r.launches == 1 && r.creates == 0 && r.deferred); }   // off while loading
        { const auto r = run([](int f) { return (f >= 10 && f < 20) || f >= 200; }, never, false); CHECK(r.launches == 1 && r.creates == 1 && r.created_at == 200); }   // 0 1 0 1
        { const auto r = run([](int f) { return f >= 10 && f / 5 % 2 == 0; }, never, false); CHECK(r.launches == 1 && r.creates == 1); }
        { const auto r = run(never, [](int f) { return f >= 10 && f < 20; }, false); CHECK(r.launches == 1); }
        { const auto r = run(never, [](int f) { return f >= 10 && f < 15; }, false); (void)r; }
        { const auto r = run(never, [](int f) { return f == 10; }, false); CHECK(r.launches == 1); }
        { const auto r = run([](int f) { return f >= 10; }, [](int f) { return f >= 10; }, true); CHECK(r.launches == 1 && r.creates == 1 && r.failed && r.deferred); }   // a failure is final
        for (load_facts x : { load_facts() }) CHECK(next_load(x) == load_step::none);
    }
    CHECK(waiting(true, 100, 100, 20000) == wait::go);
    CHECK(waiting(true, 100, 90000, 20000) == wait::go);       // back late, but before anyone gave up
    CHECK(waiting(false, 100, 100, 20000) == wait::hold);
    CHECK(waiting(false, 100, 20099, 20000) == wait::hold);
    CHECK(waiting(false, 100, 20100, 20000) == wait::give_up);
    std::printf("%d passed, %d failed\n", good, bad);
    return bad != 0;
}
