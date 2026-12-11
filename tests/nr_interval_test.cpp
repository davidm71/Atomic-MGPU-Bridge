// nr_interval_test.cpp - NE1. Which real frames are neural-rendered and which
// show the warped last neural frame (src/nr_interval.hpp).
#include "nr_interval.hpp"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace mgpu::nr_interval;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static in ok(int n)
{
    in c;
    c.interval = n; c.nr_on = true; c.plain_path = true; c.mv_ok = true; c.hist_ok = true;
    c.fresh = false; c.reused_since_nr = 0; c.age = 1;
    return c;
}

// Simulates the stage over `frames` real frames, one game frame apart, and
// returns the pattern: 'N' neural, 'R' reused.
static std::string run(int n, int frames, int no_mv_at = -1, int fresh_at = -1)
{
    std::string p;
    bool have = false;
    unsigned reused = 0;
    unsigned long long age = 0;
    for (int f = 0; f < frames; ++f)
    {
        in c = ok(n);
        c.hist_ok = have;
        c.reused_since_nr = reused;
        c.age = age + 1;
        c.mv_ok = (f != no_mv_at);
        c.fresh = (f == fresh_at);
        if (reuse(c)) { p += 'R'; ++reused; ++age; }
        else { p += 'N'; have = true; reused = 0; age = 0; }
    }
    return p;
}

// ---- LR108: the controller after failures, skips and refusals ----
// Drives tracker + decide the way gpu1_context.cpp does, frame by frame.
// ev: 'n' neural ok, 'f' neural FAILED (NR, SR or the foveated pass), 'x'
// warp could not run, 'o' frame shown without NR (menu / stage off), 'k' NR ok
// but the copy could not be taken. Returns the pattern N / R / - (no NR).
static std::string drive(int n, const char *ev, unsigned long long *last_span = nullptr)
{
    tracker t;
    std::string p;
    unsigned long long g = 100;   // game frames, one per real frame
    for (const char *e = ev; *e; ++e, ++g)
    {
        if (*e == 'o') { t.skipped(); p += '-'; continue; }
        in c = ok(n);
        c.hist_ok = t.kept_fi != 0ull;
        c.fresh = t.fresh;
        c.reused_since_nr = t.reused;
        c.age = t.age(g);
        if (reuse(c))
        {
            const bool warped = (*e != 'x');
            t.reused_frame(warped);
            p += warped ? 'R' : '!';
        }
        else
        {
            if (last_span) *last_span = t.span(g);
            const bool good = (*e != 'f');
            t.neural(good, good && *e != 'k', g);
            p += good ? 'N' : 'F';
        }
    }
    return p;
}

static void test_tracker()
{
    // the steady pattern through the controller is the same as decide alone
    CHECK(drive(2, "nnnnnn") == "NRNRNR");
    CHECK(drive(3, "nnnnnn") == "NRRNRR");
    // a FAILED neural frame is never followed by a reuse: the frame after it is
    // neural, and the older good frame is not warped onto the screen (LR108's
    // Priority 1 - before, the count reset and the old kept frame was reused)
    CHECK(drive(2, "nnfnnn") == "NRFNRN");
    CHECK(drive(3, "nnnfnn") == "NRRFNR");
    // (an event only matters on a frame that ends up neural: a reused frame has no NR to fail)
    // two failures in a row: still never a reuse
    CHECK(drive(2, "nnffnn") == "NRFFNR");
    // a warp that could not run: the next frame is neural, not a second reuse
    CHECK(drive(3, "nxnnnn") == "N!NRRN");
    // a frame shown without NR (a menu): nothing from before it is reused
    CHECK(drive(2, "nnonnn") == "NR-NRN");
    // NR ok but no copy taken: nothing to reuse, the next frame is neural again
    CHECK(drive(2, "knnn") == "NNRN");
    // NR / SR / TC1 vectors span from the last GOOD neural frame
    { unsigned long long sp = 0; drive(2, "nnf", &sp); CHECK(sp == 2); }        // F at 102: span since 100
    { unsigned long long sp = 0; drive(2, "nnfn", &sp); CHECK(sp == 3); }       // the N after it: since 100 too
    tracker t;
    CHECK(t.span(50) == 1 && t.age(50) == 0 && t.fresh);
    t.neural(true, true, 10);
    CHECK(t.kept_fi == 10 && t.last_nr_fi == 10 && !t.fresh && t.age(12) == 2 && t.span(12) == 2);
    CHECK(t.span(500) == 64);                      // a resync, not motion
    CHECK(t.age(10) == 0 && t.age(9) == 0);        // not after the kept frame: no basis
    t.neural(false, false, 11);
    CHECK(t.kept_fi == 0 && t.fresh && t.last_nr_fi == 10);
    t.reset();
    CHECK(t.kept_fi == 0 && t.last_nr_fi == 0 && t.reused == 0 && t.fresh);
}

