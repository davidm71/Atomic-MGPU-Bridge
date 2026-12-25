// mv_source_test.cpp - MVS1 (LR231).
#include "mv_source.hpp"
#include <cstdio>
#include <cstring>
using namespace mgpu::mvsource;
static int good = 0, bad = 0;
#define CHECK(c) do { if (c) ++good; else { ++bad; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main()
{
    {
        tracker t; unsigned long long f = 0;
        CHECK(word(t.frame(++f, off)) == nullptr);                       // too early to say: no line
        CHECK(!std::strcmp(word(t.frame(++f, game)), "ENABLED"));
        for (unsigned i = 0; i + 1 < tracker::GRACE; ++i) t.frame(++f, off);
        CHECK(t.frame(f, off) == game);                                  // short gap, and the same frame again
        CHECK(t.frame(++f, off) == off && !std::strcmp(word(off), "OFF"));
        CHECK(t.frame(++f, game) == game);                               // back at once
        for (unsigned i = 0; i < tracker::GRACE - 1; ++i) t.frame(++f, off);
        CHECK(t.frame(++f, game) == game);
        CHECK(t.frame(++f, off) == game);                                // the count started again
        CHECK(!std::strcmp(word(t.frame(++f, estimated)), "ESTIMATED"));
    }
    { tracker t; kind k = unknown; for (unsigned f = 1; f <= tracker::GRACE; ++f) k = t.frame(f, off); CHECK(k == off); }
    std::printf("mv_source_test: %d passed, %d failed\n", good, bad);
    return bad ? 1 : 0;
}
