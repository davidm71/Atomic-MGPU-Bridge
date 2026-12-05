// LR137 (DR9): evenness-driven NR resolution - decision logic.
#include "dr9.hpp"
#include <cstdio>

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace mgpu::dr9;

int main()
{
    const params p;
    // 1. Even readings: nothing happens; one uneven reading alone: nothing.
    {
        ctl c;
        decision d = c.on_reading(1, 0.85, 0, 820, 500, 2.0, p);
        CHECK(d.what == act::none && d.next == 820);
        d = c.on_reading(2, 0.50, 1, 820, 500, 4.0, p);
        CHECK(d.what == act::none);
        // The same reading twice is not acted on twice.
        d = c.on_reading(2, 0.50, 2, 820, 500, 4.0, p);
        CHECK(d.what == act::none);
    }
    // 2. Two uneven in a row: down 2 points; then settle before the next step.
    {
        ctl c;
        (void)c.on_reading(1, 0.50, 1, 820, 500, 2.0, p);
        decision d = c.on_reading(2, 0.48, 2, 820, 500, 4.0, p);
        CHECK(d.what == act::down && d.next == 800 && c.start == 820);
        d = c.on_reading(3, 0.49, 3, 800, 500, 6.0, p);   // settle reading
        CHECK(d.what == act::none);
        d = c.on_reading(4, 0.47, 4, 800, 500, 8.0, p);   // one at the new scale
        CHECK(d.what == act::none);
        d = c.on_reading(5, 0.60, 5, 800, 500, 10.0, p);  // two: judge - +12 points helped, still bad: step
        CHECK(d.what == act::down && d.next == 780 && d.noeff == 0);
        // Even again at 78%+: streak over.
        d = c.on_reading(6, 0.80, 0, 780, 500, 12.0, p);
        CHECK(d.what == act::none && !c.stepped);
    }
    // 3. Steps that do not help: three, then restore to the start and hold.
    {
        ctl c;
        int cur = 820;
        unsigned seq = 0;
        double t = 0.0;
        int downs = 0;
        decision d;
        for (int k = 0; k < 40; ++k)
        {
            ++seq; t += 2.0;
            d = c.on_reading(seq, 0.45, (int)seq, cur, 500, t, p);
            if (d.what == act::down) { cur = d.next; ++downs; }
            if (d.what == act::restore) break;
        }
        CHECK(d.what == act::restore && d.next == 820 && downs == 3);
        CHECK(c.restores == 1 && c.hold_until > t);
        // Held: no steps for 5 minutes, however bad.
        cur = d.next;
        d = c.on_reading(++seq, 0.40, 9, cur, 500, t + 10.0, p);
        CHECK(d.what == act::held && d.next == cur);
        d = c.on_reading(++seq, 0.40, 9, cur, 500, t + 301.0, p);
        CHECK(d.what == act::down);
    }
    // 4. Floor: never under 60% (or the user's lower limit if higher).
    {
        ctl c;
        decision d = c.on_reading(1, 0.40, 2, 610, 500, 2.0, p);
        CHECK(d.what == act::down && d.next == 600);
        ctl e;
        d = e.on_reading(1, 0.40, 2, 600, 500, 2.0, p);
        CHECK(d.what == act::at_floor && d.next == 600);
        ctl f;
        d = f.on_reading(1, 0.40, 2, 700, 690, 2.0, p);
        CHECK(d.what == act::down && d.next == 690);
    }
    // 5. Steps up: need three even readings; after a step down, the new scale is a
    //    ceiling for 2 minutes; without readings DR9 does not block.
    {
        ctl c;
        CHECK(c.may_up(840, 0, false, 0.0, p));
        CHECK(!c.may_up(840, 2, true, 0.0, p));
        CHECK(c.may_up(840, 3, true, 0.0, p));
        (void)c.on_reading(1, 0.50, 2, 820, 500, 10.0, p);   // down to 80
        CHECK(!c.may_up(820, 5, true, 60.0, p));            // back to the bad scale: not yet
        CHECK(c.may_up(800, 5, true, 60.0, p));
        CHECK(c.may_up(820, 5, true, 131.0, p));            // 2 minutes on
    }
    // 6. A random spike reading in otherwise even play never moves anything on
    //    its own (spikes are already removed from readings; one bad reading is not two).
    {
        ctl c;
        unsigned seq = 0;
        int moves = 0;
        for (int k = 0; k < 100; ++k)
        {
            const bool spike = (k % 17) == 5;
            const double v = spike ? 0.40 : 0.82;
            const decision d = c.on_reading(++seq, v, spike ? 1 : 0, 820, 500, 2.0 * k, p);
            if (d.what != act::none) ++moves;
        }
        CHECK(moves == 0);
    }
    // 7. LR139: at the floor, the step that got there is judged once - repeated uneven
    //    readings there do not pile up "did not help" counts and force a restore.
    {
        ctl c;
        decision d = c.on_reading(1, 0.50, 2, 620, 500, 2.0, p);   // 62 -> 60 (the floor)
        CHECK(d.what == act::down && d.next == 600);
        unsigned seq = 1;
        int restores = 0, floors = 0;
        for (int k = 0; k < 30; ++k)
        {
            d = c.on_reading(++seq, 0.50, 3 + k, 600, 500, 4.0 + 2.0 * k, p);
            if (d.what == act::restore) ++restores;
            if (d.what == act::at_floor) ++floors;
        }
        CHECK(restores == 0 && floors > 20 && c.noeff == 1);
    }
    // 8. LR139: each step is still judged - two steps that did not help, then the floor:
    //    noeff stays 2 (no restore), however long it stays uneven there.
    {
        ctl c;
        int cur = 640;   // 64 -> 62 -> 60: two steps, then the floor
        unsigned seq = 0;
        int restores = 0;
        decision d;
        for (int k = 0; k < 40; ++k)
        {
            ++seq;
            d = c.on_reading(seq, 0.45, (int)seq, cur, 500, 2.0 * (double)seq, p);
            if (d.what == act::down) cur = d.next;
            if (d.what == act::restore) ++restores;
        }
        CHECK(cur == 600 && restores == 0 && c.noeff == 2);
    }
    std::printf("dr9_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