// ---- LR108: descriptor-set lifetime ----
// A model of the neural queue: lists are recorded in order, each signals
// fence value i+1; the GPU completes them some time later. The warp writes set
// (i & 1) at record time. `depth` = how many lists may be in flight when the
// next is recorded. The bridge records only after the previous list completed
// (depth 1). Returns how many records would overwrite a set still in use if
// unguarded, and checks the guard (set_free) catches every one of them.
static int overwrites(int depth, int frames, int *guarded)
{
    unsigned long long completed = 0, last_use[2] = { 0, 0 };
    std::vector<unsigned long long> inflight;
    int bad = 0, caught = 0;
    for (int i = 0; i < frames; ++i)
    {
        while ((int)inflight.size() >= depth) { completed = inflight.front(); inflight.erase(inflight.begin()); }
        const unsigned par = (unsigned)i & 1u;
        const unsigned long long fv = (unsigned long long)i + 1ull;
        const bool in_use = last_use[par] > completed;   // the truth
        if (in_use) ++bad;
        if (!set_free(completed, last_use[par])) { ++caught; continue; }   // refused: not written, not submitted with it
        last_use[par] = fv;
        inflight.push_back(fv);
    }
    if (guarded) *guarded = caught;
    return bad;
}

static void test_descriptors()
{
    int g = 0;
    CHECK(overwrites(1, 1000, &g) == 0 && g == 0);   // the bridge: one list in flight - never
    CHECK(overwrites(2, 1000, &g) == 0 && g == 0);   // two sets cover two in flight too
    CHECK(overwrites(3, 1000, &g) > 0 && g > 0);     // deeper: the guard is what prevents it
    { int a = 0; const int b = overwrites(3, 1000, &a); CHECK(a == b); }   // and it catches every case
    CHECK(set_free(5, 5) && set_free(6, 5) && !set_free(4, 5));
    CHECK(set_free(0, 0));                            // a set never used is free
    CHECK(set_free(~0ull, 5));                        // device removed: nothing runs any more
}

// ---- LR108: how far the reprojection rule is off, by kind of motion ----
// A synthetic camera moves a point across a 2560x1440 screen. The game's
// vector at frame g is the exact one-frame motion (where the point was at
// g-1). The warp at k frames after the kept frame reads uv + k * mv (the
// rule). The error is the distance, in pixels, between where it reads and
// where the point really was k frames ago.
struct motion { double x0, y0, vx, vy, ax, ay, roll; };   // px, px/frame, px/frame^2, rad/frame (about the centre)
static void pos(const motion &m, double t, double &x, double &y)
{
    const double cx = 1280.0, cy = 720.0;
    double px = m.x0 + m.vx * t + 0.5 * m.ax * t * t, py = m.y0 + m.vy * t + 0.5 * m.ay * t * t;
    const double a = m.roll * t, dx = px - cx, dy = py - cy;
    x = cx + dx * std::cos(a) - dy * std::sin(a);
    y = cy + dx * std::sin(a) + dy * std::cos(a);
}
static double err_px(const motion &m, int k)
{
    const double W = 2560.0, H = 1440.0, g = 10.0;   // "now" = frame 10
    double xn, yn, xp, yp, xk, yk;
    pos(m, g, xn, yn); pos(m, g - 1.0, xp, yp); pos(m, g - (double)k, xk, yk);
    // the vector in MV-texture pixels at half resolution, scale 1
    const unsigned mvw = 1280, mvh = 720;
    const float mvx = (float)((xp - xn) * mvw / W), mvy = (float)((yp - yn) * mvh / H);
    float ou = 0, ov = 0;
    reproject((float)(xn / W), (float)(yn / H), mvx, mvy, (float)k, (float)k, mvw, mvh, ou, ov);
    return std::hypot((double)ou * W - xk, (double)ov * H - yk);
}

