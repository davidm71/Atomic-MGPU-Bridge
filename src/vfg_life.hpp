// vfg_life.hpp - LR139 (VF3): who owns VFG's GPU objects, and when they may go.
//
// LR138 started a detached thread per preparation and freed CUDA objects with
// unbounded waits. An independent review found that this could outlive the
// add-on DLL, hang teardown, and free interop objects the GPU might still use.
// This header holds the rules, free of Windows, CUDA and D3D12, so
// tests/vfg_life_test.cpp can drive every path on Linux with a fake backend.
//
// THE RULES (the bridge's SF1 principle, extended to CUDA and VFG: "never free
// or reuse what the GPU may still touch; when that cannot be established, keep
// it"):
//   1. ONE owned worker builds packs. Requests that arrive while it builds are
//      coalesced: only the newest is built next, never one per request. The
//      worker exits when nothing is wanted. (On Windows the thread holds a
//      reference to the add-on module and leaves through
//      FreeLibraryAndExitThread, so the DLL cannot unmap under it, and nothing
//      ever joins it - not under the loader lock, not anywhere.)
//   2. A result built for a request that was superseded or shut down meanwhile
//      is never published; the worker releases it itself.
//   3. Releasing a pack is bounded: the use lock is waited for at most
//      `wait_ms`, and the backend's release confirms GPU completion within its
//      own bound. If either fails, the pack is KEPT - every object in it,
//      CUDA and D3D12 alike - never partly freed.
//   4. keep = true (the device's completion could not be proven, or we are
//      under the loader lock) keeps the whole pack, with no backend call.
//   5. A pack whose GPU work could not be confirmed during use is POISONED:
//      taken out of service, kept, and its key is not rebuilt this run. A
//      release waiting for the use lock re-checks this once it has the lock
//      (LR140): a pack is released OR kept, never both.
//   6. A failed build is not retried for the same key (the first build can
//      take minutes); a different key (a new size) is tried.
#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace mgpu
{
namespace vfg
{
enum class status { off, preparing, ready, failed };

// Polls done() until it says true or budget_ms has passed (now_ms() is the
// clock, pause() runs between polls). True when done() was seen true.
template <class Done, class Now, class Pause>
bool wait_bounded(Done done, Now now_ms, Pause pause, double budget_ms)
{
    const double t0 = now_ms();
    for (;;)
    {
        if (done()) return true;
        if (now_ms() - t0 >= budget_ms) return done();
        pause();
    }
}

template <class Key, class Pack>
class life
{
public:
    struct hooks
    {
        // Builds a pack for `k`; cancelled() turns true when the result would no
        // longer be used (checked by the backend between its steps). Null + why on failure.
        std::function<Pack *(const Key &k, const std::function<bool()> &cancelled, std::string &why)> build;
        // Frees a pack within wait_ms. False: GPU completion could not be
        // confirmed - nothing was freed, the pack is kept.
        std::function<bool(Pack *p, unsigned wait_ms)> release;
        // Runs fn on a new thread this side owns. False: no thread.
        std::function<bool(std::function<void()> fn)> spawn;
    };

    explicit life(hooks h, unsigned worker_release_ms = 2000u) : h_(std::move(h)), worker_release_ms_(worker_release_ms) {}
    life(const life &) = delete;
    life &operator=(const life &) = delete;

    // Want a pack for `k`. Cheap when it is already wanted (ready, preparing or
    // failed for it). The previous live pack is released (bounded) first.
    void request(const Key &k, unsigned release_wait_ms)
    {
        Pack *old = nullptr;
        {
            std::lock_guard<std::mutex> lk(mx_);
            if (want_set_ && want_ == k && st_ != status::off) return;
            want_ = k;
            want_set_ = true;
            ++gen_;
            old = live_;
            live_ = nullptr;
            st_ = status::preparing;
            why_.clear();
            if (!running_)
            {
                running_ = true;
                ++spawns_;
                if (!h_.spawn([this] { worker(); }))
                {
                    running_ = false;
                    st_ = status::failed;
                    why_ = "no thread for the preparation";
                }
            }
        }
        retire(old, release_wait_ms, false, true);
    }

    status state() const { std::lock_guard<std::mutex> lk(mx_); return st_; }
    std::string why() const { std::lock_guard<std::mutex> lk(mx_); return why_; }   // a copy
    bool worker_running() const { std::lock_guard<std::mutex> lk(mx_); return running_; }

    // pred(key) on what is wanted now (ready, preparing or failed for it): lets a
    // caller skip building a full key when nothing changed.
    template <class Pred> bool wanted_check(Pred pred) const
    {
        std::lock_guard<std::mutex> lk(mx_);
        return want_set_ && st_ != status::off && pred(want_);
    }

    // pred(key) on the live pack's key; false when there is none.
    template <class Pred> bool live_check(Pred pred) const
    {
        std::lock_guard<std::mutex> lk(mx_);
        return live_ != nullptr && pred(live_key_);
    }

    // fn(pack) with the live pack held in use (release waits for it, bounded).
    // False when there is no live pack; otherwise what fn returns.
    template <class F> bool with_live(F fn)
    {
        std::lock_guard<std::timed_mutex> lu(use_);
        Pack *p = nullptr;
        {
            std::lock_guard<std::mutex> lk(mx_);
            p = live_;
        }
        if (p == nullptr) return false;
        return fn(p);
    }

    // Rule 5. Called from inside with_live (the use lock is held).
    void poison(Pack *p, const std::string &why)
    {
        if (p == nullptr) return;
        std::lock_guard<std::mutex> lk(mx_);
        if (live_ == p)
        {
            live_ = nullptr;
            live_key_ = Key{};
            st_ = status::failed;   // same key: not rebuilt (rule 6)
            why_ = why;
        }
        keep_locked(p);
        ++poisoned_;
    }

    // Teardown. The worker is never waited for (rule 1): a preparation still
    // running finds its request gone and releases its own result.
    void shutdown(bool keep, unsigned wait_ms)
    {
        Pack *old = nullptr;
        Key drop_want{}, drop_live{};   // what the keys hold (the device) goes after the lock
        {
            std::lock_guard<std::mutex> lk(mx_);
            ++gen_;
            old = live_;
            live_ = nullptr;
            want_set_ = false;
            st_ = status::off;
            why_.clear();
            drop_want = std::move(want_);
            drop_live = std::move(live_key_);
            want_ = Key{};
            live_key_ = Key{};
        }
        retire(old, wait_ms, keep, true);
    }

    // Counters (for the log and the tests).
    struct stats
    {
        unsigned long long spawns, builds, published, discarded, released, kept, poisoned;
        size_t kept_now;
    };
    stats counters() const
    {
        std::lock_guard<std::mutex> lk(mx_);
        return stats{ spawns_, builds_, published_, discarded_, released_, kept_n_, poisoned_, kept_.size() };
    }
    // Test helper: waits (bounded) until the worker has exited.
    bool wait_worker_idle(unsigned ms)
    {
        std::unique_lock<std::mutex> lk(mx_);
        return cv_.wait_for(lk, std::chrono::milliseconds(ms), [this] { return !running_; });
    }

private:
    void worker()
    {
        for (;;)
        {
            Key k{};
            unsigned g = 0;
            {
                std::lock_guard<std::mutex> lk(mx_);
                if (!want_set_ || st_ != status::preparing)
                {
                    running_ = false;
                    cv_.notify_all();
                    return;
                }
                k = want_;
                g = gen_;
            }
            std::string why;
            const std::function<bool()> cancelled = [this, g] {
                std::lock_guard<std::mutex> lk(mx_);
                return g != gen_;
            };
            Pack *p = h_.build(k, cancelled, why);
            bool used = false;
            {
                std::lock_guard<std::mutex> lk(mx_);
                ++builds_;
                if (g == gen_ && want_set_)
                {
                    used = true;
                    live_ = p;
                    live_key_ = k;
                    st_ = p != nullptr ? status::ready : status::failed;
                    if (p == nullptr) why_ = why.empty() ? std::string("preparation failed") : why;
                    if (p != nullptr) ++published_;
                }
                else if (p != nullptr) ++discarded_;
            }
            if (!used) retire(p, worker_release_ms_, false, false);   // rule 2: never live, no use lock needed
        }
    }

    // Rules 3 and 4. was_live: the bridge thread may be using it (use lock).
    void retire(Pack *p, unsigned wait_ms, bool keep, bool was_live)
    {
        if (p == nullptr) return;
        if (keep)
        {
            std::lock_guard<std::mutex> lk(mx_);
            keep_locked(p);
            return;
        }
        bool freed = false;
        if (was_live)
        {
            std::unique_lock<std::timed_mutex> lu(use_, std::defer_lock);
            if (lu.try_lock_for(std::chrono::milliseconds(wait_ms)))
            {
                // LR140: the user we waited for may have poisoned it meanwhile (rule 5).
                // A quarantined pack is never released - every pack is released OR kept.
                if (is_kept(p)) return;
                freed = h_.release(p, wait_ms);
            }
        }
        else freed = h_.release(p, wait_ms);
        std::lock_guard<std::mutex> lk(mx_);
        if (freed) ++released_;
        else keep_locked(p);
    }
    bool is_kept(Pack *p) const
    {
        std::lock_guard<std::mutex> lk(mx_);
        for (Pack *q : kept_)
            if (q == p) return true;
        return false;
    }
    void keep_locked(Pack *p)
    {
        for (Pack *q : kept_)
            if (q == p) return;
        kept_.push_back(p);
        ++kept_n_;
    }

    hooks h_;
    unsigned worker_release_ms_;
    mutable std::mutex mx_;
    std::condition_variable cv_;
    std::timed_mutex use_;
    Pack *live_ = nullptr;
    Key live_key_{};
    Key want_{};
    bool want_set_ = false;
    unsigned gen_ = 0;
    status st_ = status::off;
    std::string why_;
    bool running_ = false;
    std::vector<Pack *> kept_;   // never freed (rules 3-5)
    unsigned long long spawns_ = 0, builds_ = 0, published_ = 0, discarded_ = 0, released_ = 0, kept_n_ = 0,
                       poisoned_ = 0;
};
}  // namespace vfg
}  // namespace mgpu
