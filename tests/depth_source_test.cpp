// GD1 (LR277): g++ -std=c++17 -Isrc tests/depth_source_test.cpp
#include "depth_source.hpp"
#include <cmath>
#include <cstdio>
#include <initializer_list>
using namespace mgpu::depth_source;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
int main()
{
    rect o;
    CHECK(part(1280, 720, false, {}, o) && o.x == 0 && o.y == 0 && o.w == 1280 && o.h == 720);            // not told: all of it
    CHECK(part(1280, 720, true, {}, o) && o.w == 1280 && o.h == 720);                                     // told nothing
    CHECK(part(3840, 2160, true, { 0, 0, 2560, 1440 }, o) && o.w == 2560 && o.h == 1440);                 // dynamic resolution
    CHECK(part(3840, 2160, true, { 1920, 1080, 1920, 1080 }, o) && o.x == 1920 && o.y == 1080);           // exactly to the corner
    CHECK(!part(3840, 2160, true, { 1921, 0, 1920, 1080 }, o));                                           // over the edge
    CHECK(!part(1280, 720, true, { 0, 0, 1920, 1080 }, o));                                               // larger than the texture
    CHECK(!part(1280, 720, true, { 0xFFFFFFF0u, 0, 32, 32 }, o));                                         // no wrap-around
    CHECK(!part(8, 8, false, {}, o) && !part(1280, 720, true, { 0, 0, 4, 4 }, o));                        // a stand-in
    CHECK(read_format(39) == 41 && read_format(40) == 41 && read_format(41) == 41);
    CHECK(read_format(19) == 21 && read_format(20) == 21 && read_format(44) == 46 && read_format(45) == 46);
    CHECK(read_format(53) == 56 && read_format(55) == 56 && read_format(54) == 54);
    CHECK(read_format(0) == 0 && read_format(34) == 0 && read_format(28) == 0 && read_format(42) == 0);

    // LR279: distances
    CHECK(!distances(false, -1, false) && !distances(true, 1, false) && distances(true, 0, false) && distances(true, -1, false) && !distances(true, 0, true));
    CHECK(depth_only(40) && depth_only(20) && !depth_only(41) && !depth_only(39));
    const auto near_ = [](float a, float b) { return std::fabs(a - b) < 1e-4f * (1 + std::fabs(b)); };
    {   // the game's own camera: reversed, endless, near 0.05; left-handed, right-handed, transposed
        float lh[16] = { 1,0,0,0, 0,2,0,0, 0,0,0,1, 0,0,0.05f,0 }, rh[16] = { 1,0,0,0, 0,2,0,0, 0,0,0,-1, 0,0,0.05f,0 }, tp[16] = { 1,0,0,0, 0,2,0,0, 0,0,0,0.05f, 0,0,1,0 };
        for (const float *m : { lh, rh, tp })
        { const lens l = from_matrix(m, true); CHECK(l.game); CHECK(near_(bent(l, 1), 0.05f)); CHECK(near_(bent(l, -10), 0.005f)); CHECK(bent(l, 0) == 0 && bent(l, 1e31f) == 0 && bent(l, 0.01f) == 1); }
        CHECK(!from_matrix(lh, false).game);   // the other direction than the game announced: not believed
    }
    {   // not reversed, near 0.1, far 1000
        const float a = 1000 / 999.9f, b = -100 / 999.9f; float m[16] = { 1,0,0,0, 0,2,0,0, 0,0,a,1, 0,0,b,0 };
        const lens l = from_matrix(m, false); CHECK(l.game && near_(bent(l, 1000), 1) && near_(bent(l, 0.1f) + 1, 1) && bent(l, 0) == a / 1);
    }
    {   // no matrix, zeros, an orthographic one: the stand-in keeps order and ratio
        float z[16] = {}, o[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        for (const float *m : { (const float *)nullptr, (const float *)z, (const float *)o })
        { const lens l = from_matrix(m, true); CHECK(!l.game && near_(bent(l, 5) / bent(l, 10), 2) && bent(l, 0) == 0); const lens k = from_matrix(m, false); CHECK(!k.game && bent(k, 5) < bent(k, 10) && bent(k, 0) == 1); }
    }

    {   // none yet: the tap's; then one per frame
        chooser c; CHECK(!c.frame(0, true)); CHECK(!c.frame(0, true));
        for (unsigned long long i = 1; i < 100; ++i) CHECK(c.frame(i, true));
        CHECK(c.frame(99, true));                                       // one frame of grace
        CHECK(!c.frame(99, true) && !c.frame(99, true));                // DLSS stopped (menu): the tap's
        CHECK(c.frame(100, true));
    }
    {   // a game that prepares ahead: 2, 0, 2, 0
        chooser c; unsigned long long n = 0;
        for (int i = 0; i < 50; ++i) { n += 2; CHECK(c.frame(n, true)); CHECK(c.frame(n, true)); }
    }
    {   // SmallDepth changed its size between the two: not this frame's map
        chooser c; CHECK(!c.frame(1, false)); CHECK(c.frame(2, true));
        c.clear(); CHECK(!c.frame(0, true));
    }
    {   // LR278: a new texture takes nothing until a map is in it, however many the old one had
        chooser c; for (unsigned long long i = 1; i < 500; ++i) CHECK(c.frame(i, true));
        c.clear(); for (int i = 0; i < 5; ++i) CHECK(!c.frame(0, true));
        CHECK(c.frame(1, true)); CHECK(c.frame(1, true)); CHECK(!c.frame(1, true));
    }
    {   // LR278: off and on again: the old map is not taken, not even once
        chooser c; for (unsigned long long i = 1; i < 50; ++i) CHECK(c.frame(i, true));
        c.stale(49); CHECK(!c.frame(49, true)); CHECK(c.frame(50, true));
        c.stale(51); CHECK(!c.frame(51, true)); CHECK(c.frame(52, true));   // one drawn between on and the next frame: waits for its successor
    }
    {   // LR281, LR282: judging a map
        const auto make = [](float (*f)(int), float end = 0) { look l(end); for (int i = 0; i < 1000; ++i) l.add(f(i)); for (int i = 0; i < 1000; ++i) l.again(f(i)); return l; };
        const look scene = make([](int i) { return 0.001f + i * 1e-5f; }), zero = make([](int) { return 0.0f; }), flat39 = make([](int) { return 0.0039f; });
        const look nan_ = make([](int i) { return i % 10 ? 0.0f : std::nanf(""); }), junk = make([](int i) { return (float)i; });
        const look sky90 = make([](int i) { return i < 900 ? 0.0f : 0.01f + i * 1e-5f; }), specks = make([](int i) { return i < 990 ? 0.0f : 0.01f + i * 1e-5f; });
        const look stuck = make([](int i) { return i < 985 ? 0.3f : 0.01f + i * 1e-5f; }), fwd = make([](int i) { return i < 990 ? 1.0f : 0.9f; }, 1.0f);
        const both none; reason w;
        CHECK(judge_map(scene, 0, &zero, &none) == verdict::good && judge_map(scene, -1, &nan_, &none) == verdict::good && judge_map(scene, 0, nullptr, nullptr) == verdict::good);   // 007
        CHECK(judge_map(zero, 0, &zero, &none) == verdict::unknown && judge_map(zero, 0, nullptr, nullptr) == verdict::unknown && judge_map(flat39, 0, &flat39, &none) == verdict::unknown);   // menus
        CHECK(judge_map(zero, 0, &scene, &none, &w) == verdict::bad && w == reason::empty); CHECK(judge_map(junk, 0, &zero, &none, &w) == verdict::bad && w == reason::values);
        CHECK(judge_map(zero, 0, &nan_, &none) == verdict::unknown && judge_map(zero, 0, &junk, &none) == verdict::unknown);   // ReShade's own junk is no evidence
        // the audit's map: 99% zeros, 1% real
        CHECK(judge_map(specks, 0, &scene, &none, &w) == verdict::bad && w == reason::empty); CHECK(judge_map(stuck, 0, &scene, &none) == verdict::bad && judge_map(fwd, 0, &scene, &none) == verdict::bad);
        // sky is no evidence: most of the picture, or nearly all of it in both
        CHECK(sky90.covered() > 0.09f && sky90.covered() < 0.11f); CHECK(judge_map(sky90, 0, &sky90, &none) == verdict::good && judge_map(specks, 0, &specks, &none) == verdict::unknown && judge_map(specks, 0, nullptr, nullptr) == verdict::unknown);
        // not-a-number in the game's texture, replaced by 0 before we look
        CHECK(judge_map(sky90, 0.9f, nullptr, nullptr, &w) == verdict::bad && w == reason::values); CHECK(judge_map(sky90, 0.01f, nullptr, nullptr) == verdict::good);
        // a part missing: only when the two agree on the rest
        both p; p.pairs = 300; p.agree = 295; p.shown = 1000; p.missing = 400; CHECK(judge_map(sky90, 0, &scene, &p, &w) == verdict::bad && w == reason::parts);
        p.agree = 160; CHECK(judge_map(sky90, 0, &scene, &p) == verdict::good); p.agree = 295; p.missing = 100; CHECK(judge_map(sky90, 0, &scene, &p) == verdict::good); p.pairs = 20; p.agree = 20; p.missing = 900; CHECK(judge_map(sky90, 0, &scene, &p) == verdict::good);

        decider d; CHECK(!d.add(verdict::bad) && d.add(verdict::bad) && d.rejected);                        // never good: two looks
        CHECK(!d.add(verdict::unknown) && !d.add(verdict::good) && d.add(verdict::good) && !d.rejected);   // back after two
        for (int i = 0; i < 4; ++i) { CHECK(!d.add(verdict::bad)); } CHECK(!d.add(verdict::good)); for (int i = 0; i < 4; ++i) { CHECK(!d.add(verdict::bad)); } CHECK(d.add(verdict::bad) && d.rejected);
        decider m; for (int i = 0; i < 99; ++i) { CHECK(!m.add(verdict::unknown)); } CHECK(!m.rejected);    // a long menu decides nothing
        // the audit's case: bad looks far apart are not one piece of evidence; one or two that say nothing do not end it
        decider e; e.add(verdict::good); for (int i = 0; i < 20; ++i) { CHECK(!e.add(verdict::bad)); for (int k = 0; k < 3; ++k) { CHECK(!e.add(verdict::unknown)); } } CHECK(!e.rejected);
        for (int i = 0; i < 4; ++i) { CHECK(!e.add(verdict::bad)); CHECK(!e.add(verdict::unknown)); CHECK(!e.add(verdict::unknown)); } CHECK(e.add(verdict::bad) && e.rejected);
    }
    std::printf(bad ? "%d FAILED\n" : "depth_source: all OK\n", bad);
    return bad != 0;
}