static void test_motion()
{
    const motion pan{ 600, 400, 12, 0, 0, 0, 0 };             // steady 12 px/frame pan
    const motion acc{ 600, 400, 12, 0, 3, 0, 0 };             // speeding up by 3 px/frame each frame
    const motion roll{ 2000, 1100, 0, 0, 0, 0, 0.01 };        // 0.57 deg/frame roll, point 900 px off centre
    // k = 1 (NrInterval 2, neural card keeping up): the rule IS the game's own vector - exact
    CHECK(err_px(pan, 1) < 0.05 && err_px(acc, 1) < 0.05 && err_px(roll, 1) < 0.05);
    // a steady pan stays exact for any k
    CHECK(err_px(pan, 2) < 0.05 && err_px(pan, 3) < 0.05);
    // acceleration and rotation drift with k: the rule holds the last frame's motion
    const double a2 = err_px(acc, 2), a3 = err_px(acc, 3), r2 = err_px(roll, 2), r3 = err_px(roll, 3);
    CHECK(a2 > 2.5 && a2 < 3.5);      // 3 px/frame^2: off by one frame's change (3 px) at k = 2
    CHECK(a3 > a2);
    CHECK(r2 > 0.05 && r2 < 0.5);     // a 0.57 deg/frame roll 900 px out: a fraction of a pixel at k = 2
    CHECK(r3 > r2);
    std::printf("  motion error (px): k=1 0, pan k=3 %.2f, accel 3px/f^2 k=2 %.2f k=3 %.2f, roll .57deg/f k=2 %.2f k=3 %.2f\n",
                err_px(pan, 3), a2, a3, r2, r3);
}

// ---- LR124: when the warp's counts are read ----
// A reused frame's warp finds a cut (most of the picture unusable). Its counts
// are ready once that frame's list has finished, which is before the next
// decision. LR123 read them inside the NEXT warp - after the next decision -
// so at NrInterval 3 the frame right after a cut was still reused (and at 2
// the cut changed nothing). LR124 reads them first (nrreuse::poll).
static std::string cut_run(int n, int frames, int cut_at, bool poll_first)
{
    std::string p;
    bool have = false, fresh = false, pending_cut = false;
    unsigned reused = 0;
    for (int f = 0; f < frames; ++f)
    {
        if (poll_first && pending_cut) { fresh = true; pending_cut = false; }
        in c = ok(n);
        c.hist_ok = have; c.reused_since_nr = reused; c.age = reused + 1u;
        c.fresh = fresh; fresh = false;
        if (reuse(c))
        {
            if (!poll_first && pending_cut) { fresh = true; pending_cut = false; }   // LR123: read inside this warp
            p += 'R'; ++reused;
            if (f == cut_at) pending_cut = true;
        }
        else { p += 'N'; have = true; reused = 0; }
    }
    return p;
}
static void test_cut_timing()
{
    // the warp at frame 1 sees a cut
    CHECK(cut_run(3, 6, 1, false) == "NRRNRR");   // LR123: frame 2 reused anyway
    CHECK(cut_run(3, 6, 1, true)  == "NRNRRN");   // LR124: frame 2 neural
    CHECK(cut_run(2, 6, 1, true)  == "NRNRNR");   // at 2 the next frame is due anyway
}

// ---- LR124 (NA1): the motion guard ----
static void test_guard()
{
    adapt_params p;   // 5 %, 8 px, calm 2
    guard g;
    CHECK(g.unsettled());                        // nothing measured yet: neural
    g.measure(p, 1000, 10, 3000, 1);             // 1 %, 3 px
    CHECK(!g.unsettled());
    g.measure(p, 1000, 60, 3000, 1);             // 6 % unusable: over
    CHECK(g.unsettled() && g.trips == 1);
    g.step(); CHECK(g.unsettled());              // 1 calm frame left
    g.step(); CHECK(!g.unsettled());             // two frames later, free
    g.measure(p, 1000, 0, 9000, 1);              // 9 px a frame: over
    CHECK(g.unsettled() && g.trips == 2);
    g.reset(); g.measure(p, 1000, 0, 9000, 2);   // 9 px over TWO game frames = 4.5 a frame
    CHECK(!g.unsettled());
    g.measure(p, 0, 0, 0, 1);                    // an empty count is ignored
    CHECK(!g.unsettled());
    adapt_params p0; p0.calm = 0;                // calm 0 still holds the next frame
    guard h; h.measure(p0, 100, 50, 0, 1); CHECK(h.unsettled()); h.step(); CHECK(!h.unsettled());
}

