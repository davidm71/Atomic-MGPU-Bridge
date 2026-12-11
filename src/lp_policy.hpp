// lp_policy.hpp - LR168: the decisions behind RingLargePages, kept free of Windows so they are tested
// on their own (tests/lp_policy_test.cpp). The D3D12 / Win32 calls are in gpu1_context.cpp (namespace lp).
#pragma once
#include <cstdint>
#include <cstddef>
#include <limits>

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

// What a failure at a given step means: fall back to the shared heap, or stop (fail closed).
// The device being removed is never "fall back": nothing more may be made on it.
inline bool falls_back(bool device_removed) { return !device_removed; }

}   // namespace lp_policy
}   // namespace mgpu
