// LR247 (SA2): the announcement rules, driven through whole runs.
#include "send_sooner.hpp"
#include <cstdio>
#include <vector>
using namespace mgpu::send_sooner;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct run
{
    unsigned mode = 0; unsigned long long produced = 0, submitted = 0, announced = 0, pending = 0;
    std::vector<int> times; std::vector<int> late;   // per frame: announced how often, how many events later
    void say(unsigned long long f, int lag)
    {
        CHECK(submitted >= f);              // never before its copy is on the queue
        CHECK(f == announced + 1ull);       // in order, none left out
        announced = f; if (times.size() <= f) { times.resize(f + 1); late.resize(f + 1); } ++times[f]; late[f] = lag;
    }
    void effects() { pending = 0; if (due_at_effects(mode, produced, announced)) say(produced, 1); ++produced; if (mode == AT_SUBMITTED) pending = produced; }
    void submit() { submitted = produced; }
    void present() { const auto p = pending; pending = 0; if (due_at_submitted(mode, p, produced, announced)) say(p, 0); }
};
int main()
{
    {   // off: one frame later, as before
        run r; for (int i = 0; i < 200; ++i) { r.effects(); r.submit(); r.present(); }
        CHECK(r.announced == 199ull); for (size_t f = 1; f < r.times.size(); ++f) { CHECK(r.times[f] == 1); CHECK(r.late[f] == 1); }
    }
    {   // on: with the frame itself
        run r; r.mode = AT_SUBMITTED; for (int i = 0; i < 200; ++i) { r.effects(); r.submit(); r.present(); }
        CHECK(r.announced == 200ull); for (size_t f = 1; f < r.times.size(); ++f) { CHECK(r.times[f] == 1); CHECK(r.late[f] == 0); }
    }
    {   // on, but the hook misses some Presents (or all): the next effects event covers it
        for (int miss = 1; miss <= 7; ++miss)
        { run r; r.mode = AT_SUBMITTED; for (int i = 0; i < 300; ++i) { r.effects(); r.submit(); if (i % miss) r.present(); }
          for (size_t f = 1; f < r.times.size(); ++f) CHECK(r.times[f] == 1); CHECK(r.announced >= 299ull); }
    }
    {   // switched while playing, at both points in a frame
        run r; for (int i = 0; i < 1000; ++i) { if (i % 13 == 0) r.mode ^= 2u; r.effects(); r.submit(); if (i % 17 == 0) r.mode ^= 2u; r.present(); }
        for (size_t f = 1; f < r.times.size(); ++f) CHECK(r.times[f] == 1); CHECK(r.announced >= 999ull);
    }
    {   // two Presents in a frame, and a Present with no new frame
        run r; r.mode = AT_SUBMITTED; r.present(); r.effects(); r.submit(); r.present(); r.present(); CHECK(r.announced == 1ull);
    }
    // LR248: the second card prepares f + 1 as soon as f is there. Does the copy know f + 1's vectors?
    for (int sooner = 0; sooner < 2; ++sooner) for (int fast = 0; fast < 2; ++fast) for (int guard = 0; guard < 2; ++guard)
    {
        run r; r.mode = sooner ? AT_SUBMITTED : AT_EFFECTS;
        unsigned long long seen = 0; int blind = 0, prepared = 0, refused = 0;
        auto second_card = [&] {
            while (seen < r.announced)
            {
                const unsigned long long next = ++seen + 1ull;
                if (guard && !may_prepare_copy(next, r.produced)) { ++refused; continue; }
                ++prepared; if (next > r.produced) ++blind;   // prepared before the game recorded it: no vectors
            }
        };
        for (int i = 0; i < 400; ++i) { r.effects(); if (!sooner || !fast) second_card(); r.submit(); r.present(); if (fast) second_card(); }
        if (guard) CHECK(blind == 0);
        if (!sooner) { CHECK(blind == 0); CHECK(refused == 0); }   // off: nothing changes
        if (sooner && fast && !guard) CHECK(blind > 390);          // LR247's fault, reproduced
        if (sooner && fast && guard) CHECK(refused > 390);
        (void)prepared;
    }
    CHECK(!may_prepare_copy(0, 5)); CHECK(may_prepare_copy(5, 5)); CHECK(!may_prepare_copy(6, 5));
    // LR250 (SA4): every arrival is filed under the way it was really announced, not under the setting
    for (int miss = 0; miss <= 5; ++miss) for (int flip = 0; flip < 2; ++flip)
    {
        way_log log; unsigned mode = flip ? AT_EFFECTS : AT_SUBMITTED, rec = 0; unsigned long long produced = 0, announced = 0; unsigned want[5] = {}, got[5] = {};
        auto say = [&](unsigned long long f, way w) { announced = f; log.note(f, w); ++got[(unsigned)w]; };
        for (int i = 0; i < 3000; ++i)
        {
            if (flip && i % 7 == 0) mode ^= AT_SUBMITTED;   // the panel's box, between two frames
            if (due_at_effects(mode, produced, announced)) say(produced, way_at_effects(rec));
            if (announced != 0ull) CHECK(log.of(announced) != way::unknown);
            ++produced; rec = mode;
            const bool hook = miss == 0 || i % miss != 0;
            if (hook && due_at_submitted(mode, produced, produced, announced)) say(produced, way::early);
            if (i + 1 < 3000) ++want[mode == AT_SUBMITTED ? (hook ? (unsigned)way::early : (unsigned)way::fallback) : (unsigned)way::effects];
            else if (mode == AT_SUBMITTED && hook) ++want[(unsigned)way::early];
        }
        for (unsigned w = 0; w < 5; ++w) CHECK(got[w] == want[w]);
        if (!flip && miss == 1) { CHECK(got[(unsigned)way::early] == 0u); CHECK(got[(unsigned)way::fallback] == 2999u); }   // on, and never once early
        CHECK(log.of(produced - 1 - way_log::N) == way::unknown); CHECK(log.of(0) == way::unknown); CHECK(log.of(produced + 1) == way::unknown);
        log.clear(); CHECK(log.of(produced - 1) == way::unknown);
    }
    {   // LR250 (SA5): "Not working here" ends with the first real success, without another missed frame
        hook_watch h; int said = 0;
        for (int i = 0; i < 1000; ++i) said += h.miss() ? 1 : 0;
        CHECK(said == 1); CHECK(h.dead);
        h.success(); CHECK(!h.dead); CHECK(h.missed == 0u);
        for (int i = 0; i < 299; ++i) CHECK(!h.miss());
        CHECK(!h.dead); h.success(); for (int i = 0; i < 299; ++i) CHECK(!h.miss()); CHECK(h.miss());   // in a row only
    }
    // SignalAt=1 stays with its own event
    CHECK(!due_at_effects(AT_PRESENT_EVENT, 5, 4)); CHECK(!due_at_submitted(AT_PRESENT_EVENT, 5, 5, 4)); CHECK(!due_at_effects(AT_EFFECTS, 0, 0));
    // the brake holds the game against the same frame as before
    for (unsigned lat = 0; lat <= 4; ++lat) for (unsigned long long n = 10; n < 20; ++n)
    {
        const auto before = brake_target(AT_EFFECTS, n, n - 1, lat);
        CHECK(before == n - 1 - lat);
        CHECK(brake_target(AT_SUBMITTED, n, n, lat) == before);
        CHECK(brake_target(AT_SUBMITTED, n, n - 1, lat) == before);   // announced late this once
    }
    CHECK(brake_target(AT_SUBMITTED, 2, 2, 2) == 0ull); CHECK(brake_target(AT_EFFECTS, 1, 0, 0) == 0ull);
    printf("send_sooner_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