// A run of real frames with a scene: motion[f] px/frame, rej[f] % unusable.
// Every frame is measured (reused: the warp; neural: the probe) and the
// measurement is read before the NEXT decision, as gpu1_context does.
static std::string adapt_run(int n, const std::vector<double> &motion, const std::vector<double> &rej)
{
    adapt_params p;
    guard g;
    std::string out;
    bool have = false;
    unsigned reused = 0;
    for (size_t f = 0; f < motion.size(); ++f)
    {
        in c = ok(n);
        c.hist_ok = have; c.reused_since_nr = reused; c.age = reused + 1u;
        c.unsettled = g.unsettled();
        const bool r = reuse(c);
        g.step();
        // measured only with a kept frame to measure against (the warp, or the
        // probe before keep() - the first neural frame of a run has none)
        if (have) g.measure(p, 10000, (unsigned long long)(rej[f] * 100.0), (unsigned long long)(motion[f] * 10000.0), 1);
        if (r) { out += 'R'; ++reused; } else { out += 'N'; have = true; reused = 0; }
    }
    return out;
}
static void test_adapt_scenes()
{
    // still (1 px), a fast pan (20 px) for 8 frames, still again
    std::vector<double> m, r;
    for (int i = 0; i < 8; ++i)  { m.push_back(1.0);  r.push_back(0.5); }
    for (int i = 0; i < 8; ++i)  { m.push_back(20.0); r.push_back(3.0); }
    for (int i = 0; i < 10; ++i) { m.push_back(1.0);  r.push_back(0.5); }
    const std::string a2 = adapt_run(2, m, r), a3 = adapt_run(3, m, r);
    // frame 0 neural (nothing measured); still: the usual pattern
    CHECK(a2.substr(0, 8) == "NNRNRNRN");
    CHECK(a3.substr(0, 8) == "NNRRNRRN");
    // the pan's first frame can be reused (nothing has seen it yet); every
    // frame after it is neural for the whole pan
    CHECK(a2.substr(9, 7) == "NNNNNNN");
    CHECK(a3.substr(9, 7) == "NNNNNNN");
    // the pan ends at frame 16: frames 16 and 17 measure calm, 18 may reuse
    CHECK(a2.substr(16, 2) == "NN" && a2.find('R', 16) == 18);
    CHECK(a3.substr(16, 2) == "NN" && a3.find('R', 16) == 18);
    // disocclusion alone (still camera, something moving across) also holds it neural
    std::vector<double> m2(12, 1.0), r2(12, 0.5);
    for (int i = 4; i < 9; ++i) r2[i] = 12.0;
    const std::string d2 = adapt_run(2, m2, r2);
    CHECK(d2.substr(5, 6) == "NNNNNN");
}

// ---- LR109: even timing (NE2) ----
// The display side of NrInterval 2: game frames every T ms, a neural frame is
// ready nr ms after capture, a reused one wr ms after. Returns the largest
// difference between consecutive gaps of the real frames on screen (0 = even).
static double uneven(int n, double T, double nr, double wr, bool hold, int frames = 60)
{
    level lv;
    std::vector<double> shown;
    for (int i = 0; i < frames; ++i)
    {
        const double cap = i * T;
        const bool neural = (i % n) == 0;
        const double d = neural ? nr : wr;
        double h = 0.0;
        if (neural) lv.neural(d);
        else if (hold) h = lv.hold(d, T);
        shown.push_back(cap + d + h);
    }
    double worst = 0.0;
    for (size_t i = 12; i + 1 < shown.size(); ++i)   // after the first measurements
    {
        const double g1 = shown[i] - shown[i - 1], g2 = shown[i + 1] - shown[i];
        if (std::fabs(g2 - g1) > worst) worst = std::fabs(g2 - g1);
    }
    return worst;
}

