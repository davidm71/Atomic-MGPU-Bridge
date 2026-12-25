// mv_source.hpp - MVS1 (LR231): where the motion vectors on screen come from, for the CTRL+ALT+H panel. Free of
// Windows, tested in tests/mv_source_test.cpp.
#pragma once

namespace mgpu
{
namespace mvsource
{
enum kind : int { unknown = 0, off = 1, game = 2, estimated = 3 };

// Fed once per frame the neural card takes. A single frame without vectors is normal (a scene cut, a late copy), so
// GRACE frames in a row must miss before the panel says OFF.
class tracker
{
    kind shown_ = unknown;
    unsigned missed_ = 0u;
    unsigned long long last_frame_ = ~0ull;
public:
    static const unsigned GRACE = 30u;
    // now: what this frame came with (off = nothing). Returns what to show. The same frame asked twice counts once.
    kind frame(unsigned long long f, kind now)
    {
        if (f == last_frame_) return shown_;
        last_frame_ = f;
        if (now == game || now == estimated) { missed_ = 0u; shown_ = now; }
        else if (missed_ < GRACE && ++missed_ >= GRACE) shown_ = off;
        return shown_;
    }
};
inline const char *word(int k) { return k == game ? "ENABLED" : k == estimated ? "ESTIMATED" : k == off ? "OFF" : nullptr; }
}   // namespace mvsource
}   // namespace mgpu
