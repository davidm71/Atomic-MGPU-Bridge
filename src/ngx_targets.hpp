// ngx_targets.hpp - NT1 (LR230): one hook per NVIDIA function that is handed out, not one per NAME. Free of Windows,
// tested in tests/ngx_targets_test.cpp.
//
// "NVSDK_NGX_D3D11_EvaluateFeature" exists in several DLLs at once: NVIDIA's core, and nvngx_dlss, nvngx_dlssd and
// nvngx_dlssg, which the core loads and asks for the same names. The hook kept one real address per name, so the last
// one asked for won: in Shadow of the Tomb Raider (DX11) the game's own DLSS call went straight into nvngx_dlssd.dll
// (Ray Reconstruction) and the game crashed. Each address now has a slot and a small function of its own.
// LR232: the D3D12 names too - the same crash in the same game with DX12 on.
#pragma once
#include <atomic>

namespace mgpu
{
namespace ngxtargets
{
template <unsigned N>
class targets
{
    std::atomic<void *> t_[N] = {};
public:
    static const unsigned CAPACITY = N;
    // The slot of this address; a free one is taken the first time. -1 = none left (then it is not hooked).
    int slot_for(void *real)
    {
        if (real == nullptr) return -1;
        for (unsigned i = 0; i < N; ++i)
        {
            void *cur = t_[i].load(std::memory_order_acquire);
            if (cur == real) return (int)i;
            if (cur == nullptr)
            {
                if (t_[i].compare_exchange_strong(cur, real, std::memory_order_acq_rel) || cur == real) return (int)i;
            }
        }
        return -1;
    }
    void *real(unsigned i) const { return i < N ? t_[i].load(std::memory_order_acquire) : nullptr; }
};
// The core calls the DLL behind it through the same hooks, on the same thread: only the outermost call is the game's.
class nest
{
    unsigned &d_;
public:
    explicit nest(unsigned &depth) : d_(depth) { ++d_; }
    ~nest() { --d_; }
    nest(const nest &) = delete;
    nest &operator=(const nest &) = delete;
    bool outermost() const { return d_ == 1u; }
};
}   // namespace ngxtargets
}   // namespace mgpu
