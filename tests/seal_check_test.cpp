// LR250 (SK1): the seal check, with the real frame ledger of the adaptive ring.
#include "seal_check.hpp"
#include "send_sooner.hpp"
#include "adaptive_ring_policy.hpp"
#include "flight.hpp"
#include <cstdio>
#include <random>
#include <vector>
using namespace mgpu::seal_check;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static seen S(unsigned long long f, unsigned slot, bool magic = true, bool contract = true)
{ seen s; s.readable = true; s.magic = magic; s.contract = contract; s.frame = f; s.slot = slot; return s; }
static unsigned fixed_slot(unsigned long long f) { return f ? unsigned((f - 1) % 6) : ~0u; }

// The bridge's own bookkeeping, as seal_consume keeps it.
struct books
{
    unsigned long long last = 0; int valid = 0, overrun = 0, faults = 0, gaps = 0, unexpected = 0;
    void take(unsigned long long f, verdict v)
    {
        if (ok(v)) { ++valid; if (last != 0 && f - last != 1) ++gaps; }
        else { if (v == verdict::overwritten) ++overrun; if (v == verdict::unexpected) ++unexpected; if (suspects_announcement(v)) ++faults; }
        last = f;
    }
};

int main()
{
    // the plain cases, six fixed slots
    CHECK(check(7, 0, S(7, 0), 0, 9) == verdict::valid);
    CHECK(check(7, 0, S(1, 0), 0, 9) == verdict::older);                       // announced too early: what was there before
    CHECK(check(7, 0, S(13, 0), 0, 13) == verdict::overwritten);
    CHECK(check(7, 0, S(7, 3), 0, 9) == verdict::wrong_slot);                  // its number, sealed for another slot
    CHECK(check(7, 3, S(7, 3), 0, 9) == verdict::wrong_slot);                  // read from a slot the ring never gave it
    CHECK(check(7, 0, S(7, 0, false), 0, 9) == verdict::bad_magic);
    CHECK(check(7, 0, S(7, 0, true, false), 0, 9) == verdict::contract);
    { seen u; CHECK(check(7, 0, u, 0, 9) == verdict::unreadable); }
    // a higher number is not enough: not recorded, another slot's, or sealed for another slot
    CHECK(check(7, 0, S(13, 0), 0, 12) == verdict::unexpected);
    CHECK(check(7, 0, S(607, 0), fixed_slot(607), 13) == verdict::unexpected); // left from an earlier session
    for (unsigned long long g = 8; g < 40; ++g)
        CHECK(check(7, 0, S(g, 0), fixed_slot(g), 40) == (g % 6 == 1 ? verdict::overwritten : verdict::unexpected));
    CHECK(check(7, 0, S(13, 2), 0, 13) == verdict::unexpected);
    // what may switch SendSooner off
    CHECK(suspects_announcement(verdict::older)); CHECK(suspects_announcement(verdict::bad_magic));
    CHECK(suspects_announcement(verdict::wrong_slot)); CHECK(suspects_announcement(verdict::unexpected));
    CHECK(!suspects_announcement(verdict::overwritten)); CHECK(!suspects_announcement(verdict::contract));
    CHECK(!suspects_announcement(verdict::unreadable)); CHECK(!suspects_announcement(verdict::valid));

    {   // Shadow of the Tomb Raider's start: frame 2 reads frame 8's seal, the rest are right
        books b; b.take(1, verdict::valid);
        const unsigned long long seals[] = { 8, 3, 4, 5, 6, 7, 8, 9, 10 };
        unsigned long long f = 1;
        for (auto x : seals) { ++f; b.take(f, check(f, fixed_slot(f), S(x, fixed_slot(x)), fixed_slot(x), 10)); }
        CHECK(b.overrun == 1); CHECK(b.faults == 0); CHECK(b.gaps == 0); CHECK(b.valid == 9); CHECK(b.last == 10);
    }

    // adaptive ring: slots move while frames are on their way. The ledger, not "modulo six", decides.
    std::mt19937 rng(250);
    for (int pass = 0; pass < 200; ++pass)
    {
        mgpu::adaptive_ring::ledger L; L.clear();
        const unsigned phys = 7 + rng() % 6;   // 7..12
        std::vector<unsigned> map{ 0, 1, 2, 3, 4, 5 };
        std::vector<unsigned long long> in_slot(phys, 0); std::vector<unsigned> free_;
        for (unsigned k = 6; k < phys; ++k) free_.push_back(k);
        books b; unsigned long long done = 0; int over = 0, naive_wrong = 0, moved = 0;
        for (unsigned long long p = 1; p <= 400; ++p)
        {
            const unsigned place = unsigned((p - 1) % 6);
            if (rng() % 9 == 0) { const unsigned i = rng() % free_.size(); std::swap(map[place], free_[i]); ++moved; }
            CHECK(L.bind(p, map[place]));
            in_slot[map[place]] = p;          // recorded and copied: the slot now holds p's seal
            if (rng() % 4 == 0 && p - done < 10) continue;   // the bridge falls behind now and then
            while (done < p)
            {
                const unsigned long long f = ++done;
                const unsigned slot = L.lookup(f); CHECK(slot < phys);
                const unsigned long long g = in_slot[slot];
                const verdict v = check(f, slot, S(g, slot), L.lookup(g), p);
                CHECK(v == (g == f ? verdict::valid : verdict::overwritten));
                if (g != f) { ++over; if (fixed_slot(g) != fixed_slot(f)) ++naive_wrong; }
                b.take(f, v);
                // the same seal claimed by a slot it was never given
                const unsigned other = (slot + 1) % phys;
                CHECK(!ok(check(f, other, S(g, slot), L.lookup(g), p)));
                CHECK(!ok(check(f, other, S(g, other), L.lookup(g), p)));
            }
        }
        CHECK(b.overrun == over); CHECK(b.faults == 0); CHECK(b.unexpected == 0); CHECK(b.gaps == 0); CHECK(b.valid + over == (int)done); CHECK(done > 380); CHECK(moved > 0);
        (void)naive_wrong;
    }
    // a frame the ledger has forgotten or never knew cannot own a slot
    { mgpu::adaptive_ring::ledger L; L.clear(); CHECK(L.bind(5, 7)); CHECK(check(5, 7, S(5, 7), L.lookup(5), 5) == verdict::valid);
      CHECK(check(5, 7, S(11, 7), L.lookup(11), 20) == verdict::unexpected); CHECK(L.bind(11, 3)); CHECK(check(5, 7, S(11, 7), L.lookup(11), 20) == verdict::unexpected); }

    // publication: a refused frame is never on the screen, with or without frame generation
    for (int fg = 0; fg < 2; ++fg) for (int seed = 0; seed < 50; ++seed)
    {
        std::mt19937 r(seed); publication pub; unsigned long long consumed = 0, presented = 0, shown = 0; run rn; int good = 0, on_screen = 0;
        for (unsigned long long f = 1; f <= 500; ++f)
        {
            const publication before = pub;
            if (fg) { pub.ready = f; pub.set = unsigned(f % 3); pub.gen = true; pub.count = 3; pub.show = 2; }   // written while recording
            CHECK(!fg || pub.ready != consumed);          // not visible before the check
            const bool v = r() % 5 != 0; good += v;
            consumed = f; CHECK(!rn.note(v));
            if (!v) { pub = settle(before, pub, f, false); presented = consumed; }
            else { const publication k = settle(before, pub, f, true); CHECK(k.ready == pub.ready && k.set == pub.set); }
            if (consumed != presented)                    // the gate
            {
                presented = consumed;
                if (fg) { CHECK(pub.ready == consumed); CHECK(pub.ready > shown); shown = pub.ready; }
                CHECK(v); ++on_screen;
            }
            else { CHECK(!v); CHECK(!fg || pub.ready <= shown); CHECK(pub.ready == before.ready && pub.set == before.set && pub.gen == before.gen && pub.count == before.count); }
        }
        CHECK(on_screen == good);
    }
    {   // LR253: every refusal is in the summary, the unreadable one too
        tally t; const verdict all[] = { verdict::valid, verdict::unreadable, verdict::bad_magic, verdict::older, verdict::wrong_slot,
                                         verdict::overwritten, verdict::unexpected, verdict::contract };
        for (int k = 0; k < 3; ++k) for (verdict v : all) t.note(v);
        CHECK(t.refused == 21ull); unsigned long long sum = 0;
        for (verdict v : all) { CHECK(t.of(v) == 3ull); if (!ok(v)) sum += t.of(v); }
        CHECK(sum == t.refused); t.note(verdict::count); CHECK(t.refused == 21ull);
    }
    // LR253 (UP1): a frame whose GPU work failed opens no gate either; with the device gone it does, so the present can say so
    CHECK(may_present(true, false)); CHECK(may_present(true, true)); CHECK(!may_present(false, false)); CHECK(may_present(false, true));
    { run r; int stops = 0; for (unsigned i = 0; i < 400; ++i) { const bool s = r.note(false); if (s) CHECK(i + 1 == STOP); stops += s; } CHECK(stops == 1);
      run q; for (int i = 0; i < 4000; ++i) CHECK(!q.note(i % 100 == 99)); }

    // logical place and physical slot are two things, and the place never depends on the ring
    for (unsigned long long f = 1; f < 100; ++f) CHECK(mgpu::flight::place(f) == (int)fixed_slot(f));
    CHECK(mgpu::flight::place(0) == -1); CHECK(sizeof(mgpu::flight::event) == 56u);
    printf("seal_check_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
