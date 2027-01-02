#pragma once
#include <atomic>
// LR267 (DD1): which way the depth buffer runs - reversed (far = 0) or standard (far = 1).
//
// Three sources. The game's announcement: bit 3 of the create flags it hands its own DLSS, a fact its own picture depends on.
// mgpu.ini's DepthInverted. And R244's three samples of the picture's depth, which correct mgpu.ini for the next launch.
// The announcement wins when there is one; the samples then only report, because they have been wrong (The Witcher 3).
// Without an announcement (no DLSS in the game, or not started yet when the stream arms) everything is as before.

namespace mgpu::depthdir
{
constexpr unsigned FLAG_INVERTED = 1u << 3;   // NVSDK_NGX_DLSS_Feature_Flags_DepthInverted

// LR268: the announcement belongs to one DLSS feature (upscaler or Ray Reconstruction) and goes with it. A new one whose flags
// cannot be read starts without an announcement, never with the one before it. Written on the game's threads, read at the arm;
// lock-free.
// LR271: handle, flags and state are ONE word, so every change is one step: an evaluate of a feature that has just been released
// or replaced (NGX calls come from several threads) can no longer bring its flags back. Before any create or release was seen -
// the add-on came in late - the first evaluate is still believed, and its handle is the owner from then on.
class announcement
{
    static constexpr unsigned long long FLAGS = 0x3fffull, KNOWN = 1ull << 14, SEEN = 1ull << 15;   // bits 16-63: the handle, a user-mode address
    std::atomic<unsigned long long> word{ 0ull };
    static constexpr unsigned long long who(unsigned long long handle) { return handle << 16; }
    static constexpr unsigned long long owner(unsigned long long w) { return w & ~0xffffull; }
public:
    void created(unsigned long long handle, bool readable, unsigned flags)
    {
        word.store(who(handle) | SEEN | (readable ? KNOWN | (flags & FLAGS) : 0ull), std::memory_order_release);
    }
    // An evaluate that carries the flags fills a gap (Streamline keeps them there); it does not overrule the create.
    void evaluated(unsigned long long handle, unsigned flags)
    {
        unsigned long long w = word.load(std::memory_order_acquire);
        while ((w & KNOWN) == 0ull && handle != 0ull && (w == 0ull || owner(w) == who(handle)))
            if (word.compare_exchange_weak(w, who(handle) | (w & SEEN) | KNOWN | (flags & FLAGS), std::memory_order_acq_rel, std::memory_order_acquire)) return;
    }
    void released(unsigned long long handle)
    {
        unsigned long long w = word.load(std::memory_order_acquire);
        while (handle != 0ull && owner(w) == who(handle))
            if (word.compare_exchange_weak(w, SEEN, std::memory_order_acq_rel, std::memory_order_acquire)) return;
    }
    bool get(unsigned &flags) const
    {
        const unsigned long long w = word.load(std::memory_order_acquire);
        if ((w & KNOWN) == 0ull) return false;
        flags = (unsigned)(w & FLAGS);
        return true;
    }
};

struct choice
{
    int  inverted;    // 0 or 1: what this session uses
    bool from_game;   // the game said so
    bool differs;     // and mgpu.ini says otherwise
};
// enabled: DepthFromGame. contract: the game itself has started DLSS. known / flags: the create flags seen.
constexpr choice choose(bool enabled, bool contract, bool known, unsigned flags, int ini)
{
    const int i = ini != 0 ? 1 : 0;
    if (!enabled || !contract || !known) return { i, false, false };
    const int g = (flags & FLAG_INVERTED) != 0u ? 1 : 0;
    return { g, true, g != i };
}
// May R244 rewrite DepthInverted? reads: -1 no verdict, 0 standard, 1 reversed.
constexpr bool may_rewrite(int reads, int in_effect, bool from_game, bool written)
{
    return reads >= 0 && reads != in_effect && !from_game && !written;
}
}   // namespace mgpu::depthdir
