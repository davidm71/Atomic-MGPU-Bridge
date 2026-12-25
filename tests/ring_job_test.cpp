// RB1: g++ -std=c++17 -Isrc -pthread -fsanitize=thread tests/ring_job_test.cpp
#include "ring_job.hpp"
#include <cstdio>
#include <memory>
#include <thread>
#include <random>
using namespace mgpu::ringjob;
static int bad = 0;
#define CHECK(x) do { if (!(x)) { ++bad; std::printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

int main()
{
    // Every ring made is freed or used exactly once, whoever wins the race.
    std::atomic<int> made{0}, freed{0};
    int used = 0, stolen = 0, own = 0;
    std::mt19937 rng(7);
    for (int i = 0; i < 6000; ++i)
    {
        auto j = std::make_shared<slot<int *>>();
        const unsigned a = rng() % 300, b = rng() % 300, how = rng() % 3;
        std::atomic<bool> late{false};
        std::thread w([j, a, &made, &freed, &own] {
            for (volatile unsigned k = 0; k < a * 20; ++k) if (j->stop.load()) break;
            int *p = new int(1); ++made;
            if (!j->publish(p)) { delete p; ++freed; }
            j->finish();
        });
        for (volatile unsigned k = 0; k < b * 20; ++k) {}
        int *r = nullptr;
        if (how == 0) { while (!j->ready()) std::this_thread::yield(); CHECK(j->take(r)); CHECK(!j->take(r)); ++used; }
        else if (how == 1) { if (j->cancel(r)) ++stolen; }
        else { if (j->take(r)) ++used; else if (j->cancel(r)) ++stolen; }
        if (r) { delete r; ++freed; }
        CHECK(j->wait_finished(5000));
        int *z = nullptr; CHECK(!j->cancel(z)); CHECK(z == nullptr);
        w.join();
    }
    CHECK(made == freed);
    std::printf("made %d freed %d used %d taken back at cancel %d\n", (int)made, (int)freed, used, stolen);
    slot<int> never; CHECK(!never.wait_finished(20));

    CHECK(decide(false, false, false, false, 0) == step::foreground);   // key off: as before
    CHECK(decide(true, false, false, false, 0) == step::start);
    CHECK(decide(true, true, false, false, 1) == step::wait);
    CHECK(decide(true, true, true, true, 1) == step::adopt);
    CHECK(decide(true, true, true, false, 1) == step::replace);
    CHECK(decide(true, true, true, false, MAX_STARTS) == step::foreground);
    CHECK(decide(true, false, false, false, MAX_STARTS) == step::foreground);
    key k; k.device = &k; k.heap = 5; key l = k; CHECK(k == l);
    l.copy = 1; CHECK(!(k == l)); l = k; l.slots = 1; CHECK(!(k == l)); l = k; l.device = nullptr; CHECK(!(k == l));
    // RB2: the lab's 2026-12-23 numbers - 2.3 ms asleep, 0.68 ms awake
    { wake w; for (int i = 0; i < 160; ++i) w.add(2.33 + (i % 5) * 0.02); CHECK(!w.awake());
      for (int i = 0; i < 4; ++i) w.add(0.68); CHECK(!w.awake()); w.add(0.68); w.add(0.67); CHECK(w.awake()); CHECK(w.first() > 2.3 && w.last() < 0.7); }
    { wake w; for (int i = 0; i < 200; ++i) w.add(i % 9 == 0 ? 5.0 : 0.68); CHECK(!w.awake()); }   // awake from the start, with spikes
    // LR221: the 16:59 log - 2.86 asleep, 1.54 a middle stage, then full speed
    { wake w; for (int i = 0; i < 100; ++i) w.add(2.86); CHECK(!w.settled(250));
      for (int i = 0; i < 100; ++i) w.add(1.54); CHECK(w.awake() && !w.settled(250));   // 154 ms at the middle stage: go on
      int k = 0; while (!w.settled(250) && k < 2000) { w.add(0.85 + (k % 3) * 0.01); ++k; }
      CHECK(k > 250 && k < 320); CHECK(w.best() < 0.87); }
    { wake w; for (int i = 0; i < 500; ++i) w.add(2.86); CHECK(!w.settled(250)); }      // flat but never woke: not settled
    { wake w; CHECK(!w.awake()); CHECK(w.first() == 0.0); w.add(1); CHECK(w.first() == 1.0 && w.last() == 1.0); }
    CHECK(autoarm_left(130, 600, 4100, 5000, 4400, 3000) == 900);     // the lab: time decides
    CHECK(autoarm_left(480, 600, 2000, 5000, 2900, 3000) == 500);     // 240 fps: frames decide
    CHECK(autoarm_left(700, 600, 6000, 5000, 1000, 3000) == 2000);    // only the quiet time is missing
    CHECK(autoarm_left(0, 600, 0, 5000, 0, 3000) == 5000);
    CHECK(autoarm_left(600, 600, 10, 5000, 9999, 3000) == 0);
    std::printf(bad ? "%d FAILED\n" : "all passed\n", bad);
    return bad != 0;
}
