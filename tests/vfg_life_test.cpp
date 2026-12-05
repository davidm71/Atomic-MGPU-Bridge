// LR139 (VF3): VFG's ownership and teardown rules (vfg_life.hpp), driven with a
// fake backend: coalescing, cancellation, failure, bounded release, keep,
// poison, shutdown during preparation, repeated resolution changes.
#include "vfg_life.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace mgpu::vfg;

struct key
{
    unsigned w = 0, h = 0;
    bool operator==(const key &o) const { return w == o.w && h == o.h; }
};
struct pack
{
    key k;
    bool freed = false;
};

// A fake backend. Builds can be held at a gate; releases can be told to fail.
struct fake
{
    std::mutex mx;
    std::condition_variable cv;
    bool gate_open = true;
    std::atomic<int> building{ 0 };
    std::atomic<int> built{ 0 }, released{ 0 }, release_calls{ 0 };
    std::atomic<bool> fail_build{ false }, fail_release{ false }, no_thread{ false };
    std::atomic<bool> saw_cancel{ false };
    std::vector<std::thread> threads;
    std::vector<pack *> all;
    std::vector<key> built_keys;

    void close() { std::lock_guard<std::mutex> lk(mx); gate_open = false; }
    void open() { { std::lock_guard<std::mutex> lk(mx); gate_open = true; } cv.notify_all(); }

    life<key, pack>::hooks hooks()
    {
        life<key, pack>::hooks h;
        h.build = [this](const key &k, const std::function<bool()> &cancelled, std::string &why) -> pack * {
            building.fetch_add(1);
            {
                std::unique_lock<std::mutex> lk(mx);
                cv.wait(lk, [this] { return gate_open; });
            }
            building.fetch_sub(1);
            if (cancelled()) saw_cancel = true;
            if (fail_build) { why = "no runtime"; return nullptr; }
            pack *p = new pack();
            p->k = k;
            std::lock_guard<std::mutex> lk(mx);
            all.push_back(p);
            built_keys.push_back(k);
            built.fetch_add(1);
            return p;
        };
        h.release = [this](pack *p, unsigned) -> bool {
            release_calls.fetch_add(1);
            if (fail_release) return false;
            p->freed = true;
            released.fetch_add(1);
            return true;
        };
        h.spawn = [this](std::function<void()> fn) -> bool {
            if (no_thread) return false;
            std::lock_guard<std::mutex> lk(mx);
            threads.emplace_back(std::move(fn));
            return true;
        };
        return h;
    }
    void join()
    {
        std::vector<std::thread> t;
        { std::lock_guard<std::mutex> lk(mx); t.swap(threads); }
        for (auto &x : t) x.join();
    }
    ~fake()
    {
        join();
        for (pack *p : all) delete p;
    }
};

