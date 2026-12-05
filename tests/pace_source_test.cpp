// pace_source_test.cpp - PS2 (LR156-psc2): the hand-off timing split.
#include "pace_source.hpp"
#include <cstdio>
#include <string>

using namespace mgpu::pace_source;

static int fail = 0;
static void check(bool ok, const char *what) { std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what); if (!ok) ++fail; }

// 240 groups at 42 fps; the game, the transfer or the neural stage is 3 ms late
// on every 6th group (the next one back on time).
static std::vector<sample> make(int who)
{
    std::vector<sample> v;
    const double step = 1000.0 / 42.0;
    for (int i = 0; i < 240; ++i)
    {
        const bool bump = (i % 6) == 3;
        const double cap = 1000.0 + i * step + ((who == 0 && bump) ? 3.0 : 0.0);
        const double tr = 1.5 + ((who == 1 && bump) ? 3.0 : 0.0);
        const double nr = 9.0 + ((who == 2 && bump) ? 3.0 : 0.0);
        v.push_back({ cap, cap + tr, cap + tr + nr });
    }
    return v;
}

int main()
{
    {
        std::vector<sample> v;
        for (int i = 0; i < 100; ++i) { const double c = i * 23.8; v.push_back({ c, c + 1.5, c + 10.0 }); }
        const report r = analyse(v);
        check(r.c.late == 0, "even frames: no late hand-off");
        check(r.gaps == 99 && std::fabs(r.hand_gap.mean - 23.8) < 1e-6, "even frames: gap 23.8 ms");
        check(r.hand_gap.within1 > 99.9, "even frames: all within 1 ms");
    }
    const char *name[3] = { "game", "transfer", "neural" };
    for (int who = 0; who < 3; ++who)
    {
        const report r = analyse(make(who));
        char l[120];
        std::snprintf(l, sizeof l, "%s late every 6th: 40 late hand-offs found (%u)", name[who], r.c.late);
        check(r.c.late == 40u, l);
        const unsigned got = who == 0 ? r.c.game : who == 1 ? r.c.transfer : r.c.neural;
        std::snprintf(l, sizeof l, "%s late every 6th: put down to the %s (%u of %u)", name[who], name[who], got, r.c.late);
        check(got == r.c.late, l);
        std::snprintf(l, sizeof l, "%s late every 6th: repeats every 6 groups (lag %u, r %.2f)", name[who], r.best_lag, r.best_r);
        check(r.best_lag == 6u && r.best_r > 0.5, l);
        const double rr = who == 0 ? r.game_r : who == 1 ? r.transfer_r : r.neural_r;
        std::snprintf(l, sizeof l, "%s late every 6th: that stage repeats at lag 6 too (r %.2f)", name[who], rr);
        check(rr > 0.5, l);
    }
    {
        std::vector<sample> v = make(0);
        v[100].t0_ms += 150.0;   // a hitch: both gaps around it are left out
        for (size_t i = 101; i < v.size(); ++i) { v[i].cap_ms += 150.0; v[i].seen_ms += 150.0; v[i].t0_ms += 150.0; }
        const report r = analyse(v);
        check(r.gaps < 239u, "a 150 ms hitch is left out of the gaps");
    }
    {
        // psc3: slot 4 of a 6-slot ring is 3 ms slower in the neural stage - every late
        // hand-off is on slot 4 and its mean neural time is 3 ms over the rest
        std::vector<sample> v;
        const double step = 1000.0 / 42.0;
        for (int i = 0; i < 240; ++i)
        {
            const int sl = i % 6;
            const double cap = 1000.0 + i * step, nr = 9.0 + (sl == 4 ? 3.0 : 0.0);
            sample x{ cap, cap + 1.5, cap + 1.5 + nr }; x.slot = sl;
            v.push_back(x);
        }
        const report r = analyse(v);
        check(r.slots == 6, "six slots seen");
        check(r.slot[4].late == r.c.late && r.c.late == 40u, "a slow slot: every late hand-off is on it");
        check(std::fabs(r.slot[4].neural / r.slot[4].n - r.slot[1].neural / r.slot[1].n - 3.0) < 1e-6,
              "a slow slot: its neural mean is 3 ms over another's");
        char l[600]; format_slots(l, sizeof l, r);
        check(std::string(l).find("slot 4: 40 frames, late 40") != std::string::npos, "format_slots names it");
        // the same 3 ms every 6th group but moving round 7 slots: spread over them
        std::vector<sample> u;
        for (int i = 0; i < 252; ++i)
        {
            const double cap = 1000.0 + i * step, nr = 9.0 + ((i % 6) == 4 ? 3.0 : 0.0);
            sample x{ cap, cap + 1.5, cap + 1.5 + nr }; x.slot = i % 7;
            u.push_back(x);
        }
        const report q = analyse(u);
        unsigned most = 0;
        for (int k = 0; k < q.slots; ++k) if (q.slot[k].late > most) most = q.slot[k].late;
        check(q.c.late >= 40u && most * 3u < q.c.late, "a load or phase effect: the late ones spread over the slots");
    }
    {
        // psc4: slot 0's extra time is on the GPU - the split shows it there, not in wait or record
        std::vector<sample> v;
        const double step = 1000.0 / 42.0;
        for (int i = 0; i < 240; ++i)
        {
            const int sl = i % 6;
            const double cap = 1000.0 + i * step, seen = cap + 28.5, start = seen + 2.0, rec = start + 1.5;
            const double t0 = rec + 30.0 + (sl == 0 ? 8.0 : 0.0);
            sample x{ cap, seen, t0 }; x.slot = sl; x.start_ms = start; x.rec_ms = rec;
            v.push_back(x);
        }
        const report r = analyse(v);
        const slot_stats &a = r.slot[0], &b = r.slot[3];
        check(a.nsplit == 40u && std::fabs(a.gpu / a.nsplit - b.gpu / b.nsplit - 8.0) < 1e-6, "split: slot 0's 8 ms is on the GPU");
        check(std::fabs(a.wait / a.nsplit - 2.0) < 1e-6 && std::fabs(a.record / a.nsplit - 1.5) < 1e-6, "split: wait and record unchanged");
        char l[1200]; format_slots(l, sizeof l, r);
        check(std::string(l).find("(wait 2.00, record 1.50, GPU + frame gen 38.00)") != std::string::npos, "split: named in the line");
        // a stamp out of order is left out of the split, not the slot
        sample bad{ 0.0, 1.0, 5.0 }; bad.slot = 1; bad.start_ms = 4.0; bad.rec_ms = 3.0;
        const report q = analyse({ bad });
        check(q.slot[1].n == 1u && q.slot[1].nsplit == 0u, "split: an out-of-order stamp is not used");
    }
    {
        const report r = analyse({});
        check(r.groups == 0 && r.c.late == 0 && r.best_lag == 2u, "no groups: nothing found, no crash");
    }
    std::printf("pace_source_test: %s\n", fail ? "FAILED" : "all passed");
    return fail ? 1 : 0;
}
