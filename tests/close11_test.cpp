// NX1/NX2 (LR274): close11.hpp.
#include "close11.hpp"
#include <cstdio>
#include <cstring>
using namespace mgpu::close11;
int main()
{
    int bad = 0; auto ok = [&](bool c, const char *w) { if (!c) { ++bad; printf("FAIL: %s\n", w); } };
    ok(counts(true, true, true), "the scene's DLSS counts");
    ok(!counts(true, true, false), "frame generation alone does not");
    ok(!counts(false, true, true) && !counts(true, false, true), "a failed create does not");
    ok(std::strcmp(why(true, false), why(false, true)) != 0 && std::strcmp(why(true, true), why(true, false)) != 0 &&
       std::strcmp(why(false, false), "-") == 0, "the reasons are told apart");
    printf(bad ? "close11: %d failed\n" : "close11: all passed\n", bad); return bad != 0;
}
