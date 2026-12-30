// seal_check.hpp - LR250 (SK1): what the seal in a frame's slot says about that frame.
//
// Every frame crosses with a seal: its number, its slot, its size. The neural card copies the seal
// in the same list as the frame's work, so it can be read when that work has finished - before the
// frame is published, and without another wait. Only `valid` may be shown or counted as an arrival.
//
// `expected` must be the slot the ring records give for the SEAL's frame (the frame ledger when
// adaptive, the fixed order otherwise), never a guess from the six logical places.
//
// Kept free of D3D12 so it can be tested anywhere (tests/seal_check_test.cpp).
#pragma once

namespace mgpu
{
namespace seal_check
{
enum class verdict : unsigned
{
    valid = 0,
    unreadable,    // the read-back could not be mapped
    bad_magic,     // nothing of ours at that place
    older,         // the frame before it is still there: announced before its copy landed
    wrong_slot,    // the right number, sealed for another slot
    overwritten,   // a newer frame that the game recorded into this very slot: we were slow
    unexpected,    // a newer number that this slot was never given (an earlier session, damage)
    contract,      // the right frame, but of another size or format
    count
};
inline const char *name(verdict v)
{
    static const char *const n[] = { "valid", "unreadable", "bad magic", "older frame", "wrong slot", "overwritten", "unexpected frame", "contract mismatch" };
    return v < verdict::count ? n[(unsigned)v] : "?";
}

struct seen
{
    bool readable = false, magic = false, contract = false;
    unsigned long long frame = 0;   // the number in the seal
    unsigned slot = 0;              // the slot in the seal
};

// f was read from `slot`. recorded = the newest frame the game has recorded.
inline verdict check(unsigned long long f, unsigned slot, const seen &g, unsigned expected, unsigned long long recorded)
{
    if (!g.readable) return verdict::unreadable;
    if (!g.magic || f == 0ull) return verdict::bad_magic;
    if (g.frame < f) return verdict::older;
    if (g.frame > f)
        return g.frame <= recorded && expected == slot && g.slot == slot ? verdict::overwritten : verdict::unexpected;
    if (g.slot != slot || expected != slot) return verdict::wrong_slot;
    return g.contract ? verdict::valid : verdict::contract;
}

inline bool ok(verdict v) { return v == verdict::valid; }
// Can an announcement made too early look like this? Our own slowness, a failed map and a size change cannot.
inline bool suspects_announcement(verdict v)
{
    return v == verdict::bad_magic || v == verdict::older || v == verdict::wrong_slot || v == verdict::unexpected;
}

// LR253: every refusal, whatever the reason - an unreadable seal was left out of the summary.
struct tally
{
    unsigned long long refused = 0, by[(unsigned)verdict::count] = {};
    void note(verdict v) { if (v < verdict::count) { ++by[(unsigned)v]; if (!ok(v)) ++refused; } }
    unsigned long long of(verdict v) const { return v < verdict::count ? by[(unsigned)v] : 0ull; }
};

// May the present gate open for the frame just consumed? Not for one that was refused or whose GPU work was
// not produced: the output texture then holds it, half of it, or nothing new, and the GPU may still be writing.
// With the device gone it opens all the same: the present that then fails is what ends the bridge in order.
inline bool may_present(bool good, bool device_removed) { return good || device_removed; }

// Shown frames refused in a row. At STOP the stream ends and the game's own frames return: a picture
// that stands still for good is worse than no neural picture.
constexpr unsigned STOP = 120u;
struct run
{
    unsigned refused = 0;
    bool note(bool valid) { refused = valid ? 0u : refused + 1u; return refused == STOP; }   // true once: stop now
};

// What the screen may take. Restored when the frame that wrote it is refused.
struct publication
{
    unsigned long long ready = 0;
    unsigned set = 0, count = 0, show = 0;
    bool gen = false;
};
// The state to keep after frame f was checked: its own, or what was there before it.
inline publication settle(const publication &before, const publication &now, unsigned long long f, bool valid)
{
    return !valid && now.ready == f ? before : now;
}
}   // namespace seal_check
}   // namespace mgpu
