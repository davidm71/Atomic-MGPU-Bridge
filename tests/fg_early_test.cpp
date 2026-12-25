// FE1: g++ -std=c++17 -Isrc tests/fg_early_test.cpp
#include "fg_early.hpp"
#include <cstdio>
using namespace mgpu::fgearly;
static int bad = 0, good = 0;
#define CHECK(x) do { if (x) ++good; else { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
int main()
{
    int d1 = 0, d2 = 0;
    key a; a.device = &d1; a.out_w = 1924; a.out_h = 1061; a.mv_w = 1924; a.mv_h = 1061; a.format = 28; a.depth_inverted = 1;
    CHECK(a.usable()); CHECK(a == a); CHECK(!key().usable());
    { key b = a; b.device = &d2; CHECK(!(a == b)); }
    { key b = a; b.out_w = 1920; CHECK(!(a == b)); }
    { key b = a; b.out_h = 1080; CHECK(!(a == b)); }
    { key b = a; b.mv_w = 960; CHECK(!(a == b)); }
    { key b = a; b.mv_h = 540; CHECK(!(a == b)); }
    { key b = a; b.format = 24; CHECK(!(a == b)); }
    { key b = a; b.depth_inverted = 0; CHECK(!(a == b)); b.depth_inverted = 7; CHECK(a == b); }
    { key b = a; b.transfer = 1; CHECK(!(a == b)); key c = b; c.transfer = 2; CHECK(b == c); }
    { key b = a; b.mv_w = 0; CHECK(!b.usable() && !wanted(1, 3, b)); }
    CHECK(wanted(1, 3, a)); CHECK(!wanted(0, 3, a)); CHECK(!wanted(1, 4, a)); CHECK(!wanted(1, 0, a));
    CHECK(wants_multi(4, true, false)); CHECK(wants_multi(3, true, false)); CHECK(!wants_multi(2, true, false));
    CHECK(!wants_multi(4, false, false)); CHECK(!wants_multi(4, true, true));
    std::printf("%d passed, %d failed\n", good, bad);
    return bad != 0;
}
