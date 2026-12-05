// copy_after_draw_test.cpp - CAD1 (LR153): when a new game frame's copy may start.
#include "copy_after_draw.hpp"
#include <cstdio>

using namespace mgpu::copy_after_draw;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    const long long now = 1000000, win = 1500, end = now + 2000;   // microsecond-like units

    // A drawing on the GPU wins, whatever is due.
    CHECK(decide(10, 9, 0, now, end, win) == start::after_running);
    CHECK(decide(10, 9, now + 500, now, end, win) == start::after_running);
    // Finished drawing, nothing due: copy now.
    CHECK(decide(10, 10, 0, now, end, win) == start::now);
    CHECK(decide(10, 11, 0, now, end, win) == start::now);
    // No drawing yet at all.
    CHECK(decide(0, 0, 0, now, end, win) == start::now);
    CHECK(decide(0, 0, now + 100, now, end, win) == start::after_next);
    // Next drawing due inside the window and before the limit: wait for it.
    CHECK(decide(10, 10, now + 1000, now, end, win) == start::after_next);
    CHECK(decide(10, 10, now + 1500, now, end, win) == start::after_next);   // edge of the window
    CHECK(decide(10, 10, now, now, end, win) == start::after_next);          // due now
    CHECK(decide(10, 10, now - 200, now, end, win) == start::after_next);    // a little late, still coming
    // Outside the window, or past the limit: copy now.
    CHECK(decide(10, 10, now + 1501, now, end, win) == start::now);
    CHECK(decide(10, 10, now + 1000, now, now + 900, win) == start::now);
    CHECK(decide(10, 10, now + 1000, now, end, 0) == start::now);            // window 0: only running drawings
    // A removed device's fence reads all ones: never "running".
    CHECK(decide(10, ~0ull, 0, now, end, win) == start::now);

    // Room: 42 fps (23.8 ms), copy 8.5, list 10 -> 2.3 ms of room, under a 2 ms cap.
    CHECK(allowed_ms(2.0, 23.8, 8.5, 10.0) == 2.0);
    CHECK(allowed_ms(2.0, 23.8, 8.5, 11.0) > 1.29 && allowed_ms(2.0, 23.8, 8.5, 11.0) < 1.31);
    // No room at all: 0, never negative.
    CHECK(allowed_ms(2.0, 16.7, 8.5, 10.0) == 0.0);
    // Unknown interval or list time: the cap.
    CHECK(allowed_ms(2.0, 0.0, 8.5, 10.0) == 2.0);
    CHECK(allowed_ms(2.0, 23.8, 0.0, 0.0) == 2.0);
    CHECK(allowed_ms(6.0, 23.8, 8.5, 5.0, 3.0) > 6.0 - 1e-9 && allowed_ms(6.0, 23.8, 8.5, 5.0, 3.0) < 6.0 + 1e-9);
    CHECK(allowed_ms(6.0, 23.8, 8.5, 9.0, 3.0) > 3.29 && allowed_ms(6.0, 23.8, 8.5, 9.0, 3.0) < 3.31);

    std::printf("copy_after_draw_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
