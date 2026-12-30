// LR264 (LM1): a copy that arrives at the very moment the next slot is handed over.
#include "lane_mark.hpp"
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
using namespace mgpu::lane_mark;
static int bad = 0, n = 0;
static void ok(bool c, const char *w) { ++n; if (!c) { ++bad; printf("FAIL %s\n", w); } }
constexpr unsigned R = 6;
struct turn { std::mutex m; std::condition_variable c; int t = 0; void to(int k) { { std::lock_guard<std::mutex> l(m); t = k; } c.notify_all(); } void wait(int k) { std::unique_lock<std::mutex> l(m); c.wait(l, [&] { return t >= k; }); } };
int main()
{
    int lost_old = 0, lost_new = 0, early = 0;
    for (u64 f = 1; f <= 200; ++f)
    {
        {   // LR263: number first, wipe after - the copy runs exactly in between
            std::atomic<u64> produced{f - 1}; std::atomic<unsigned char> valid[R] = {}; const unsigned next = unsigned(f % R); valid[next] = 1; turn t;
            std::thread game([&] { t.wait(1); const u64 want = produced.load(std::memory_order_acquire) + 1; valid[(want - 1) % R] = 1; t.to(2); });
            produced.store(f, std::memory_order_release); t.to(1); t.wait(2); valid[next].store(0); game.join();
            lost_old += valid[next] == 0;
        }
        {   // LR264: a copy in the same gap still belongs to the frame before, one right after the number to the new one
            std::atomic<u64> produced{f - 1}; lane<R> v, h; const unsigned next = unsigned(f % R); if (f > R) v.mark(next, f + 1 - R); turn t;
            std::thread game([&] {
                t.wait(1); u64 want = produced.load(std::memory_order_acquire) + 1; early += want != f; v.mark(unsigned((want - 1) % R), want); t.to(2);
                while ((want = produced.load(std::memory_order_acquire) + 1) == f) std::this_thread::yield();
                v.mark(unsigned((want - 1) % R), want); h.mark(unsigned((want - 1) % R), want); });
            hand_over(produced, f, next, v, h, [&] { t.to(1); t.wait(2); }); game.join();
            lost_new += !v.holds(next, f + 1) || !h.holds(next, f + 1);
            ok(v.holds(unsigned((f - 1) % R), f), "the copy in the gap stays with its own frame");
        }
    }
    printf("copies wiped: %d of 200 before, %d of 200 now\n", lost_old, lost_new);
    ok(lost_old == 200, "the old order loses the copy (the defect)"); ok(lost_new == 0, "the new order loses none"); ok(early == 0, "never a number before the wipe");

    lane<R> v; ok(v.mark(2, 9), "first"); ok(!v.mark(2, 9), "counted once"); ok(v.holds(2, 9) && !v.holds(2, 15) && !v.holds(2, 3) && !v.holds(2, 0), "only its own frame");
    ok(v.mark(2, 15), "the next round"); ok(!v.mark(2, 9) && v.holds(2, 15), "a late copy of an old frame takes nothing away");
    v.wipe(2); ok(!v.holds(2, 15), "wiped"); v.mark(2, 9); ok(!v.holds(2, 15), "and a late one claims nothing");

    // freely running: every frame's copy is made after the number and before the frame's own end
    std::atomic<u64> produced{0}, copied{0}; lane<R> a, b; int lost = 0;
    std::thread game([&] { for (u64 f = 1; f <= 50000; ++f) { while (produced.load(std::memory_order_acquire) + 1 < f) std::this_thread::yield(); a.mark(unsigned((f - 1) % R), f); b.mark(unsigned((f - 1) % R), f); copied.store(f, std::memory_order_release); } });
    for (u64 f = 1; f <= 50000; ++f) { while (copied.load(std::memory_order_acquire) < f) std::this_thread::yield(); const unsigned s = unsigned((f - 1) % R); lost += !a.holds(s, f) || !b.holds(s, f); hand_over(produced, f, unsigned(f % R), a, b); }
    game.join(); ok(lost == 0, "50000 frames, none lost");
    printf("lane_mark_test: %d checks, %d failed\n", n, bad); return bad != 0;
}
