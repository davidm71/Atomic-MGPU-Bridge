// LR262 (CG1): two copies recorded at the same moment on two threads - the old gate drops some, the new one none.
#include "copy_gate.hpp"
#include <atomic>
#include <cstdio>
#include <thread>
static int bad = 0, n = 0;
static void ok(bool c, const char *w) { ++n; if (!c) { ++bad; printf("FAIL %s\n", w); } }
static void work(int us) { const auto t = std::chrono::steady_clock::now(); while (std::chrono::steady_clock::now() - t < std::chrono::microseconds(us)) _mm_pause(); }
template <class A> static void pairs(int frames, A a)
{
    std::atomic<int> f{0}, d{0};
    auto run = [&](int who) { for (int i = 1; i <= frames; ++i) { if (who == 0) { while (d.load() != i - 1) std::this_thread::yield(); f.store(i); } else while (f.load() != i) _mm_pause(); a(who); if (who == 1) d.store(i); else while (d.load() != i) std::this_thread::yield(); } };
    std::thread x(run, 0), y(run, 1); x.join(); y.join();
}
int main()
{
    std::mutex old; std::atomic<int> lost{0};
    pairs(2000, [&](int) { std::unique_lock<std::mutex> l(old, std::try_to_lock); if (!l.owns_lock()) { ++lost; return; } work(10); });
    printf("old gate: %d of 2000 frames lost a copy\n", lost.load());   // for comparison only: on one busy core the two threads never meet
    mgpu::copy_gate::gate g; lost = 0;
    pairs(2000, [&](int) { auto l = mgpu::copy_gate::enter(g); if (!l.owns_lock()) { ++lost; return; } work(10); });
    printf("new gate: %d of 2000 frames lost a copy\n", lost.load()); ok(lost == 0, "the new gate loses none");

    // An owner that frees the memory: never while a copy is inside, and no copy after it.
    std::atomic<bool> live{true}; std::atomic<int> inside{0}, wrong{0}, done{0};
    auto copier = [&] { while (!done) { auto l = mgpu::copy_gate::enter(g); if (!l.owns_lock() || !live) continue; ++inside; if (!live) ++wrong; work(3); if (!live) ++wrong; --inside; } };
    std::thread a(copier), b(copier);
    for (int i = 0; i < 300; ++i) { work(50); { std::lock_guard<mgpu::copy_gate::gate> l(g); if (inside != 0) ++wrong; live = false; work(5); if (inside != 0) ++wrong; live = true; } }
    done = 1; a.join(); b.join(); ok(wrong == 0, "the owner is alone");

    // An owner that keeps it: the copy gives up, soon.
    std::lock_guard<mgpu::copy_gate::gate> keep(g); double worst = 0; bool got = false;
    std::thread c([&] { for (int i = 0; i < 50; ++i) { const auto t = std::chrono::steady_clock::now(); auto l = mgpu::copy_gate::enter(g); got = got || l.owns_lock(); const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count(); if (i == 0 || us < worst) worst = us; } }); c.join();
    ok(!got, "no copy while owned"); ok(worst >= 45 && worst < 200, "gives up after about 50 us");
    printf("copy_gate: %d checks, %d failed\n", n, bad); return bad != 0;
}
