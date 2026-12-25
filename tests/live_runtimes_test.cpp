// LV1 / BR2: g++ -std=c++17 -pthread -Isrc tests/live_runtimes_test.cpp   (also with -fsanitize=thread)
#include "live_runtimes.hpp"
#include <cstdio>
#include <thread>
#include <vector>
using namespace mgpu::liverts;
static int bad = 0, good = 0;
#define CHECK(x) do { if (x) ++good; else { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
struct fake { std::atomic<bool> dead{ false }; std::atomic<int> calls{ 0 }; };
int main()
{
    int a, b, c;
    {   // one chain: as before
        table t; std::atomic<void *> mem{ nullptr };
        CHECK(t.note(1, &a) && t.of(1) == &a && t.of(2) == nullptr && t.of(0) == nullptr);
        CHECK(t.callable(1, mem) == nullptr);                       // nothing remembered: not this table's decision
        mem = &a;
        CHECK(t.callable(1, mem) == &a);
        t.gone(&a);                                                 // a resize: destroy event, then init again
        CHECK(!t.alive(&a) && t.callable(1, mem) == nullptr && mem == &a);   // remembered (R160), not callable
        CHECK(t.note(1, &a) && t.callable(1, mem) == &a);
    }
    {   // LV1: two game chains, the remembered one is destroyed, the other goes on presenting
        table t; std::atomic<void *> mem{ nullptr };
        t.note(1, &a); t.note(2, &b); mem = &b;
        CHECK(t.callable(1, mem) == nullptr);                       // b lives: a's present does not touch it
        CHECK(t.callable(2, mem) == &b);
        t.gone(&b);
        CHECK(t.callable(1, mem) == &a && mem == &a);               // before: b was called here
    }
    {   // rebuilt chain, new runtime, same or new handle
        table t; std::atomic<void *> mem{ &a };
        t.note(1, &a); t.gone(&a); t.note(1, &c);
        CHECK(t.callable(1, mem) == &c && mem == &c);
    }
    {   // full: refused, nothing overwritten
        table t; int r[17];
        for (int i = 0; i < 16; ++i) CHECK(t.note(100 + i, &r[i]));
        CHECK(!t.note(200, &r[16]) && t.of(200) == nullptr && t.of(100) == &r[0]);
        t.gone(&r[3]); CHECK(t.note(200, &r[16]) && t.of(200) == &r[16]);
    }
    {   // BR2
        own_chain o;
        CHECK(o.ours(5, true) && !o.ours(5, false));                // never seen: the bridge's card only
        o.note(7);
        CHECK(o.ours(7, true) && o.ours(7, false) && !o.ours(5, true) && o.is(7));
        o.gone(5); CHECK(o.is(7));
        o.gone(7);
        CHECK(!o.ours(5, true) && !o.ours(7, true) && !o.is(7) && !o.is(0));   // between two chains: nobody
        o.note(9); CHECK(o.ours(9, true) && !o.ours(7, true));
    }
    {   // two chains made, presented and destroyed on two threads; one remembered slot between them
        table t; std::atomic<void *> mem{ nullptr }; std::atomic<int> dead_calls{ 0 }; std::atomic<long> calls{ 0 };
        auto chain = [&](uint64_t id) {
            std::vector<fake *> keep;
            for (int n = 0; n < 400; ++n)
            {
                fake *f = new fake; keep.push_back(f);
                t.note(id, f); mem.store(f);
                for (int i = 0; i < 50; ++i)
                    if (auto *r = (fake *)t.callable(id, mem)) { if (r->dead.load()) ++dead_calls; ++r->calls; ++calls; if (r != f) ++dead_calls; }
                t.gone(f); f->dead = true;
            }
            return keep;
        };
        std::vector<fake *> k1, k2;
        std::thread x([&] { k1 = chain(1); }), y([&] { k2 = chain(2); });
        x.join(); y.join();
        CHECK(dead_calls.load() == 0 && calls.load() > 0);
        for (fake *f : k1) delete f;
        for (fake *f : k2) delete f;
    }
    std::printf("%d passed, %d failed\n", good, bad);
    return bad != 0;
}