// LR110: the hold at the hand-off point is limited to end 1 ms before the next
// game frame is due (T after this frame's capture). Returns the worst gap
// difference, and checks no hold ever runs into the next frame.
static double uneven_src(int n, double T, double nr, double wr, bool *overran)
{
    level lv;
    std::vector<double> out;
    *overran = false;
    for (int i = 0; i < 60; ++i)
    {
        const double cap = i * T;
        const bool neural = (i % n) == 0;
        const double d = neural ? nr : wr;
        double h = 0.0;
        if (neural) lv.neural(d);
        else { double lim = T - 1.0 - d; if (lim > 30.0) lim = 30.0; h = lv.hold(d, lim); }
        if (h > 0.0 && cap + d + h > cap + T - 1.0 + 1e-9) *overran = true;   // a HOLD past the margin
        out.push_back(cap + d + h);
    }
    double worst = 0.0;
    for (size_t i = 12; i + 1 < out.size(); ++i)
        worst = std::fmax(worst, std::fabs((out[i + 1] - out[i]) - (out[i] - out[i - 1])));
    return worst;
}

// LR116: the field case - 40 fps (25 ms), capture -> hand-off 74 ms on neural
// frames, NR 5 ms, warp 0.2 ms. The game frame reaches the bridge ~69 ms after
// capture; the bridge then works 5 ms (neural) or 0.2 ms (reused).
static void test_deep_pipeline()
{
    const double T = 25.0, lat = 69.0, nr = 5.0, wr = 0.2;
    level lv;
    unsigned held_old = 0, held_new = 0;
    std::vector<double> out_new, out_old;
    for (int i = 0; i < 80; ++i)
    {
        const double cap = i * T, start = cap + lat;
        const bool neural = (i % 2) == 0;
        const double ready = start + (neural ? nr : wr), d = ready - cap;
        double h_old = 0.0, h_new = 0.0;
        if (neural) lv.neural(d);
        else
        {
            double lim_old = T - 1.0 - d; if (lim_old > 30.0) lim_old = 30.0;   // LR110-LR115: from capture
            h_old = lv.hold(d, lim_old);
            h_new = lv.hold(d, hold_limit(T, ready - start));                  // LR116: from the bridge's start
            if (h_old > 0.0) ++held_old;
            if (h_new > 0.0) ++held_new;
        }
        out_old.push_back(ready + h_old);
        out_new.push_back(ready + h_new);
    }
    CHECK(held_old == 0u);                 // what the field log showed: "0 held"
    CHECK(held_new >= 35u);                // now every reused frame (after the first few measurements)
    double w_old = 0.0, w_new = 0.0;
    for (size_t i = 12; i + 1 < out_new.size(); ++i)
    {
        w_old = std::fmax(w_old, std::fabs((out_old[i + 1] - out_old[i]) - (out_old[i] - out_old[i - 1])));
        w_new = std::fmax(w_new, std::fabs((out_new[i + 1] - out_new[i]) - (out_new[i] - out_new[i - 1])));
    }
    CHECK(std::fabs(w_old - 9.6) < 0.01);  // gaps 20.2 / 29.8 ms
    CHECK(w_new < 0.01);                   // even
    // the hold always ends before the next frame reaches the bridge
    CHECK(hold_limit(25.0, 0.2) == 23.8 && hold_limit(25.0, 30.0) == 0.0 && hold_limit(0.0, 1.0) == 0.0);
    CHECK(hold_limit(100.0, 1.0) == 30.0);
    std::printf("  deep pipeline (40 fps, 74 ms): reused frames held - LR115 rule %u, LR116 rule %u; gap jump %.1f -> %.1f ms\n",
                held_old, held_new, w_old, w_new);
}

