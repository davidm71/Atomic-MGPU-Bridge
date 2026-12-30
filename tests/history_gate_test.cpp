// LR260 (HG1): when DLSS 5 starts afresh.
#include "history_gate.hpp"
#include "nr_interval.hpp"
#include <cstdio>
#include <functional>
#include <random>
using namespace mgpu::history_gate;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
struct out { int afresh_new = 0, afresh = 0; int first_new = -1, last_new = -1; };
// calls(i): how often the game's DLSS ran in frame i; flag(i): its reset flag; taken(i): does the bridge use frame i?
static out run(int n, int mode, std::function<int(int)> calls, std::function<bool(int)> flag, std::function<bool(int)> taken, bool have = true)
{
    gate g; follower f; out o; unsigned long long ev = 0;
    for (int i = 0; i < n; ++i)
    {
        const int c = calls(i); ev += (unsigned long long)c;
        const stamp s = g.frame(have, ev, flag(i));
        if (!taken(i)) continue;
        const auto a = f.next(mode, s);
        if (a == follower::afresh_new) { ++o.afresh_new; if (o.first_new < 0) o.first_new = i; o.last_new = i; }
        if (a != follower::keep) ++o.afresh;
    }
    return o;
}
int main()
{
    const auto no = [](int) { return false; }; const auto all = [](int) { return true; }; const auto one = [](int) { return 1; };
    CHECK(run(5000, 1, one, no, all).afresh == 0);                                                     // play: never
    const auto load = [](int i) { return i >= 1000 && i < 1200 ? 0 : 1; };
    { const out o = run(3000, 1, load, no, all); CHECK(o.afresh_new == 2); CHECK(o.first_new == 1002); CHECK(o.last_new == 1200); CHECK(o.afresh == 199); }
    { const out o = run(3000, 2, load, no, all); CHECK(o.afresh_new == 2); CHECK(o.afresh == 2); CHECK(o.last_new == 1200); }
    CHECK(run(3000, 0, load, no, all).afresh == 0);
    for (int skip = 2; skip <= 7; ++skip) for (int ph = 0; ph < skip; ++ph)                             // the bridge leaves frames out: not one fresh start is lost
    {
        const auto some = [=](int i) { return i % skip == ph; };
        const out o = run(3000, 2, load, no, some); CHECK(o.afresh_new == 2); CHECK(o.last_new >= 1200 && o.last_new < 1200 + skip);
        const out c = run(3000, 2, one, [](int i) { return i == 777; }, some); CHECK(c.afresh_new == 1); CHECK(c.first_new >= 777 && c.first_new < 777 + skip);
    }
    for (unsigned s = 0; s < 50; ++s)                                                                   // calls that slip into the next frame: nothing
    {
        std::mt19937 r(s); int owed = 0;
        const out o = run(20000, 1, [&](int) { ++owed; if (r() % 5 == 0 && owed < 3) return 0; const int c = owed; owed = 0; return c; }, no, all); CHECK(o.afresh == 0);
    }
    CHECK(run(5000, 1, [](int) { return 0; }, no, all).afresh == 0);                                    // DLSS never ran (TAA)
    CHECK(run(5000, 1, load, no, all, false).afresh == 0);                                              // no table at all
    { const out o = run(20000, 1, [](int i) { return i < 1000 ? 1 : 0; }, no, all); CHECK(o.afresh_new == 1); CHECK(o.afresh <= 3601); }   // DLSS switched off for good: history comes back
    { const out o = run(20000, 1, one, all, all); CHECK(o.afresh_new <= 30); }                          // "new scene" every frame: not believed
    { const out o = run(20000, 1, one, [](int i) { return i > 100 && i % 500 == 0; }, all); CHECK(o.afresh_new == 39); }
    { const out o = run(60000, 1, [](int i) { return i % 10 < 5 || i < 100 ? 1 : 0; }, no, all); CHECK(o.afresh_new <= 30); }   // runs every other moment: given up
    { gate g; follower f; unsigned long long e = 0; for (int i = 0; i < 500; ++i) f.next(0, g.frame(true, i < 300 ? ++e : e, false)); CHECK(f.next(2, g.frame(true, e, false)) == follower::keep); }
    for (unsigned e : { 0u, 1u, 77u, 500000u }) for (unsigned w = 0; w < 4; ++w) for (int st = 0; st < 2; ++st)
    { const stamp s = stamp::of(e, (why)w, st != 0); CHECK(s.epoch() == e && s.reason() == (why)w && s.stopped() == (st != 0)); }
    // LR261: NrInterval while DLSS is stopped for 900 frames - with the vectors gone nothing is ever reused, so nothing is lost
    for (int n = 1; n <= 3; ++n) for (int mv = 0; mv < 2; ++mv)
    {
        cost c;
        for (int i = 0; i < 900; ++i) c.frame(1000 + i, 1, [&](unsigned k, unsigned long long age) { mgpu::nr_interval::in q; q.interval = n; q.nr_on = q.plain_path = q.hist_ok = true; q.mv_ok = mv != 0; q.reused_since_nr = k; q.age = age; return mgpu::nr_interval::reuse(q); });
        printf("NrInterval=%d, vectors %s: neural on %u of 900 frames without the gate, 900 with HistoryGate=1\n", n, mv ? "still there" : "gone", 900 - c.extra);
        CHECK(c.stopped == 900u); CHECK(c.extra == (mv ? (unsigned)(900 * (n - 1) / n) : 0u));
    }
    // LR264: the bridge takes only every `gap`th game frame. Against a run without the gate, frame by frame (nr_interval's own rules)
    for (int n = 2; n <= 3; ++n) for (int gap = 1; gap <= 7; ++gap)
    {
        cost c; unsigned truth = 0, r = 0, old = 0, ok_ = 0; unsigned long long kept = 1000 - gap;
        auto reuse = [&](unsigned k, unsigned long long age) { mgpu::nr_interval::in q; q.interval = n; q.nr_on = q.plain_path = q.hist_ok = q.mv_ok = true; q.reused_since_nr = k; q.age = age; return mgpu::nr_interval::reuse(q); };
        for (int i = 0; i < 900; ++i)
        {
            const unsigned long long now = 1000ull + (unsigned long long)i * gap;
            c.frame(now, gap, reuse);
            if (reuse(r, now - kept)) { ++truth; ++r; } else { r = 0; kept = now; }
            if (reuse(ok_, gap)) { ++old; ++ok_; } else ok_ = 0;          // LR261's count
        }
        if (n == 3) printf("NrInterval=3, every %d. game frame: %u extra (LR263 said %u)\n", gap, c.extra, old);
        CHECK(c.extra == truth); if (n == 3 && gap >= 4 && gap <= 6) CHECK(old > truth);
    }
    printf("history_gate_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