static bool wait_state(life<key, pack> &L, status s, int ms = 2000)
{
    for (int i = 0; i < ms; ++i)
    {
        if (L.state() == s) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return L.state() == s;
}
static double now_ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int main()
{
    // 1. One request: preparing, then ready, one thread, the worker exits.
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 1920, 1080 }, 50);
        CHECK(wait_state(L, status::ready));
        CHECK(L.live_check([](const key &k) { return k.w == 1920; }));
        CHECK(L.wait_worker_idle(1000));
        const auto c = L.counters();
        CHECK(c.spawns == 1 && c.builds == 1 && c.published == 1);
        CHECK(L.wanted_check([](const key &k) { return k.w == 1920 && k.h == 1080; }));
        CHECK(!L.wanted_check([](const key &k) { return k.w == 1280; }));
        // Same key again: nothing.
        L.request(key{ 1920, 1080 }, 50);
        CHECK(L.counters().spawns == 1 && L.counters().builds == 1);
        L.shutdown(false, 50);
        CHECK(L.state() == status::off && f.released == 1);
        CHECK(!L.wanted_check([](const key &) { return true; }));
        f.join();
    }
    // 2. Coalescing: requests while a build runs are not each built - only the newest.
    {
        fake f;
        life<key, pack> L(f.hooks());
        f.close();
        L.request(key{ 100, 100 }, 50);
        for (int i = 0; i < 500 && f.building.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        for (unsigned w = 101; w <= 140; ++w) L.request(key{ w, 100 }, 50);
        CHECK(L.state() == status::preparing);
        f.open();
        CHECK(wait_state(L, status::ready));
        CHECK(L.wait_worker_idle(1000));
        const auto c = L.counters();
        CHECK(c.spawns == 1 && c.builds == 2 && c.discarded == 1 && c.published == 1);
        CHECK(L.live_check([](const key &k) { return k.w == 140; }));
        CHECK(f.released == 1);           // the stale first build, released by the worker itself
        CHECK(f.saw_cancel.load());       // and it was told it was cancelled
        L.shutdown(false, 50);
        f.join();
    }
    // 3. Failure: the reason is kept (as a copy); the same key is not retried, a new one is.
    {
        fake f;
        life<key, pack> L(f.hooks());
        f.fail_build = true;
        L.request(key{ 800, 600 }, 50);
        CHECK(wait_state(L, status::failed));
        const std::string w1 = L.why();
        CHECK(w1 == "no runtime");
        L.request(key{ 800, 600 }, 50);
        CHECK(L.wait_worker_idle(1000));
        CHECK(L.counters().builds == 1 && L.state() == status::failed);
        f.fail_build = false;
        L.request(key{ 1024, 768 }, 50);
        CHECK(wait_state(L, status::ready));
        CHECK(w1 == "no runtime" && L.why().empty());   // the earlier copy is untouched
        L.shutdown(false, 50);
        f.join();
    }
    // 4. Shutdown DURING preparation: returns at once; the late result is never published,
    //    the worker releases it and exits.
    {
        fake f;
        life<key, pack> L(f.hooks());
        f.close();
        L.request(key{ 3840, 2160 }, 50);
        for (int i = 0; i < 500 && f.building.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const double t0 = now_ms();
        L.shutdown(false, 50);
        CHECK(now_ms() - t0 < 100.0);
        CHECK(L.state() == status::off && L.worker_running());
        f.open();
        CHECK(L.wait_worker_idle(1000));
        const auto c = L.counters();
        CHECK(c.published == 0 && c.discarded == 1 && f.released == 1 && c.kept_now == 0);
        CHECK(L.state() == status::off && !L.live_check([](const key &) { return true; }));
        // Re-arm after the shutdown works.
        L.request(key{ 3840, 2160 }, 50);
        CHECK(wait_state(L, status::ready));
        L.shutdown(false, 50);
        f.join();
    }
    // 5. keep = true: the whole pack is kept, release is never called.
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 640, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        L.shutdown(true, 50);
        const auto c = L.counters();
        CHECK(f.release_calls == 0 && c.kept_now == 1 && c.released == 0);
        f.join();
    }
    // 6. Release cannot confirm the GPU is done: kept, not freed.
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 640, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        f.fail_release = true;
        L.shutdown(false, 50);
        const auto c = L.counters();
        CHECK(f.release_calls == 1 && c.kept_now == 1 && c.released == 0);
        f.join();
    }
    // 7. Shutdown while the pack is in use (generate running): bounded, then kept.
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 640, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        std::atomic<bool> in_use{ false }, let_go{ false };
        std::thread user([&] {
            L.with_live([&](pack *) {
                in_use = true;
                while (!let_go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return true;
            });
        });
        while (!in_use) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const double t0 = now_ms();
        L.shutdown(false, 30);
        const double took = now_ms() - t0;
        CHECK(took >= 25.0 && took < 500.0);
        CHECK(f.release_calls == 0 && L.counters().kept_now == 1);   // never freed under its user
        let_go = true;
        user.join();
        f.join();
    }
    // 8. Poison during use: out of service, kept, its key not rebuilt; a new key is.
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 640, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        const bool r = L.with_live([&](pack *p) { L.poison(p, "CUDA did not finish in 500 ms"); return false; });
        CHECK(!r && L.state() == status::failed && L.why() == "CUDA did not finish in 500 ms");
        CHECK(!L.with_live([](pack *) { return true; }));
        L.request(key{ 640, 480 }, 50);
        CHECK(L.state() == status::failed && L.counters().builds == 1);
        L.request(key{ 720, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        L.shutdown(false, 50);
        const auto c = L.counters();
        CHECK(c.poisoned == 1 && c.kept_now == 1 && f.released == 1);
        f.join();
    }
    // 9. No thread: failed with a reason, no hang.
    {
        fake f;
        life<key, pack> L(f.hooks());
        f.no_thread = true;
        L.request(key{ 640, 480 }, 50);
        CHECK(L.state() == status::failed && L.why() == "no thread for the preparation");
        f.no_thread = false;
        L.request(key{ 800, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        L.shutdown(false, 50);
        f.join();
    }
    // 10. Repeated resolution changes (a window being dragged): every pack is accounted
    //     for - published, released or kept - and the newest size wins.
    {
        fake f;
        life<key, pack> L(f.hooks());
        for (unsigned i = 0; i < 300; ++i)
        {
            L.request(key{ 1000u + (i % 7u), 700u }, 20);
            if (i % 25u == 0u) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        L.request(key{ 2560, 1440 }, 20);
        CHECK(wait_state(L, status::ready));
        CHECK(L.wait_worker_idle(2000));
        CHECK(L.live_check([](const key &k) { return k.w == 2560; }));
        auto c = L.counters();
        CHECK(c.spawns < 300 && c.builds < 300);
        L.shutdown(false, 20);
        c = L.counters();
        CHECK((unsigned long long)f.built.load() == c.released + c.kept_now);
        CHECK(c.kept_now == 0);
        f.join();
    }
    // 13. LR140: poison() during use, while a shutdown that already detached the pack
    //     waits for the use lock. The shutdown must not release what was quarantined:
    //     every pack is released OR kept, never both.
    //     Sequence (forced): A holds use_ in with_live; B (shutdown) detaches live_ and
    //     blocks in retire() on use_; A sees its GPU work unconfirmed, poisons the pack,
    //     lets go of use_; B gets use_ - and must find the pack quarantined.
    for (int round = 0; round < 20; ++round)
    {
        fake f;
        life<key, pack> L(f.hooks());
        L.request(key{ 640, 480 }, 50);
        CHECK(wait_state(L, status::ready));
        L.wait_worker_idle(1000);
        std::atomic<bool> inside{ false };
        std::thread gen([&] {
            L.with_live([&](pack *p) {
                inside = true;
                // Wait until B has detached the pack (state off) - B is then in, or about to
                // enter, retire(), where it can only wait for use_, which we hold.
                while (L.state() != status::off) std::this_thread::sleep_for(std::chrono::microseconds(50));
                std::this_thread::sleep_for(std::chrono::milliseconds(round % 3));   // vary where B is
                L.poison(p, "CUDA did not confirm");
                return false;
            });
        });
        while (!inside) std::this_thread::sleep_for(std::chrono::microseconds(50));
        std::thread shut([&] { L.shutdown(false, 2000); });
        gen.join();
        shut.join();
        const auto c = L.counters();
        CHECK(f.release_calls == 0 && c.kept_now == 1 && c.poisoned == 1 && c.released == 0);
        f.join();
    }
    // 12. Keys that hold something (the D3D12 device in the bridge) let go of it at shutdown.
    {
        struct hkey
        {
            std::shared_ptr<int> dev;
            unsigned w = 0;
            bool operator==(const hkey &o) const { return dev.get() == o.dev.get() && w == o.w; }
        };
        std::vector<std::thread> th;
        life<hkey, pack>::hooks h;
        h.build = [](const hkey &k, const std::function<bool()> &, std::string &) { pack *p = new pack(); p->k.w = k.w; return p; };
        h.release = [](pack *p, unsigned) { delete p; return true; };
        h.spawn = [&th](std::function<void()> fn) { th.emplace_back(std::move(fn)); return true; };
        auto dev = std::make_shared<int>(7);
        {
            life<hkey, pack> L(h);
            L.request(hkey{ dev, 1 }, 50);
            for (int i = 0; i < 2000 && L.state() != status::ready; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(L.state() == status::ready);
            L.wait_worker_idle(1000);
            CHECK(dev.use_count() > 1);
            L.shutdown(false, 50);
            CHECK(dev.use_count() == 1);
            for (auto &t : th) t.join();
        }
    }
    // 11. wait_bounded: done in time, not done in time, done exactly at the end.
    {
        double t = 0.0;
        int polls = 0;
        CHECK(wait_bounded([&] { return ++polls >= 3; }, [&] { return t; }, [&] { t += 1.0; }, 100.0));
        t = 0.0;
        CHECK(!wait_bounded([] { return false; }, [&] { return t; }, [&] { t += 10.0; }, 100.0));
        CHECK(t >= 100.0 && t < 120.0);
        t = 0.0;
        CHECK(wait_bounded([&] { return t >= 100.0; }, [&] { return t; }, [&] { t += 50.0; }, 100.0));
    }
    std::printf("vfg_life_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
