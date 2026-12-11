// LR168: RingLargePages decisions (src/lp_policy.hpp).
#include "lp_policy.hpp"
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <limits>

static unsigned checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++fails; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

int main()
{
    using namespace mgpu::lp_policy;
    const std::uint64_t MB2 = 2ull << 20;
    std::uint64_t r = 1;
    // Rounding to whole 2 MB pages.
    CHECK(rounded_size(707854336ull, MB2, r) && r == 708837376ull);   // LR167 Black Myth ring, 12 slots
    CHECK(r % MB2 == 0 && r >= 707854336ull && r - 707854336ull < MB2);
    CHECK(rounded_size(MB2, MB2, r) && r == MB2);
    CHECK(rounded_size(1, MB2, r) && r == MB2);
    CHECK(rounded_size(MB2 + 1, MB2, r) && r == 2 * MB2);
    CHECK(!rounded_size(0, MB2, r) && r == 0);                          // nothing to allocate
    CHECK(!rounded_size(100, 0, r));                                    // no large pages on this system
    CHECK(!rounded_size(100, 3 * (1ull << 20), r));                    // not a power of two
    CHECK(!rounded_size(std::numeric_limits<std::uint64_t>::max(), MB2, r));   // would overflow
    CHECK(!rounded_size(std::numeric_limits<std::uint64_t>::max() - MB2 + 2, MB2, r));
    if (sizeof(std::size_t) < 8) CHECK(!rounded_size(1ull << 33, MB2, r));     // too big for a 32-bit SIZE_T
    for (std::uint64_t b = 1; b < 64 * MB2; b += 1234567ull) {                 // exhaustive-ish sweep
        CHECK(rounded_size(b, MB2, r));
        CHECK(r % MB2 == 0 && r >= b && r - b < MB2);
    }
    // Candidate cap: two large-page rings at most per stream start.
    CHECK(may_make_candidate(0) && may_make_candidate(1) && !may_make_candidate(2) && !may_make_candidate(3));
    CHECK(kMaxCandidates == 2);
    // Fault injection mapping.
    CHECK(fault_from(0) == fault::none && fault_from(9) == fault::none && fault_from(-1) == fault::none);
    for (int i = 1; i <= 8; ++i) CHECK(static_cast<int>(fault_from(i)) == i && std::strcmp(fault_name(fault_from(i)), "none") != 0);
    CHECK(std::strcmp(fault_name(fault::none), "none") == 0);
    // Device removal never falls back.
    CHECK(falls_back(false) && !falls_back(true));
    // LR169: process-wide budget.
    CHECK(budget_bytes(2048) == (2048ull << 20) && budget_bytes(0) == (2048ull << 20) && budget_bytes(100) == (2048ull << 20));
    CHECK(budget_bytes(99999) == (2048ull << 20) && budget_bytes(256) == (256ull << 20) && budget_bytes(16384) == (16384ull << 20));
    const std::uint64_t B = budget_bytes(2048), ring = 708837376ull;
    CHECK(within_budget(0, ring, B) && within_budget(ring, ring, B) && within_budget(2 * ring, ring, B) && !within_budget(3 * ring, ring, B));   // 676 MB rings: three fit in 2 GB, four do not
    CHECK(within_budget(B - ring, ring, B) && !within_budget(B - ring + 1, ring, B));
    CHECK(!within_budget(0, B + 1, B) && within_budget(0, B, B));
    CHECK(!within_budget(std::numeric_limits<std::uint64_t>::max(), 1, B));   // no wrap-around
    CHECK(!within_budget(1, std::numeric_limits<std::uint64_t>::max(), B));
    std::printf("lp_policy: %u checks, %u failed\n", checks, fails);
    return fails ? 1 : 0;
}