static void test_level()
{
    {
        bool over = false;
        CHECK(uneven_src(2, 20.0, 10.0, 1.0, &over) < 0.01 && !over);   // the usual case: even
        CHECK(uneven_src(3, 20.0, 10.0, 1.0, &over) < 0.01 && !over);
        CHECK(uneven_src(2, 16.7, 15.0, 1.0, &over) < 0.01 && !over);   // NR 15 of 16.7 ms: still even
        // NR nearly the whole frame time: the 1 ms margin wins - gaps 11.2 / 12.8 ms
        // instead of 1.2 / 22.8 without the hold; never into the next frame
        const double u = uneven_src(2, 12.0, 11.8, 1.0, &over);
        CHECK(!over && std::fabs(u - 1.6) < 0.01);
        CHECK(std::fabs(uneven(2, 12.0, 11.8, 1.0, false) - 21.6) < 0.01);
    }
    // the problem: 50 fps, NR 10 ms, warp 1 ms -> gaps 11 / 29 (18 ms apart)
    CHECK(std::fabs(uneven(2, 20.0, 10.0, 1.0, false) - 18.0) < 0.01);
    // with the hold: even
    CHECK(uneven(2, 20.0, 10.0, 1.0, true) < 0.01);
    CHECK(uneven(3, 20.0, 10.0, 1.0, true) < 0.01);
    // every frame neural: nothing to do, and the hold never runs
    CHECK(uneven(1, 20.0, 10.0, 1.0, true) < 0.01);
    // NR slower than half the frame time still evens out (hold capped at T)
    CHECK(uneven(2, 12.0, 11.0, 1.0, true) < 0.01);
    level lv;
    CHECK(lv.hold(1.0, 20.0) == 0.0);             // nothing measured yet: no hold
    for (int i = 0; i < 4; ++i) lv.neural(10.0);
    CHECK(std::fabs(lv.hold(1.0, 20.0) - 9.0) < 1e-9);
    CHECK(lv.hold(12.0, 20.0) == 0.0);            // already later than a neural frame: none
    CHECK(lv.hold(9.9, 20.0) == 0.0);             // under 0.25 ms: not worth a timer
    CHECK(std::fabs(lv.hold(1.0, 5.0) - 5.0) < 1e-9);   // capped
    CHECK(lv.hold(1.0, 0.0) == 0.0 && lv.hold(-1.0, 20.0) == 0.0);
    lv.neural(-3.0); lv.neural(500.0);            // impossible: ignored
    CHECK(std::fabs(lv.delay - 10.0) < 1e-9);
    lv.neural(18.0);                              // follows slowly (1/8)
    CHECK(std::fabs(lv.delay - 11.0) < 1e-9);
    lv.reset();
    CHECK(lv.n == 0 && lv.hold(1.0, 20.0) == 0.0);
}

// LR171 (NE3): still overlays on reused frames when the HUD is in the picture
static void test_hud_hold()
{
    using namespace mgpu::nr_interval;
    const hud_params p;
    // a HUD pixel: same colour where it was, the moved scene under it differs a lot
    CHECK(hud_still_pixel(0.0f, 0.30f, 6.0f, p));
    CHECK(hud_still_pixel(0.03f, 0.10f, 6.0f, p));        // 2*0.03 + 0.04 = 0.10: on the line
    CHECK(!hud_still_pixel(0.03f, 0.0999f, 6.0f, p));
    // the scene itself: it changed where it was, the warp found it again
    CHECK(!hud_still_pixel(0.25f, 0.01f, 6.0f, p));
    // a flat area (sky, a wall): unchanged in both places - nothing to hold, warp as usual
    CHECK(!hud_still_pixel(0.0f, 0.0f, 6.0f, p));
    CHECK(!hud_still_pixel(0.01f, 0.03f, 6.0f, p));
    // a HUD element that changed (a counter ticking): not still, moves with the scene
    CHECK(!hud_still_pixel(0.20f, 0.30f, 6.0f, p));
    // no real motion: the warp barely moves the pixel, so nothing to hold
    CHECK(!hud_still_pixel(0.0f, 0.30f, 0.49f, p));
    CHECK(hud_still_pixel(0.0f, 0.30f, 0.5f, p));
    // edges: held by the centre, or by 3 of 8 still neighbours
    CHECK(hud_hold(true, 0, p));
    CHECK(hud_hold(false, 3, p));
    CHECK(!hud_hold(false, 2, p));
    // colour difference: largest channel, 0..1; HDR float values compressed first
    { const float a[3] = {0.5f, 0.5f, 0.5f}, b[3] = {0.5f, 0.6f, 0.45f};
      CHECK(std::fabs(hud_diff(a, b, false) - 0.1f) < 1e-5f); }
    { const float a[3] = {4.0f, 0.0f, 0.0f}, b[3] = {8.0f, 0.0f, 0.0f};   // 0.8 vs 0.889
      CHECK(std::fabs(hud_diff(a, b, true) - (8.0f / 9.0f - 0.8f)) < 1e-5f);
      CHECK(hud_diff(a, b, true) < hud_diff(a, b, false)); }
    { const float a[3] = {-1.0f, 0.0f, 0.0f}, b[3] = {0.0f, 0.0f, 0.0f};  // negatives clamp to 0
      CHECK(hud_diff(a, b, false) == 0.0f); }
    CHECK(hud_value(1e9f, true) <= 1.0f);
}

