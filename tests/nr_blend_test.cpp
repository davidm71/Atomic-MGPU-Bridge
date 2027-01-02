// BL1 (LR273): the rules of the blend (nr_blend.hpp). The shader itself is run on Direct3D 12 by hand, not here.
#include "nr_blend.hpp"
#include <cstdio>
using namespace mgpu::nrblend;
static int bad = 0;
static void ok(bool c, const char *what) { if (!c) { ++bad; printf("FAIL: %s\n", what); } }
static bool near_(float a, float b) { return std::fabs(a - b) < 1e-5f; }
static settings mk(bool on, int a, int d, int b, int k) { settings s; s.on = on; s.amount = a; s.detail = d; s.brighten = b; s.darken = k; return s; }
int main()
{
    ok(!DEFAULTS.on, "off by default");
    ok(!runs(DEFAULTS), "off: nothing runs");
    ok(!runs(mk(true, 100, 100, 100, 100)), "all of everything is DLSS 5's picture: nothing runs");
    settings on = DEFAULTS; on.on = true;
    ok(runs(on), "the first time it is switched on it does something");
    ok(runs(mk(true, 0, 100, 100, 100)), "amount 0 must run: it shows the game's picture");
    ok(!needs_broad(mk(true, 50, 100, 20, 100)), "no neighbourhood when fine detail follows");
    ok(!needs_broad(mk(true, 0, 60, 100, 100)), "no neighbourhood when nothing is added");
    ok(needs_broad(mk(true, 100, 60, 100, 100)), "neighbourhood for a share of fine detail");
    const settings c = clamped(mk(true, 400, 400, -3, 101));
    ok(c.on && c.amount == 100 && c.detail == 150 && c.brighten == 0 && c.darken == 100, "limits");
    for (float d = -3.0f; d <= 3.0f; d += 0.25f)
        for (float b = -1.0f; b <= 1.0f; b += 0.25f)
        {
            ok(near_(shaped(mk(true, 100, 100, 100, 100), d, b), d), "all: the whole change");
            ok(near_(shaped(mk(true, 0, 60, 100, 100), d, b), 0.0f), "amount 0: no change");
            ok(near_(shaped(mk(true, 100, 0, 100, 100), d, b), b), "no fine detail: the lighting alone");
            ok(near_(shaped(mk(true, 50, 100, 100, 100), d, b), 0.5f * d), "half");
            ok(shaped(mk(true, 100, 60, 0, 100), d, b) <= 0.0f, "brighter 0: never brighter");
            ok(shaped(mk(true, 100, 60, 100, 0), d, b) >= 0.0f, "darker 0: never darker");
            ok(near_(shaped(mk(true, 100, 60, 100, 100), d, d), d), "an even area keeps all of its change");
        }
    printf(bad ? "nr_blend: %d failed\n" : "nr_blend: all passed\n", bad);
    return bad != 0;
}
