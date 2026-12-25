// live_runtimes.hpp - LV1 / BR2 (LR224): which ReShade runtime may be CALLED, and which swap chain is the bridge's.
// Free of Windows and ReShade so it can be tested anywhere (tests/live_runtimes_test.cpp). No locks: used from
// present and effect callbacks.
//
// The add-on REMEMBERS a runtime by its pointer (g_rt_game / g_rt_bridge, R160), also past its end - fine for
// comparing, not for calling. Calls go through this table: filled when ReShade starts a runtime (or it finishes
// effects), emptied in its destroy event, which ReShade raises before it deletes it. Looked up with the swap chain
// that is being presented: that chain cannot be destroyed inside its own Present, so its runtime cannot either.
#pragma once
#include <atomic>
#include <cstdint>

namespace mgpu
{
namespace liverts
{
class table
{
    static const unsigned N = 16;
    struct slot { std::atomic<uint64_t> chain{ 0 }; std::atomic<void *> rt{ nullptr }; };
    slot s_[N];
public:
    static const unsigned CAPACITY = N;
    // On the thread that owns the chain. False: full (then nobody calls that runtime).
    bool note(uint64_t chain, void *rt)
    {
        if (chain == 0 || rt == nullptr) return false;
        for (slot &s : s_)
            if (s.chain.load(std::memory_order_acquire) == chain)
            {
                if (s.rt.load(std::memory_order_relaxed) != rt) s.rt.store(rt, std::memory_order_release);
                return true;
            }
        for (slot &s : s_)
        {
            uint64_t none = 0;
            if (s.chain.compare_exchange_strong(none, chain, std::memory_order_acq_rel))
            {
                s.rt.store(rt, std::memory_order_release);
                return true;
            }
        }
        return false;
    }
    void gone(void *rt)
    {
        if (rt == nullptr) return;
        for (slot &s : s_)
        {
            void *r = rt;
            if (s.rt.compare_exchange_strong(r, nullptr, std::memory_order_acq_rel)) s.chain.store(0, std::memory_order_release);
        }
    }
    void *of(uint64_t chain) const
    {
        if (chain == 0) return nullptr;
        for (const slot &s : s_)
            if (s.chain.load(std::memory_order_acquire) == chain)
            {
                void *r = s.rt.load(std::memory_order_acquire);
                return s.chain.load(std::memory_order_acquire) == chain ? r : nullptr;
            }
        return nullptr;
    }
    bool alive(void *rt) const
    {
        if (rt == nullptr) return false;
        for (const slot &s : s_) if (s.rt.load(std::memory_order_acquire) == rt) return true;
        return false;
    }
    // Inside the present of `chain`: the remembered runtime if it is this chain's; nullptr if a different, living
    // one is remembered. A dead one is replaced by this chain's (R160's repair, one step earlier). Nothing
    // remembered yet: stays so, the init event and R160 decide who is.
    void *callable(uint64_t chain, std::atomic<void *> &remembered) const
    {
        void *rt = of(chain);
        void *cur = remembered.load(std::memory_order_relaxed);
        if (rt == nullptr || cur == nullptr) return nullptr;
        if (cur == rt) return rt;
        if (alive(cur)) return nullptr;
        return remembered.compare_exchange_strong(cur, rt, std::memory_order_relaxed) ? rt : nullptr;
    }
};

// BR1 (LR223), BR2 (LR224). The bridge's swap chain, by its native handle.
class own_chain
{
    std::atomic<uint64_t> chain_{ 0 };
    std::atomic<bool> seen_{ false };
public:
    void note(uint64_t c) { if (c != 0) { chain_.store(c, std::memory_order_release); seen_.store(true, std::memory_order_release); } }
    void gone(uint64_t c) { if (c != 0) chain_.compare_exchange_strong(c, 0, std::memory_order_acq_rel); }   // a resize is not "gone"
    bool seen() const { return seen_.load(std::memory_order_acquire); }
    bool is(uint64_t c) const { return c != 0 && chain_.load(std::memory_order_acquire) == c; }
    // Known: only that chain. Between the bridge's old and new chain: nobody. Never seen being made: whatever
    // is on the card the bridge was given (before LR224: anything not on the game's card).
    bool ours(uint64_t c, bool on_bridge_card) const
    {
        const bool seen = seen_.load(std::memory_order_acquire);
        const uint64_t own = chain_.load(std::memory_order_acquire);
        if (own != 0) return c == own;
        return !seen && on_bridge_card;
    }
};
}   // namespace liverts
}   // namespace mgpu