int main()
{
    // NrInterval 1 is exactly the old behaviour: never reuse
    CHECK(run(1, 9) == "NNNNNNNNN");
    CHECK(decide(ok(1)) == why::every);
    // 1 in 2 and 1 in 3; the first frame is always neural (nothing kept yet)
    CHECK(run(2, 8) == "NRNRNRNR");
    CHECK(run(3, 9) == "NRRNRRNRR");
    // out-of-range settings are clamped
    CHECK(clamp_n(0) == 1 && clamp_n(-5) == 1 && clamp_n(7) == 3);
    CHECK(run(9, 6) == "NRRNRR");
    // a frame without vectors is neural, and the count starts again after it
    CHECK(run(2, 7, 3) == "NRNNRNR");
    // a fresh request (NR reset, a cut, a change) forces a neural frame
    CHECK(run(3, 8, -1, 2) == "NRNRRNRR");

    // each refusal, with the reason it reports
    { in c = ok(2); c.nr_on = false;   CHECK(decide(c) == why::nr_off); }
    { in c = ok(2); c.plain_path = false; CHECK(decide(c) == why::path); }
    { in c = ok(2); c.mv_ok = false;   CHECK(decide(c) == why::no_mv); }
    { in c = ok(2); c.hist_ok = false; CHECK(decide(c) == why::no_hist); }
    { in c = ok(2); c.fresh = true;    CHECK(decide(c) == why::fresh); }
    { in c = ok(2); c.reused_since_nr = 1; CHECK(decide(c) == why::due); }
    { in c = ok(3); c.reused_since_nr = 1; CHECK(decide(c) == why::reuse); }
    { in c = ok(3); c.reused_since_nr = 2; CHECK(decide(c) == why::due); }
    // age in GAME frames: a stall or skipped frames stretch the warp - refused past 2 x N
    { in c = ok(2); c.age = 4; CHECK(decide(c) == why::reuse); }
    { in c = ok(2); c.age = 5; CHECK(decide(c) == why::stale); }
    { in c = ok(3); c.age = 6; CHECK(decide(c) == why::reuse); }
    { in c = ok(3); c.age = 7; CHECK(decide(c) == why::stale); }
    { in c = ok(2); c.age = 0; CHECK(decide(c) == why::stale); }   // the same game frame again: no motion basis
    CHECK(max_age(1) == 2 && max_age(2) == 4 && max_age(3) == 6);

    // a camera cut: most of the picture could not be reused
    CHECK(!cut(0, 0));
    CHECK(!cut(1000, 600));
    CHECK(cut(1000, 601));

    for (int w = 0; w < WHY_N; ++w) CHECK(text((why)w)[0] != '?');
    // LR124: the guard's refusal, and its place in the order
    { in c = ok(2); c.unsettled = true; CHECK(decide(c) == why::unsettled); }
    { in c = ok(2); c.unsettled = true; c.fresh = true; CHECK(decide(c) == why::fresh); }
    { in c = ok(3); c.unsettled = true; c.reused_since_nr = 2; CHECK(decide(c) == why::unsettled); }
    { in c = ok(1); c.unsettled = true; CHECK(decide(c) == why::every); }   // NrInterval 1: untouched
    test_cut_timing();
    test_guard();
    test_adapt_scenes();

    test_tracker();
    test_descriptors();
    test_motion();
    test_level();
    test_deep_pipeline();
    test_hud_hold();

    std::printf("nr_interval_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
