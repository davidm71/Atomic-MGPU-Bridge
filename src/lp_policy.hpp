// lp_policy.hpp - LR168: the decisions behind RingLargePages, kept free of Windows so they are tested
// on their own (tests/lp_policy_test.cpp). The D3D12 / Win32 calls are in gpu1_context.cpp (namespace lp).
#pragma once
#include <cstdint>
#include <cstddef>
#include <limits>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>
#include <cstdio>
#include "ring_lab_layout.hpp"

namespace mgpu {
namespace lp_policy {

// RingLargePagesFault (diagnostic, 0 = off): make one step of the large-page path fail on purpose, so the
// fallback to the shared heap can be checked in a real game. Each must end in "shared heap, stream runs".
enum class fault : int {
    none = 0,
    no_right = 1,          // as if "Lock pages in memory" were not held
    alloc = 2,             // as if Windows had no large pages to give
    open_game = 3,         // OpenExistingHeapFromAddress fails on the game card
    open_neural = 4,       // ... on the neural card
    place_game = 5,        // the transfer buffer cannot be placed on the game card
    place_neural = 6,      // ... on the neural card
    no_feature = 7,        // D3D12_FEATURE_EXISTING_HEAPS reports unsupported
    arm_neural = 8,        // LR169: the final arm step - the neural card's real transfer buffer
};
inline fault fault_from(int v) { return (v >= 1 && v <= 8) ? static_cast<fault>(v) : fault::none; }
inline const char *fault_name(fault f)
{
    switch (f) {
    case fault::no_right: return "no Lock-pages right";
    case fault::alloc: return "large-page allocation";
    case fault::open_game: return "open on the game card";
    case fault::open_neural: return "open on the neural card";
    case fault::place_game: return "placed buffer on the game card";
    case fault::place_neural: return "placed buffer on the neural card";
    case fault::no_feature: return "EXISTING_HEAPS unsupported";
    case fault::arm_neural: return "final neural transfer buffer";
    default: return "none";
    }
}

// LP3 (LR226) / LP4 (LR227): memory the driver has not let go of yet, and how often freeing it is still tried. The
// list and the retry counter change under one lock: LR226 looked at the list, let go of the lock and then cleared
// the counter, so a block added in between could lose its retries.
class pending
{
    std::mutex cs_;
    std::vector<std::pair<void *, std::size_t>> list_;
    std::atomic<unsigned> tries_{ 0 };   // written under cs_ only; read without it as a cheap "anything to do?"
    template <class Free> unsigned drain(Free &free_it)   // under cs_
    {
        unsigned n = 0;
        for (std::size_t i = 0; i < list_.size();)
            if (free_it(list_[i].first, list_[i].second)) { list_.erase(list_.begin() + (std::ptrdiff_t)i); ++n; }
            else ++i;
        if (list_.empty()) tries_.store(0u);
        return n;
    }
public:
    static const unsigned TRIES = 60;
    enum class result { idle, waiting, emptied, gave_up };
    void add(void *mem, std::size_t bytes)
    {
        std::lock_guard<std::mutex> g(cs_);
        list_.emplace_back(mem, bytes);
        tries_.store(TRIES);
    }
    bool due() const { return tries_.load(std::memory_order_relaxed) != 0u; }
    unsigned tries() const { return tries_.load(); }
    std::size_t size() { std::lock_guard<std::mutex> g(cs_); return list_.size(); }
    // Any time: before another ring is made. free_it(mem, bytes) true = gone.
    template <class Free> unsigned reclaim(Free free_it) { std::lock_guard<std::mutex> g(cs_); return drain(free_it); }
    // The periodic retry. gave_up is said once; the blocks stay listed for the next reclaim().
    template <class Free> result tick(Free free_it)
    {
        if (!due()) return result::idle;
        std::lock_guard<std::mutex> g(cs_);
        (void)drain(free_it);
        if (list_.empty()) return result::emptied;
        const unsigned left = tries_.load();
        if (left == 0u) return result::idle;
        tries_.store(left - 1u);
        return left == 1u ? result::gave_up : result::waiting;
    }
};

// RV1 (LR228, RingReserve): the ring's large pages, taken when the game's picture is made instead of 10-20 s later, when
// loading has broken up the free memory. How big is an estimate then; the arm knows the exact size.
// One slot = seal + colour, + depth, + vectors (room for 8 bytes a pixel), + the picture without its HUD. RV2 (LR235):
// as the arm lays it out - every row padded to 256 bytes, every region on a 512-byte boundary. Without the padding a
// 3440-wide picture came out too small for its own ring. Never less than the arm needs for these pictures.
inline std::uint64_t slot_estimate(std::uint64_t w, std::uint64_t h, unsigned pixel_bytes, bool depth, bool vectors, bool hud)
{
    auto region = [&](std::uint64_t px) { return ((w * px + 255u) / 256u * 256u * h + 511u) / 512u * 512u; };
    return 512u + region(pixel_bytes) * (hud ? 2u : 1u) + (depth ? region(4u) : 0u) + (vectors ? region(8u) : 0u);
}
// One ring's heap, by the function the arm uses. align_kb = RingSlotAlignKB (0 or not a valid one = 512 bytes). 0 = not possible.
inline std::uint64_t ring_bytes(std::uint64_t slot, int align_kb, unsigned slots)
{
    std::uint64_t stride = 0, heap = 0;
    const std::uint64_t a = ringlab::valid_kb(align_kb) && align_kb != 0 ? std::uint64_t(align_kb) * 1024u : 512u;
    return ringlab::layout(slot, a, slots, stride, heap) ? heap : 0u;
}
// Ring sizes to ask for, biggest first: the one set, then 8, then 6 slots (six are in use, the rest are spares - which
// large pages, even in every test so far, hardly need). 0 = no more.
inline unsigned next_slots(unsigned cfg, unsigned tried)
{
    if (tried == 0) return cfg;
    if (tried > 8) return 8;
    return tried > 6 ? 6u : 0u;
}
// RV2 (LR235): how many slots, and is the early block used for them? One decision; the hand-over (reservation::take)
// follows it. LR228 decided twice: a smaller ring was chosen to fit the block and the block was then given back for
// being too big, so the ring was smaller AND its memory was asked for again.
constexpr std::uint64_t kKeepSlack = 384ull << 20;   // this much may stay unused in a block that is kept
inline bool usable(std::uint64_t need, std::uint64_t have)
{
    const std::uint64_t slack = have / 8 > kKeepSlack ? have / 8 : kKeepSlack;
    return need != 0 && need <= have && have - need <= slack;
}
struct ring_choice { unsigned slots; bool keep; };
template <class HeapFor> ring_choice choose_ring(unsigned cfg, std::uint64_t have, HeapFor heap_for)
{
    if (have != 0)
        for (unsigned n = next_slots(cfg, 0); n != 0; n = next_slots(cfg, n))
        {
            const std::uint64_t b = heap_for(n);
            if (b != 0 && b <= have) return { n, n != cfg || usable(b, have) };   // a smaller ring was chosen FOR this block
        }
    return { cfg, false };   // no block, or not even six slots fit: the full ring is asked for
}

// RV2 (LR235): every large-page byte is counted from just before it is asked for until Windows has it back - a request
// under way, the early block, rings, memory a driver still holds. One check-and-add: two threads cannot both take the rest.
class ledger
{
    std::atomic<unsigned long long> live_{ 0 }, peak_{ 0 };
public:
    bool add(std::uint64_t bytes, std::uint64_t budget);
    void sub(std::uint64_t bytes) { live_ -= (unsigned long long)bytes; }
    unsigned long long load() const { return live_.load(); }
    void note_peak() { const unsigned long long now = live_.load(); unsigned long long pk = peak_.load();
                       while (now > pk && !peak_.compare_exchange_weak(pk, now)) {} }
    unsigned long long peak() const { return peak_.load(); }
};

// Why there are no large pages, and whether asking again can help.
enum class outcome : int { ok = 0, no_right, unsupported, over_budget, low_ram, refused, cancelled };
inline outcome from_error(unsigned long e)   // of a failed VirtualAlloc
{
    if (e == 1300ul || e == 1314ul) return outcome::no_right;                      // the right is not held
    if (e == 1ul || e == 50ul || e == 87ul || e == 120ul) return outcome::unsupported;   // a request Windows never takes
    return outcome::refused;                                                        // 1450, 1455, 8, ...: not now
}
constexpr unsigned kMaxRounds = 6, kLowRamRounds = 3;
constexpr unsigned long long kMaxAskingMs = 4000;   // spent inside VirtualAlloc, all rounds together
// Milliseconds until the next round, 0 = stop. 0.25, 0.5, 1, 2, 4 s: at most six rounds (18 requests) over about 8 s.
inline unsigned retry_wait(outcome o, unsigned rounds_done, unsigned long long asking_ms)
{
    if (o != outcome::refused && o != outcome::low_ram) return 0;
    if (rounds_done == 0 || rounds_done >= (o == outcome::low_ram ? kLowRamRounds : kMaxRounds) || asking_ms >= kMaxAskingMs) return 0;
    return 250u << (rounds_done - 1u);
}
struct facts { unsigned long error = 0; std::uint64_t asked = 0, avail = 0, live = 0, budget = 0; unsigned long long ms = 0; };
inline void describe(outcome o, const facts &f, char *out, std::size_t n)
{
    const double M = 1048576.0;
    switch (o) {
    case outcome::no_right: std::snprintf(out, n, "the Windows right 'Lock pages in memory' is not held (error %lu)", f.error); return;
    case outcome::unsupported: std::snprintf(out, n, "this PC does not take the request (error %lu, %.0f MB asked)", f.error, f.asked / M); return;
    case outcome::over_budget: std::snprintf(out, n, "%.0f MB more would pass the large-page budget (%.0f MB counted, RingLargePagesBudgetMB=%.0f)", f.asked / M, f.live / M, f.budget / M); return;
    case outcome::low_ram: std::snprintf(out, n, "too little free memory: %.0f MB asked, %.0f MB free, and 1536 MB are left to the game", f.asked / M, f.avail / M); return;
    case outcome::cancelled: std::snprintf(out, n, "the ring was needed before the memory was there"); return;
    case outcome::refused:
        std::snprintf(out, n, "Windows refused %.0f MB of large pages (error %lu%s; %.0f MB free, answer after %llu ms)", f.asked / M, f.error,
                      f.error == 1450ul ? ": not enough whole 2 MB pieces just then - split-up memory is the usual reason, not a proven one" : "", f.avail / M, f.ms);
        return;
    default: std::snprintf(out, n, "ok"); return;
    }
}

// RV3 (LR236): also between the sizes of one round - a slow Windows is not asked twice more. (One request cannot be cut short.)
inline bool may_ask(unsigned long long asking_ms) { return asking_ms < kMaxAskingMs; }

// RV3 (LR236): memory is given back, and leaves the ledger only if Windows took it. Else it stays counted and waits in
// `later`, where it is tried again (LP3). True = gone now.
template <class Free> bool give_back(void *mem, std::size_t bytes, ledger &live, pending &later, Free free_it)
{
    if (mem == nullptr) return true;
    if (free_it(mem)) { live.sub(bytes); return true; }
    later.add(mem, bytes);
    return false;
}

// What the early block is asked for.
struct ask { std::uint64_t slot = 0; int align_kb = 0; unsigned cfg = 0; std::uint64_t bytes = 0; };
enum class handed { kept, refused, again };
constexpr unsigned long long kHandoverMs = 2000;   // the arm looks again every frame for this long, then goes on without the worker

// Who owns the reserved block: the worker that gets it, this holder, or the ring that takes it.
class reservation
{
    std::mutex cs_;
    void *mem_ = nullptr;
    std::size_t bytes_ = 0;
    unsigned long long at_ = 0;
    bool closed_ = false, planned_ = false, taken_ = false, working_ = false, keep_ = false, stop_ = false;
    unsigned long long wait_from_ = 0;
    ask ask_; unsigned gen_ = 0;
    template <class Free> void drop(Free &f) { if (mem_ != nullptr) f(mem_, bytes_); mem_ = nullptr; bytes_ = 0; }
public:
    // The game's picture has this size now. True: start the worker (a block that became too small is given back).
    // A worker already asking for less is told to ask for this instead (RV2).
    template <class Free> bool begin(const ask &want, Free f)
    {
        std::lock_guard<std::mutex> g(cs_);
        if (closed_ || planned_ || want.bytes == 0) return false;
        if (working_) { if (want.bytes > ask_.bytes) { ask_ = want; ++gen_; } return false; }
        if (mem_ != nullptr && bytes_ >= want.bytes) return false;
        drop(f);
        ask_ = want; ++gen_;
        working_ = true;
        stop_ = false; wait_from_ = 0;
        return true;
    }
    // RV3 (LR236): the arm, before it sizes or makes anything. False: the worker's request is under way - it is told to stop
    // after the call it is in, and the arm looks again next frame (nothing waits here). What it brings then decides the
    // number of slots. LR235 planned first: a smaller block that came a moment later no longer suited the ring and was lost.
    bool settled(unsigned long long now, unsigned long long max_ms, unsigned long long &waited)
    {
        std::lock_guard<std::mutex> g(cs_);
        waited = wait_from_ != 0 ? now - wait_from_ : 0;
        if (!working_) { wait_from_ = 0; return true; }
        stop_ = true;
        if (wait_from_ == 0) wait_from_ = now;
        return now - wait_from_ >= max_ms;
    }
    ask current(unsigned &gen) { std::lock_guard<std::mutex> g(cs_); gen = gen_; return ask_; }
    bool wanted(unsigned gen) { std::lock_guard<std::mutex> g(cs_); return !closed_ && !planned_ && !stop_ && gen == gen_; }   // the worker, between two tries
    bool busy() { std::lock_guard<std::mutex> g(cs_); return working_; }
    // The worker has its answer. refused: nobody wants the block any more, the worker frees it. again: so does it, and
    // it starts over with current() - the picture grew. A block that comes while the ring is being planned is kept for it.
    handed finish(void *mem, std::size_t bytes, unsigned long long now, unsigned gen)
    {
        std::lock_guard<std::mutex> g(cs_);
        if (gen != gen_ && !closed_ && !planned_ && !stop_) return handed::again;
        working_ = false;
        if (mem == nullptr || closed_ || taken_) return handed::refused;
        mem_ = mem; bytes_ = bytes; at_ = now;
        return handed::kept;
    }
    void not_started() { std::lock_guard<std::mutex> g(cs_); working_ = false; }   // no thread could be made
    std::size_t plan() { std::lock_guard<std::mutex> g(cs_); planned_ = true; return bytes_; }   // the arm sizes its ring now
    void decided(bool keep) { std::lock_guard<std::mutex> g(cs_); keep_ = keep; }               // ... and choose_ring() said this
    template <class Free> void *take(std::uint64_t need, std::size_t &got, Free f)
    {
        std::lock_guard<std::mutex> g(cs_);
        planned_ = taken_ = true;
        if (mem_ == nullptr) return nullptr;
        if (need == 0 || need > bytes_ || !(keep_ || usable(need, bytes_))) { drop(f); return nullptr; }
        void *m = mem_; got = bytes_;
        mem_ = nullptr; bytes_ = 0;
        return m;
    }
    // Large pages are not used after all: nothing stays locked for them.
    template <class Free> bool discard(Free f)
    {
        std::lock_guard<std::mutex> g(cs_);
        planned_ = taken_ = true;
        const bool had = mem_ != nullptr;
        drop(f);
        return had;
    }
    // Never armed: give it back.
    template <class Free> bool expire(unsigned long long now, unsigned long long max_ms, Free f)
    {
        std::lock_guard<std::mutex> g(cs_);
        if (mem_ == nullptr || planned_ || now - at_ < max_ms) return false;
        drop(f); closed_ = true;
        return true;
    }
    // LR229: a new bridge session after one that never armed.
    void reopen() { std::lock_guard<std::mutex> g(cs_); if (!working_ && mem_ == nullptr) { closed_ = planned_ = taken_ = keep_ = stop_ = false; wait_from_ = 0; } }
    template <class Free> void close(Free f) { std::lock_guard<std::mutex> g(cs_); closed_ = true; drop(f); }
};

// Rounds bytes up to whole large pages; false when the page size is unusable or the result would not fit
// in a SIZE_T (the type VirtualAlloc takes).
inline bool rounded_size(std::uint64_t bytes, std::uint64_t page, std::uint64_t &out)
{
    out = 0;
    if (bytes == 0 || page == 0 || (page & (page - 1)) != 0) return false;   // a large page is a power of two
    if (bytes > std::numeric_limits<std::uint64_t>::max() - (page - 1)) return false;
    const std::uint64_t r = (bytes + page - 1) / page * page;
    if (r > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) return false;
    out = r;
    return true;
}

// At most this many large-page rings at once during one stream's startup check (RingRecheck makes up to
// four candidate rings; large pages came out even in every test, so two are enough to compare, and
// locked memory stays at two rings at most).
constexpr unsigned kMaxCandidates = 2;
inline bool may_make_candidate(unsigned large_rings_made_this_arm) { return large_rings_made_this_arm < kMaxCandidates; }

// LR169: a process-wide limit on locked large-page memory (rings in use, startup-check candidates,
// set-aside rings and rings kept by teardown, across every stream start of this game session).
constexpr unsigned kDefaultBudgetMB = 2048, kMinBudgetMB = 256, kMaxBudgetMB = 16384;
inline std::uint64_t budget_bytes(int mb)
{
    if (mb < (int)kMinBudgetMB || mb > (int)kMaxBudgetMB) mb = (int)kDefaultBudgetMB;
    return static_cast<std::uint64_t>(mb) << 20;
}
inline bool within_budget(std::uint64_t live, std::uint64_t add, std::uint64_t budget)
{
    return add <= budget && live <= budget - add;   // no overflow
}
inline bool ledger::add(std::uint64_t bytes, std::uint64_t budget)
{
    unsigned long long now = live_.load();
    do { if (!within_budget(now, bytes, budget)) return false; } while (!live_.compare_exchange_weak(now, now + (unsigned long long)bytes));
    return true;
}

// What a failure at a given step means: fall back to the shared heap, or stop (fail closed).
// The device being removed is never "fall back": nothing more may be made on it.
inline bool falls_back(bool device_removed) { return !device_removed; }

}   // namespace lp_policy
}   // namespace mgpu
