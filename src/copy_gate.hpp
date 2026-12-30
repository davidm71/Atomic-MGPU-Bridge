// Atomic MGPU Bridge - LR262 (CG1): the gate in front of the mid-frame copies.
//
// Two copies are recorded in the middle of the game's frame: the motion vectors and the scene without the HUD. Until
// LR261 both took ONE mutex with try_lock, so that the memory they write could not be freed or remapped under them. An
// engine that records its frame on several threads (Cyberpunk 2077) reaches both at the same moment; the second found
// the mutex busy and left its copy out. Measured 2026-12-29: 361 of 1200 frames without the HUD-less copy, every one of
// them a lock skip. Neural rendering then got the picture WITH the HUD and the game's last effects for that frame, and
// the clean scene for the next: the picture flickered, and frame generation lost the pairs on both sides.
//
// The two copies never had to keep each other out. They share the gate now; whoever frees or remaps the memory takes it
// alone, as before. A copy that meets such an owner tries again for at most wait_us and then leaves, as before: the
// game's thread never waits without a bound.
#pragma once
#include <chrono>
#include <mutex>
#include <shared_mutex>
#include <immintrin.h>

namespace mgpu
{
namespace copy_gate
{
using gate = std::shared_mutex;
constexpr int wait_us = 50;   // the owner's usual work is a few microseconds

// For a copy. An engaged lock: go ahead. Not engaged: leave the copy out and count it.
inline std::shared_lock<gate> enter(gate &g)
{
    std::shared_lock<gate> l(g, std::try_to_lock);
    if (l.owns_lock()) return l;
    const auto t0 = std::chrono::steady_clock::now();
    do
    {
        for (int i = 0; i < 16; ++i) _mm_pause();
        if (l.try_lock()) break;
    } while (std::chrono::steady_clock::now() - t0 < std::chrono::microseconds(wait_us));
    return l;
}
} // namespace copy_gate
} // namespace mgpu
