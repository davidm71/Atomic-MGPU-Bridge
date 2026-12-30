// Atomic MGPU Bridge - LR264 (LM1): which frame a ring slot's mid-frame copy belongs to.
//
// The vector copy and the HUD-less copy are recorded early in the game's frame, on whatever thread the engine uses, and
// mark the slot of the frame to come. The end of the frame before (another thread, often at the same moment) hands the next
// slot over. Until LR263 the ring of six fixed slots (RingAdaptive=0) announced the frame number first and wiped the slot's
// marks after: a copy that came in between was wiped, and its frame went out as if it had none. (The adaptive ring wiped
// first, under the gate.)
// Now: wiped first, then announced - and a mark is the FRAME NUMBER, not a yes, and only ever goes up. So a copy that was
// held up and marks late can neither claim a later frame nor take away its mark. Atomics only: nobody waits.
#pragma once
#include <atomic>

namespace mgpu
{
namespace lane_mark
{
using u64 = unsigned long long;
template <unsigned N> struct lane
{
    std::atomic<u64> tag[N] = {};
    void wipe(unsigned slot) { tag[slot].store(0ull, std::memory_order_release); }
    // The copy for `frame` is recorded into `slot`. True: the first one of that frame.
    bool mark(unsigned slot, u64 frame)
    {
        u64 was = tag[slot].load(std::memory_order_relaxed);
        while (was < frame)
            if (tag[slot].compare_exchange_weak(was, frame, std::memory_order_release, std::memory_order_relaxed)) return true;
        return false;
    }
    bool holds(unsigned slot, u64 frame) const { return frame != 0ull && tag[slot].load(std::memory_order_acquire) == frame; }
};
struct nothing { void operator()() const {} };
// Frame `done` is sealed; `next` is the slot of done + 1. between: for the test only.
template <class A, class B, class Between = nothing>
void hand_over(std::atomic<u64> &produced, u64 done, unsigned next, A &vectors, B &scene, Between between = Between{})
{
    vectors.wipe(next); scene.wipe(next);
    between();
    produced.store(done, std::memory_order_release);   // from here on a copy finds the next slot
}
}   // namespace lane_mark
}   // namespace mgpu
