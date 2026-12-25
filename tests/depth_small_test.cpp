// LR239: SmallDepth's rules (src/depth_small.hpp).
#include "depth_small.hpp"
#include <cstdio>
using namespace mgpu::depth_small;
static int g_n = 0, g_bad = 0;
#define CK(x) do { ++g_n; if (!(x)) { ++g_bad; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static dims D(unsigned w, unsigned h) { dims d; d.w = w; d.h = h; return d; }
int main()
{
    const dims q = D(2560, 1440);
    CK(same(choose(D(1920, 1080), q), D(1920, 1080)));     // Rise at 75%
    CK(same(choose(D(1707, 960), q), D(1707, 960)));       // Quality
    CK(same(choose(D(1920, 1088), q), D(1920, 1088)));     // padded height
    CK(same(choose(D(853, 480), q), D(853, 480)));
    CK(whole(choose(q, q)));                               // native / DLAA
    CK(whole(choose(D(2432, 1368), q)));                   // 95%: not worth it
    CK(whole(choose(D(3840, 2160), q)));                   // supersampled
    CK(whole(choose(D(1024, 1024), q)));                   // shadow map
    CK(whole(choose(D(320, 180), q)));                     // a tiny buffer
    CK(whole(choose(D(0, 0), q)) && whole(choose(q, D(0, 0))));
    CK(same(unpack(pack(D(1920, 1080))), D(1920, 1080)) && pack(D(0, 0)) == 0u && whole(unpack(0u)));
    CK(same(copy_size(D(0, 0), q), q));
    CK(same(copy_size(D(1920, 1080), q), D(1920, 1080)));
    CK(same(copy_size(D(1920, 1080), D(1280, 720)), D(1280, 720)));   // never outside the texture

    follower f; dims now; const dims s = D(1920, 1080);
    for (unsigned i = 1; i < STEADY; ++i) CK(!f.step(now, s));
    CK(f.step(now, s)); now = s;                           // steady: told once
    CK(!f.step(now, s));
    for (unsigned i = 0; i < 5; ++i) CK(!f.step(now, D(0, 0)));       // a moment of something else
    CK(!f.step(now, s));
    for (unsigned i = 1; i < STEADY; ++i) CK(!f.step(now, D(0, 0)));  // counted from the start again
    CK(f.step(now, D(0, 0))); now = dims{};
    CK(!f.step(now, s));                                   // switched off, then on: waits again
    follower r; now = dims{};
    for (unsigned i = 1; i < STEADY; ++i) (void)r.step(now, s);
    CK(r.step(now, s));
    CK(r.step(dims{}, s));                                 // an effect reload lost it: at once
    follower a; now = dims{};                              // two buffers taking turns never get there
    for (unsigned i = 0; i < 200; ++i) CK(!a.step(now, (i & 1u) ? s : D(1280, 720)));
    std::printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad ? 1 : 0;
}
