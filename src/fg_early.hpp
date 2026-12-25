// fg_early.hpp - FE1 (LR221, FGEarlySetup): when may AMD frame generation contexts made ahead of time be used?
// Free of Windows and D3D12 so it can be tested anywhere (tests/fg_early_test.cpp).
#pragma once

namespace mgpu
{
namespace fgearly
{
// Everything AMD's context is created from. One difference and the early one is thrown away.
struct key
{
    const void *device = nullptr;
    unsigned long long out_w = 0;
    unsigned out_h = 0, mv_w = 0, mv_h = 0;
    int format = 0;
    int depth_inverted = 0;
    unsigned transfer = 0;
    bool operator==(const key &o) const
    {
        return device == o.device && out_w == o.out_w && out_h == o.out_h && mv_w == o.mv_w && mv_h == o.mv_h &&
               format == o.format && (depth_inverted != 0) == (o.depth_inverted != 0) &&
               (transfer != 0u) == (o.transfer != 0u);   // only "HDR or not" goes into the context
    }
    bool usable() const { return device != nullptr && out_w != 0 && out_h != 0 && mv_w != 0 && mv_h != 0; }
};

// Is there anything to make early? setting: FGEarlySetup; fg_mode: FrameGen (3 = AMD).
inline bool wanted(int setting, unsigned fg_mode, const key &k) { return setting == 1 && fg_mode == 3u && k.usable(); }
// The rebuilt DLL's context (3x/4x) is needed as well, unless AMD's slot itself holds the rebuilt build.
inline bool wants_multi(int multiplier, bool rebuilt_present, bool slot_is_rebuilt)
{
    return multiplier > 2 && rebuilt_present && !slot_is_rebuilt;
}
}   // namespace fgearly
}   // namespace mgpu
