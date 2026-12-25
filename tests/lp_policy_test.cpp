// LR168: RingLargePages decisions (src/lp_policy.hpp).
#include <atomic>
#include <chrono>
#include <thread>
#include "lp_policy.hpp"
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

static unsigned checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++fails; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

int main()
{
    using namespace mgpu::lp_policy;
    const std::uint64_t MB2 = 2ull << 20;
    std::uint64_t r = 1;
    // Rounding to whole 2 MB pages.
    CHECK(rounded_size(707854336ull, MB2, r) && r == 708837376ull);   // LR167 Black Myth ring, 12 slots
    CHECK(r % MB2 == 0 && r >= 707854336ull && r - 707854336ull < MB2);
    CHECK(rounded_size(MB2, MB2, r) && r == MB2);
    CHECK(rounded_size(1, MB2, r) && r == MB2);
    CHECK(rounded_size(MB2 + 1, MB2, r) && r == 2 * MB2);
    CHECK(!rounded_size(0, MB2, r) && r == 0);                          // nothing to allocate
    CHECK(!rounded_size(100, 0, r));                                    // no large pages on this system
    CHECK(!rounded_size(100, 3 * (1ull << 20), r));                    // not a power of two
    CHECK(!rounded_size(std::numeric_limits<std::uint64_t>::max(), MB2, r));   // would overflow
    CHECK(!rounded_size(std::numeric_limits<std::uint64_t>::max() - MB2 + 2, MB2, r));
    if (sizeof(std::size_t) < 8) CHECK(!rounded_size(1ull << 33, MB2, r));     // too big for a 32-bit SIZE_T
    for (std::uint64_t b = 1; b < 64 * MB2; b += 1234567ull) {                 // exhaustive-ish sweep
        CHECK(rounded_size(b, MB2, r));
        CHECK(r % MB2 == 0 && r >= b && r - b < MB2);
    }
    // Candidate cap: two large-page rings at most per stream start.
    CHECK(may_make_candidate(0) && may_make_candidate(1) && !may_make_candidate(2) && !may_make_candidate(3));
    CHECK(kMaxCandidates == 2);
    // Fault injection mapping.
    CHECK(fault_from(0) == fault::none && fault_from(9) == fault::none && fault_from(-1) == fault::none);
    for (int i = 1; i <= 8; ++i) CHECK(static_cast<int>(fault_from(i)) == i && std::strcmp(fault_name(fault_from(i)), "none") != 0);
    CHECK(std::strcmp(fault_name(fault::none), "none") == 0);
    // Device removal never falls back.
    CHECK(falls_back(false) && !falls_back(true));
    // LR169: process-wide budget.
    CHECK(budget_bytes(2048) == (2048ull << 20) && budget_bytes(0) == (2048ull << 20) && budget_bytes(100) == (2048ull << 20));
    CHECK(budget_bytes(99999) == (2048ull << 20) && budget_bytes(256) == (256ull << 20) && budget_bytes(16384) == (16384ull << 20));
    const std::uint64_t B = budget_bytes(2048), ring = 708837376ull;
    CHECK(within_budget(0, ring, B) && within_budget(ring, ring, B) && within_budget(2 * ring, ring, B) && !within_budget(3 * ring, ring, B));   // 676 MB rings: three fit in 2 GB, four do not
    CHECK(within_budget(B - ring, ring, B) && !within_budget(B - ring + 1, ring, B));
    CHECK(!within_budget(0, B + 1, B) && within_budget(0, B, B));
    CHECK(!within_budget(std::numeric_limits<std::uint64_t>::max(), 1, B));   // no wrap-around
    CHECK(!within_budget(1, std::numeric_limits<std::uint64_t>::max(), B));
    {   // LR227 (LP4): a block added while the list is being drained keeps its retries
        pending p; int x = 0, y = 0;
        CHECK(!p.due() && p.tick([](void *, std::size_t) { return true; }) == pending::result::idle);
        p.add(&x, 1); CHECK(p.due() && p.tries() == pending::TRIES);
        std::thread other; std::atomic<bool> trying{ false };
        const auto r = p.tick([&](void *, std::size_t) {
            other = std::thread([&] { trying.store(true); p.add(&y, 2); });       // waits for the lock tick() holds
            while (!trying.load()) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return true; });
        other.join();
        CHECK(r == pending::result::emptied);
        CHECK(p.size() == 1 && p.due() && p.tries() == pending::TRIES);
        void *seen = nullptr;
        CHECK(p.tick([&](void *m, std::size_t) { seen = m; return true; }) == pending::result::emptied && seen == &y && !p.due());
        p.add(&x, 1);                                                             // never let go: gives up once, stays listed
        unsigned gave = 0, asked = 0;
        for (int i = 0; i < 100; ++i) gave += p.tick([&](void *, std::size_t) { ++asked; return false; }) == pending::result::gave_up;
        CHECK(gave == 1 && asked == pending::TRIES && p.size() == 1 && !p.due());
        CHECK(p.reclaim([](void *, std::size_t) { return true; }) == 1 && p.size() == 0);
        std::atomic<int> freed{ 0 }, added{ 0 }; std::atomic<bool> go{ true };    // both at once
        std::thread a([&] { for (int i = 0; i < 20000; ++i) { p.add(&x, 1); ++added; } go = false; });
        while (go.load() || p.due()) (void)p.tick([&](void *, std::size_t) { ++freed; return true; });
        a.join(); CHECK(freed == 20000 && added == 20000 && p.size() == 0);
    }
    {   // LR228 (RV1): sizes. RoboCop's log: 73,728,512 bytes a slot at 2560x1440 with everything on; Black Myth without the HUD copy
        const std::uint64_t rc = 73728512ull, bm = 58982912ull;
        CHECK(slot_estimate(2560, 1440, 4, true, true, true) == rc);
        CHECK(slot_estimate(2560, 1440, 4, true, true, false) == bm);
        CHECK(slot_estimate(2880, 1620, 4, true, true, false) == 74650112ull);      // Rise, LR233's log
        CHECK(slot_estimate(3840, 2126, 4, true, true, false) == 130621952ull);     // Rise maximized, LR232's log
        CHECK(slot_estimate(2880, 1620, 4, true, true, true) == 93312512ull);       // Shadow in DX12, LR232's log
        CHECK(next_slots(10, 0) == 10 && next_slots(10, 10) == 8 && next_slots(10, 8) == 6 && next_slots(10, 6) == 0);
        CHECK(next_slots(8, 0) == 8 && next_slots(8, 8) == 6 && next_slots(6, 0) == 6 && next_slots(6, 6) == 0 && next_slots(12, 12) == 8);
        auto heap = [&](unsigned n) { return rc * n; };
        auto pick = [&](std::uint64_t have) { return choose_ring(10, have, heap); };
        CHECK(pick(rc * 10).slots == 10 && pick(rc * 10).keep && pick(rc * 10 - 1).slots == 8 && pick(rc * 10 - 1).keep);
        CHECK(pick(rc * 7).slots == 6 && pick(rc * 7).keep && pick(rc * 5).slots == 10 && !pick(rc * 5).keep && pick(0).slots == 10 && !pick(0).keep);
        CHECK(pick(rc * 30).slots == 10 && !pick(rc * 30).keep);                    // far too big (the picture shrank): given back
        CHECK(usable(100, 100) && !usable(101, 100) && !usable(0, 100) && usable(1ull << 30, (1ull << 30) + kKeepSlack) && !usable(1ull << 30, (1ull << 30) + kKeepSlack + 1));
    }
    {   // LR235 (RV2): every alignment x every slot count x common pictures, with and without the HUD copy, SDR and 16-bit.
        // The arm's slot is written out here as gpu1_context.cpp builds it from the cards' footprints (last row unpadded).
        const int kbs[] = { 0, 64, 256, 1024, 2048, 4096, 77 };
        const unsigned dims[][2] = { {1280,720},{1366,768},{1600,900},{1920,1080},{1920,1200},{2560,1080},{2560,1440},{2560,1600},{2880,1620},{3440,1440},{3840,1600},{3840,2126},{3840,2160},{5120,1440},{5120,2160} };
        unsigned cases = 0, kept = 0;
        for (auto &d : dims) for (int hud = 0; hud < 2; ++hud) for (unsigned px : { 4u, 8u }) {
            const std::uint64_t w = d[0], h = d[1];
            auto rows = [&](std::uint64_t b) { return (w * b + 255) / 256 * 256 * (h - 1) + w * b; };
            auto up = [](std::uint64_t v) { return (v + 511) / 512 * 512; };
            std::uint64_t slot = 512 + rows(px); slot = up(slot) + rows(4); slot = up(slot) + rows(8); if (hud) slot = up(slot) + rows(px);
            const std::uint64_t est = slot_estimate(w, h, px, true, true, hud != 0);
            CHECK(est >= slot && est - slot < 4096);
            for (int kb : kbs) for (unsigned cfg : { 6u, 8u, 10u, 12u }) for (unsigned got = cfg; got != 0; got = next_slots(cfg, got)) {
                std::uint64_t have = 0, need = 0;
                CHECK(rounded_size(ring_bytes(est, kb, got), MB2, have));           // what the early request got: got <= cfg slots
                const ring_choice c = choose_ring(cfg, have, [&](unsigned n) { return ring_bytes(slot, kb, n); });
                CHECK(c.slots == got && c.keep);                                    // exactly that ring, in exactly that block
                CHECK(rounded_size(ring_bytes(slot, kb, c.slots), MB2, need));
                reservation v; int x = 0; unsigned frees = 0, g = 0; std::size_t b = 0; auto fr = [&](void *, std::size_t) { ++frees; };
                ask a; a.slot = est; a.align_kb = kb; a.cfg = cfg; a.bytes = ring_bytes(est, kb, cfg);
                CHECK(v.begin(a, fr)); (void)v.current(g); CHECK(v.finish(&x, (std::size_t)have, 1, g) == handed::kept);
                CHECK(v.plan() == have); v.decided(c.keep);
                const bool took = v.take(need, b, fr) == &x && frees == 0; CHECK(took);
                ++cases; kept += took;
            }
        }
        CHECK(cases == kept && cases == 15u * 2 * 2 * 7 * (1 + 2 + 3 + 3));
        CHECK(ring_bytes(1000, 77, 6) == ring_bytes(1000, 0, 6) && ring_bytes(0, 0, 6) == 0);
        // The reviewer's case: 10 slots at 2 MB alignment. LR234 asked for 704 MB, chose 8 slots and gave the block back.
        std::uint64_t h10 = 0; CHECK(rounded_size(ring_bytes(slot_estimate(2560, 1440, 4, true, true, true), 2048, 10), MB2, h10) && h10 == 720ull << 20);
    }
    {   // LR235: the ledger. Never over the budget, whoever asks at once; nothing lost.
        ledger l; const std::uint64_t budget = 1000;
        CHECK(l.add(600, budget) && !l.add(401, budget) && l.add(400, budget) && l.load() == 1000 && !l.add(1, budget));
        l.note_peak(); l.sub(600); CHECK(l.load() == 400 && l.peak() == 1000); l.sub(400);
        std::atomic<unsigned> over{ 0 }, ok{ 0 }; std::vector<std::thread> t;
        for (int i = 0; i < 4; ++i) t.emplace_back([&] { for (int k = 0; k < 20000; ++k) if (l.add(400, budget)) { if (l.load() > budget) ++over; ++ok; l.sub(400); } });
        for (auto &q : t) q.join();
        CHECK(over == 0 && ok > 0 && l.load() == 0);
    }
    {   // LR235: asking again
        for (outcome o : { outcome::ok, outcome::no_right, outcome::unsupported, outcome::over_budget, outcome::cancelled }) CHECK(retry_wait(o, 1, 0) == 0);
        unsigned total = 0, rounds = 1; for (unsigned w; (w = retry_wait(outcome::refused, rounds, 0)) != 0; ++rounds) total += w;
        CHECK(rounds == kMaxRounds && total == 7750);
        CHECK(retry_wait(outcome::refused, 1, kMaxAskingMs) == 0 && retry_wait(outcome::low_ram, 2, 0) == 500 && retry_wait(outcome::low_ram, 3, 0) == 0);
        CHECK(from_error(1300) == outcome::no_right && from_error(1314) == outcome::no_right && from_error(87) == outcome::unsupported);
        CHECK(from_error(1450) == outcome::refused && from_error(1455) == outcome::refused && from_error(8) == outcome::refused && from_error(0) == outcome::refused);
        facts f; f.error = 1450; f.asked = 704ull << 20; f.avail = 9000ull << 20; f.live = 1500ull << 20; f.budget = 2048ull << 20; f.ms = 12;
        char a[400]; std::vector<std::string> said;
        for (outcome o : { outcome::no_right, outcome::unsupported, outcome::over_budget, outcome::low_ram, outcome::refused, outcome::cancelled }) {
            describe(o, f, a, sizeof a); for (auto &q : said) CHECK(q != a); said.push_back(a); }
        CHECK(said[4].find("1450") != std::string::npos && said[4].find("704 MB") != std::string::npos && said[4].find("9000 MB free") != std::string::npos && said[4].find("12 ms") != std::string::npos);
        CHECK(said[4].find("not a proven one") != std::string::npos && said[2].find("1500 MB") != std::string::npos);
        f.error = 1455; describe(outcome::refused, f, a, sizeof a); CHECK(std::strstr(a, "2 MB pieces") == nullptr && std::strstr(a, "1455") != nullptr);
    }
    {   // LR236 (RV3): an early block that comes while the arm is there. RoboCop at 2560x1440, every alignment, every slot setting.
        int x = 0; unsigned frees = 0; auto fr = [&](void *, std::size_t) { ++frees; };
        const std::uint64_t slot = 73728512ull;
        for (int kb : { 0, 64, 256, 1024, 2048, 4096 }) for (unsigned cfg : { 8u, 10u, 12u }) {
            auto heap = [&](unsigned n) { return ring_bytes(slot, kb, n); };
            auto pages = [&](unsigned n) { std::uint64_t b = 0; CHECK(rounded_size(heap(n), MB2, b)); return b; };
            ask a; a.slot = slot; a.align_kb = kb; a.cfg = cfg; a.bytes = heap(cfg);
            unsigned long long w = 0; unsigned g = 0; std::size_t got = 0;
            for (unsigned n = cfg; n != 0; n = next_slots(cfg, n)) {   // late full ring, late eight, late six slots: each is used, for a ring of that size
                reservation r; frees = 0;
                CHECK(r.begin(a, fr)); (void)r.current(g); CHECK(r.wanted(g));
                CHECK(!r.settled(1000, kHandoverMs, w) && w == 0 && !r.wanted(g));                  // asked to stop after this call
                CHECK(!r.settled(1016, kHandoverMs, w) && !r.settled(1500, kHandoverMs, w) && w == 500);
                CHECK(r.finish(&x, (std::size_t)pages(n), 1510, g) == handed::kept);
                CHECK(r.settled(1516, kHandoverMs, w) && w == 516);                                 // only now is the ring planned
                const ring_choice c = choose_ring(cfg, r.plan(), heap);
                CHECK(c.slots == n && c.keep); r.decided(c.keep);
                CHECK(r.take(pages(c.slots), got, fr) == &x && got == pages(n) && frees == 0);
            }
            {   // nothing came: the arm goes on at once with the full ring
                reservation r; r.begin(a, fr); (void)r.current(g); CHECK(!r.settled(1000, kHandoverMs, w)); CHECK(r.finish(nullptr, 0, 1100, g) == handed::refused);
                CHECK(r.settled(1116, kHandoverMs, w)); CHECK(choose_ring(cfg, r.plan(), heap).slots == cfg);
            }
            {   // cancelled (the game closes) while the arm looks: the worker frees what it gets
                reservation r; frees = 0; r.begin(a, fr); (void)r.current(g); (void)r.settled(1000, kHandoverMs, w); r.close(fr);
                CHECK(r.finish(&x, (std::size_t)pages(6), 1100, g) == handed::refused && r.settled(1116, kHandoverMs, w) && r.plan() == 0 && frees == 0);
            }
            {   // the picture grows while the arm looks: the small block is kept only if a ring of the new size fits into it
                reservation r; frees = 0; r.begin(a, fr); (void)r.current(g); (void)r.settled(1000, kHandoverMs, w);
                ask big = a; big.slot = slot * 2; big.bytes = ring_bytes(big.slot, kb, cfg);
                CHECK(!r.begin(big, fr)); CHECK(r.finish(&x, (std::size_t)pages(cfg), 1100, g) == handed::kept && r.settled(1116, kHandoverMs, w));
                const ring_choice c = choose_ring(cfg, r.plan(), [&](unsigned n) { return ring_bytes(big.slot, kb, n); });
                CHECK(c.slots == (cfg == 12 ? 6u : cfg) && c.keep == (cfg == 12)); r.decided(c.keep);
                std::uint64_t need = 0; CHECK(rounded_size(ring_bytes(big.slot, kb, c.slots), MB2, need));
                CHECK((r.take(need, got, fr) != nullptr) == c.keep && frees == (c.keep ? 0u : 1u));
            }
            {   // the picture grows after the block came, before the plan: a new request, and the arm looks again from zero
                reservation r; frees = 0; r.begin(a, fr); (void)r.current(g); (void)r.settled(1000, kHandoverMs, w); r.finish(&x, (std::size_t)pages(cfg), 1100, g);
                ask big = a; big.bytes = a.bytes * 2; CHECK(r.begin(big, fr) && frees == 1); (void)r.current(g); CHECK(r.wanted(g));
                CHECK(!r.settled(2900, kHandoverMs, w) && w == 0 && !r.settled(4899, kHandoverMs, w) && r.settled(4900, kHandoverMs, w));
            }
            for (unsigned n = cfg; n != 0; n = next_slots(cfg, n)) {   // LR237: one limit in all. An answer after 2.2 s: the ring asked for its own at 2.0 s, the worker frees the late one, the count is right
                reservation r; ledger l; pending p; frees = 0; r.begin(a, fr); (void)r.current(g); CHECK(l.add(pages(n), 4ull << 30));
                CHECK(!r.settled(1000, kHandoverMs, w) && r.settled(3000, kHandoverMs, w));
                CHECK(choose_ring(cfg, r.plan(), heap).slots == cfg && r.take(pages(cfg), got, fr) == nullptr && l.add(pages(cfg), 4ull << 30));
                CHECK(r.finish(&x, (std::size_t)pages(n), 3200, g) == handed::refused && give_back(&x, (std::size_t)pages(n), l, p, [](void *) { return true; }));
                CHECK(l.load() == pages(cfg) && frees == 0 && p.size() == 0);
            }
            {   // the worker never answers: two seconds, then without it - and what comes after the ring asked for its own is freed by the worker
                reservation r; frees = 0; r.begin(a, fr); (void)r.current(g);
                CHECK(!r.settled(1000, kHandoverMs, w) && !r.settled(2999, kHandoverMs, w) && r.settled(3000, kHandoverMs, w) && w == 2000);
                CHECK(choose_ring(cfg, r.plan(), heap).slots == cfg && r.take(pages(cfg), got, fr) == nullptr);
                CHECK(r.finish(&x, (std::size_t)pages(cfg), 5000, g) == handed::refused && frees == 0);
            }
        }
        { reservation r; unsigned long long w = 0; CHECK(r.settled(1000, kHandoverMs, w) && w == 0); }   // no worker: never a wait
    }
    {   // LR236: the ledger follows what Windows really did
        ledger l; pending p; int x = 0; CHECK(l.add(700, 2000));
        CHECK(!give_back(&x, 700, l, p, [](void *) { return false; }) && l.load() == 700 && p.size() == 1 && p.due());      // refused: still counted, tried again
        CHECK(!l.add(1400, 2000));                                                                                          // and the budget knows
        CHECK(p.tick([&](void *, std::size_t b) { l.sub(b); return true; }) == pending::result::emptied && l.load() == 0);
        CHECK(l.add(700, 2000) && give_back(&x, 700, l, p, [](void *) { return true; }) && l.load() == 0 && p.size() == 0);
        CHECK(give_back(nullptr, 700, l, p, [](void *) { return false; }) && l.load() == 0 && p.size() == 0);
        CHECK(may_ask(0) && may_ask(kMaxAskingMs - 1) && !may_ask(kMaxAskingMs));
    }
    {   // who frees the reserved block
        int x = 0, y = 0; unsigned frees = 0, g = 0; auto fr = [&](void *, std::size_t) { ++frees; }; std::size_t got = 0;
        const std::size_t M = 1u << 20;
        auto want = [](std::uint64_t b) { ask a; a.bytes = b; return a; };
        auto start = [&](reservation &r, std::uint64_t b) { const bool k = r.begin(want(b), fr); (void)r.current(g); return k; };
        { reservation r; CHECK(start(r, 100) && r.busy() && !r.begin(want(100), fr) && r.wanted(g)); CHECK(r.finish(&x, 100, 5, g) == handed::kept && !r.busy()); CHECK(!r.begin(want(100), fr));
          CHECK(r.plan() == 100 && !r.begin(want(500), fr)); CHECK(r.take(95, got, fr) == &x && got == 100 && frees == 0); r.close(fr); CHECK(frees == 0); }      // the usual way
        { reservation r; start(r, 1000 * M); r.finish(&x, 1000 * M, 5, g); CHECK(r.take(40 * M, got, fr) == nullptr && frees == 1); CHECK(r.take(40 * M, got, fr) == nullptr && frees == 1); }   // far too big: given back
        { reservation r; start(r, 1000 * M); r.finish(&x, 1000 * M, 5, g); r.plan(); r.decided(true); CHECK(r.take(40 * M, got, fr) == &x && frees == 1); }        // ... unless the ring was made to fit it
        { reservation r; start(r, 100); r.finish(&x, 100, 5, g); r.plan(); r.decided(true); CHECK(r.take(101, got, fr) == nullptr && frees == 2); }                 // never a block that is too small
        frees = 0;
        { reservation r; start(r, 100); CHECK(r.plan() == 0 && !r.wanted(g) && r.finish(&x, 100, 5, g) == handed::kept); CHECK(r.take(95, got, fr) == &x && frees == 0); }   // LR235: came while the ring was planned: used
        { reservation r; start(r, 100); r.plan(); CHECK(r.take(95, got, fr) == nullptr && r.finish(&x, 100, 5, g) == handed::refused); r.close(fr); CHECK(frees == 0); }      // came after the ring asked for its own: the worker frees
        { reservation r; start(r, 100); r.close(fr); CHECK(!r.wanted(g) && r.finish(&x, 100, 5, g) == handed::refused && !r.begin(want(100), fr)); CHECK(frees == 0); }       // the game closed meanwhile
        { reservation r; start(r, 100); r.finish(&x, 100, 5, g); CHECK(start(r, 300) && frees == 1); CHECK(r.finish(&y, 300, 6, g) == handed::kept); r.close(fr); CHECK(frees == 2); }   // the picture grew
        frees = 0;
        { reservation r; start(r, 100); const unsigned g0 = g; ask big = want(300); big.cfg = 7; CHECK(!r.begin(big, fr) && !r.wanted(g0));                                    // LR235: it grew while the worker was asking
          CHECK(r.finish(&x, 100, 5, g0) == handed::again && r.busy()); CHECK(r.current(g).cfg == 7 && r.wanted(g)); CHECK(!r.begin(want(200), fr) && r.wanted(g));
          CHECK(r.finish(&y, 300, 6, g) == handed::kept && r.plan() == 300 && frees == 0); r.close(fr); CHECK(frees == 1); }
        frees = 0;
        { reservation r; start(r, 100); r.finish(&x, 100, 1000, g); CHECK(!r.expire(2000, 300000, fr) && r.expire(301000, 300000, fr) && frees == 1 && !r.expire(900000, 300000, fr) && !r.begin(want(100), fr)); }
        { reservation r; start(r, 100); r.finish(&x, 100, 1000, g); r.plan(); CHECK(!r.expire(900000, 300000, fr)); CHECK(r.discard(fr) && frees == 2 && !r.discard(fr)); r.close(fr); CHECK(frees == 2); }   // LR235: large pages given up
        { reservation r; start(r, 100); CHECK(!r.discard(fr) && r.finish(&x, 100, 1, g) == handed::refused); }
        { reservation r; r.close(fr); CHECK(!r.begin(want(100), fr)); r.reopen(); CHECK(start(r, 100)); r.close(fr); r.reopen(); CHECK(r.finish(&x, 100, 1, g) == handed::refused); }   // LR229: open again, but not under a running worker
        { reservation r; CHECK(start(r, 100) && r.finish(nullptr, 0, 0, g) == handed::refused && start(r, 100)); r.not_started(); CHECK(!r.busy() && start(r, 100)); }           // nothing to be had: may be asked again
        for (int i = 0; i < 300; ++i) {   // LR235: worker, resize, arm and close at once - every block is freed or taken exactly once
            reservation r; ledger l; std::atomic<int> made{ 0 }, gone{ 0 }; auto fz = [&](void *, std::size_t b) { ++gone; l.sub(b); };
            (void)r.begin(want(100), fz);
            std::thread w([&] { for (;;) { unsigned q = 0; const ask a = r.current(q); const bool k = r.wanted(q) && l.add(a.bytes, 1000); if (k) ++made;
                const handed e = r.finish(k ? &x : nullptr, (std::size_t)a.bytes, 1, q); if (k && e != handed::kept) { ++gone; l.sub(a.bytes); } if (e != handed::again) return; } });
            std::thread z([&] { (void)r.begin(want(200), fz); if (i % 2) std::this_thread::yield(); });
            std::thread t([&] { (void)r.plan(); r.decided(i % 3 == 0); std::size_t b = 0; if (r.take(90, b, fz) != nullptr) { ++gone; l.sub(b); } });
            z.join(); t.join(); r.close(fz); w.join();
            if (made != gone || l.load() != 0) { CHECK(made == gone && l.load() == 0); break; }
        }
    }
    std::printf("lp_policy: %u checks, %u failed\n", checks, fails);
    return fails ? 1 : 0;
}
