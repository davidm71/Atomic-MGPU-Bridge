// dx11_start.hpp - DXR1/DXR2 (LR229): which D3D11 device the producer belongs to. Free of Windows, tested in
// tests/dx11_start_test.cpp.
//
// Shadow of the Tomb Raider (DX11), 2026-12-24: the first D3D11 swap chain in the process was a 2x2 one of the Epic
// overlay's start-up test. The producer was built on it, went with it 2 ms later, and init() ran only once per launch:
// the real game, three minutes later, had no producer and the bridge closed again after a second, each time.
#pragma once

namespace mgpu
{
namespace dx11start
{
// Nobody plays in this: an overlay's or a launcher's test chain.
inline bool test_chain(unsigned w, unsigned h) { return w < 320u || h < 200u; }

enum class act { none, build, resize, pause, resume };
struct facts
{
    bool wanted = false;      // DX11=1
    bool up = false;          // a producer is running
    bool failed = false;      // it stopped at an error in this launch
    bool same = false;        // the chain has the size and format it runs at
    bool ring_made = false;   // the stream has armed at the old size
    bool paused = false;      // RC4 (LR234): the game went to another size after that
    bool stream_over = false; // the one stream of this launch has run and ended
    unsigned w = 0, h = 0;
};
// A D3D11 swap chain was made or resized.
inline act on_chain(const facts &f)
{
    if (!f.wanted || test_chain(f.w, f.h) || f.failed) return act::none;
    if (!f.up) return f.stream_over ? act::none : act::build;
    if (f.same) return f.paused ? act::resume : act::none;
    return f.ring_made ? act::pause : act::resize;   // RC4 (LR234): was "stop" - for good, with the last picture left on screen
}
}   // namespace dx11start
}   // namespace mgpu
