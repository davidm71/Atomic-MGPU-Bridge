// dx11_start_test.cpp - DXR1/DXR2 (LR229).
#include "dx11_start.hpp"
#include <cstdio>
using namespace mgpu::dx11start;
static int good = 0, bad = 0;
#define CHECK(c) do { if (c) ++good; else { ++bad; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct sim   // the producer as dx11_producer.cpp drives it
{
    bool up = false, failed = false, armed = false, over = false, paused = false; unsigned w = 0, h = 0; int builds = 0, resizes = 0;
    void chain(unsigned cw, unsigned ch)
    {
        facts f; f.wanted = true; f.up = up; f.failed = failed; f.same = up && cw == w && ch == h; f.ring_made = armed; f.paused = paused; f.stream_over = over; f.w = cw; f.h = ch;
        switch (on_chain(f)) {
        case act::build: up = true; w = cw; h = ch; ++builds; break;
        case act::resize: w = cw; h = ch; ++resizes; break;
        case act::pause: paused = true; break;         // the picture is hidden, the producer keeps its size
        case act::resume: paused = false; break;
        case act::none: break; }
    }
    void device_gone() { up = false; if (armed) over = true; }
};
int main()
{
    {   // the log: 2x2 test chain, then the game, its resolution change in the menu, its chain made anew twice
        sim s; s.chain(2, 2); CHECK(!s.up && s.builds == 0);
        s.chain(2560, 1440); CHECK(s.up && s.builds == 1);
        s.chain(2880, 1620); CHECK(s.resizes == 1 && s.w == 2880 && !s.failed);
        s.chain(2880, 1620); s.chain(2880, 1620); CHECK(s.builds == 1 && s.resizes == 1 && !s.failed);
    }
    { sim s; s.chain(1280, 720); s.device_gone(); s.chain(2560, 1440); CHECK(s.up && s.builds == 2 && s.w == 2560); }   // a real test device first
    { sim s; s.chain(2560, 1440); s.armed = true; s.chain(1920, 1080); CHECK(s.paused && !s.failed && s.resizes == 0 && s.w == 2560);
      s.chain(1280, 720); CHECK(s.paused); s.chain(2560, 1440); CHECK(!s.paused && s.builds == 1); s.chain(2560, 1440); CHECK(!s.paused); }   // RC4: armed
    { sim s; s.chain(2560, 1440); s.armed = true; s.device_gone(); s.chain(2560, 1440); CHECK(!s.up && s.builds == 1); }   // the game closed
    { facts f; f.w = 2560; f.h = 1440; CHECK(on_chain(f) == act::none); }                                                // DX11=0
    CHECK(test_chain(1, 1) && test_chain(2, 2) && !test_chain(640, 480) && !test_chain(1280, 720));
    std::printf("dx11_start_test: %d passed, %d failed\n", good, bad);
    return bad ? 1 : 0;
}
