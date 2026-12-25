// flight_test.cpp - FL1 (LR241): the recorder's ring under several writers, and
// the analyser's verdicts on made-up frames whose cause is known.
#include "flight.hpp"
#include <memory>
#include <thread>
using namespace mgpu::flight;
static int g_n = 0, g_bad = 0;
#define CK(x) do { ++g_n; if (!(x)) { ++g_bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static event E(unsigned ty, unsigned wh, double ms, unsigned long long fr, std::initializer_list<double> f = {}, double dur = 0, int slot = -1, unsigned flags = 0)
{
    event e; e.ty = (unsigned char)ty; e.wh = (unsigned char)wh; e.qpc = (long long)((ms + 1000.0) * 10000.0); e.frame = fr;
    e.dur_us = (unsigned)(dur * 1000.0); e.slot = (signed char)slot; e.flags = (unsigned char)flags;
    unsigned i = 0; for (double x : f) e.f[i++] = (float)x;
    return e;
}
struct bad { double game = 0, limiter = 0, xfer = 0, nr = 0, present = 0, wake = 0, report = 0, pick = 0; bool drop = false; unsigned flags = 0; };
// 25 ms frames, 4x (6.25 ms steps). Frame `hit` carries the fault.
static void run(analyser &a, unsigned frames, unsigned hit, const bad &b)
{
    double t = 0, last = 0;
    for (unsigned i = 1; i <= frames; ++i)
    {
        const bool h = i == hit;
        const double own = 18 + (h ? b.game : 0), lim = (h && b.game > 0) ? 0 : 6.8 + (h ? b.limiter : 0);
        t += own + lim + 0.2;
        a.feed(E(G_FRAME, GAME, t, 0, { own + lim + 0.2, own, lim, 0.2 }));
        double u = t + 0.2; a.feed(E(G_DONE, GAME, u, i, {}, 0.2));
        const double x = 3 + (h ? b.xfer : 0); u += x + 0.1; a.feed(E(B_SEEN, BRIDGE, u, i, { x, 0.1 }, 0, (int)(i % 6)));
        a.feed(E(OP, BRIDGE, u, 0, {}, 0.05, OP_WINDOW));
        u += 0.5; a.feed(E(B_NRSUB, BRIDGE, u, i, { 0.5 }));
        const double nr = 5 + (h ? b.nr : 0); u += nr; a.feed(E(B_NRDONE, BRIDGE, u, i, { nr }));
        u += 0.1; a.feed(E(B_HAND, BRIDGE, u, i, { 3 }));
        if (h && b.drop) a.feed(E(B_DROP, BRIDGE, u, i - 1, { 20, 1, 3, 1, PS_PRESENT, 12, 20, 1 }, 0, 2));
        const double pk = 0.05 + (h ? b.pick : 0); u += pk; a.feed(E(P_PICK, SHOW, u, i, { 2, pk, 3 }));
        if (h && b.report > 0) { u += b.report; a.feed(E(OP, SHOW, u, 0, {}, b.report, OP_REPORT30)); }
        for (unsigned k = 0; k < 4; ++k)
        {
            double wk = (h && k == 1) ? b.wake : 0.1, pc = 0.3 + ((h && k == 0) ? b.present : 0);
            double s = (k == 0 ? u : (std::max)(last, u + 6.25 * k - 0.35)) + wk + pc;
            if (k) a.feed(E(P_WAKE, SHOW, s - pc, i, { 6, wk, 0 }));
            const double gap = last > 0 ? s - last : 0;
            a.feed(E(P_SHOW, SHOW, s, i, { 0, 0, 0, 0.1, 0.1, pc, gap, 6.25 }, pc + 0.2, -1, h ? b.flags : 0));
            if (gap > 12.5 && !(h && b.flags)) a.feed(E(P_HITCH, SHOW, s, i, { gap, 6.25 }));
            last = s;
        }
    }
}
static unsigned cause(const bad &b)
{
    analyser a(10000.0);
    run(a, 120, 90, b);
    unsigned r = 999;
    // read the verdict text back
    const std::string o = a.take(true, [](long long) { return std::string("t"); });
    for (unsigned s = 0; s < ST_N; ++s) if (o.find(std::string("cause: ") + stage_name(s)) != std::string::npos) { r = s; break; }
    if (r == 999) std::printf("[%s]\n", o.substr(0, 200).c_str());
    return r;
}
int main()
{
    // one writer
    {
        auto r = std::make_unique<ring<256>>();
        for (unsigned i = 0; i < 1000; ++i) r->push(E(OP, GAME, i, i));
        unsigned long long at = 0; unsigned n = 0; unsigned long long expect = 744; bool ok = true;
        const auto lost = drain(*r, at, [&](const event &e) { ok = ok && e.frame == expect++; ++n; });
        CK(lost == 744); CK(n == 256); CK(ok); CK(at == 1000);
        CK(drain(*r, at, [&](const event &) { ++n; }) == 0 && n == 256);
    }
    // four writers and a reader at once: nothing torn, nothing counted twice
    {
        auto r = std::make_unique<ring<16384>>();
        std::atomic<bool> stop{ false };
        std::atomic<unsigned long long> got{ 0 }, bad_{ 0 }, lost{ 0 };
        const unsigned per = 20000;
        std::thread rd([&] {
            unsigned long long at = 0;
            auto sink = [&](const event &e) { ++got; for (float x : e.f) if (x != (float)(e.frame % 1000)) { ++bad_; break; } };
            while (!stop) { lost += drain(*r, at, sink); std::this_thread::yield(); }
            lost += drain(*r, at, sink);
        });
        std::vector<std::thread> w;
        for (unsigned t = 0; t < 4; ++t) w.emplace_back([&, t] {
            for (unsigned i = 0; i < per; ++i)
            { event e; e.ty = OP; e.wh = (unsigned char)t; e.frame = i; for (float &x : e.f) x = (float)(i % 1000); r->push(e); if (i % 64 == 0) std::this_thread::yield(); }
        });
        for (auto &x : w) x.join();
        stop = true; rd.join();
        CK(bad_ == 0); CK(got + lost == 4ull * per); CK(got > 0);
    }
    bad b;
    b = {}; b.game = 25;    CK(cause(b) == ST_GAME);
    b = {}; b.limiter = 20; CK(cause(b) == ST_LIMITER);
    b = {}; b.xfer = 20;    CK(cause(b) == ST_TRANSFER);
    b = {}; b.nr = 20;      CK(cause(b) == ST_NRGPU);
    b = {}; b.present = 20; CK(cause(b) == ST_PRESENT);
    b = {}; b.wake = 12;    CK(cause(b) == ST_WAKE);
    b = {}; b.report = 15;  CK(cause(b) == ST_REPORT);
    b = {}; b.pick = 15;    CK(cause(b) == ST_SHOWPICK);
    // a smooth run: no hitch, no late frame
    {
        analyser a(10000.0); run(a, 200, 0, {});
        CK(a.take(true, [](long long) { return std::string(); }).empty());
        const auto s = a.summary(5, 0);
        CK(s.size() == 5 && s[0].find(" 0 hitch") != std::string::npos && s[1].find(": 0 late") != std::string::npos);
        CK(a.summary(5, 0).empty());   // the window started over
    }
    // a 300 ms stall is counted; the same with the menu open is left out
    {
        analyser a(10000.0); b = {}; b.game = 300; run(a, 110, 90, b);
        const std::string o = a.take(false, [](long long) { return std::string("12:00:00.000"); });
        CK(o.empty() && a.hitches() == 0);   // its second after is not over yet
        (void)a.take(true, [](long long) { return std::string(); });
        CK(a.hitches() == 1);
    }
    {
        analyser a(10000.0); b = {}; b.game = 300; run(a, 160, 90, b);
        const std::string o = a.take(false, [](long long) { return std::string("12:00:00.000"); });
        CK(a.hitches() == 1); CK(a.timelines() == 1); CK(o.find("<<<<<<<< HITCH") != std::string::npos);
        const auto s = a.summary(5, 1);
        CK(s[2].find("stalls of 200 ms or more 1;") != std::string::npos);
        CK(s[1].find("1 late (over 1.5x) - the game itself 1") != std::string::npos);
        CK(s[3].find("FGPreciseWait=1") != std::string::npos);
    }
    {
        analyser a(10000.0); b = {}; b.game = 300; b.flags = X_MENU; run(a, 160, 90, b);
        (void)a.take(false, [](long long) { return std::string(); });
        CK(a.hitches() == 0);
        const auto s = a.summary(5, 0);
        CK(s[2].find("stalls of 200 ms or more 0; left out (menu, panel, Alt-Tab, resize, restart) 1") != std::string::npos);
    }
    // a thrown-away pair is counted, with what the present thread was doing
    {
        analyser a(10000.0); b = {}; b.drop = true; run(a, 100, 50, b);
        const auto s = a.summary(5, 0);
        CK(s[2].find("pairs thrown away 1 (3 generated frames), present thread in a Present 1") != std::string::npos);
    }
    // timelines are limited; every hitch still gets its row
    {
        analyser a(10000.0); a.max_timelines = 2; a.timeline_every_ms = 0;
        for (unsigned i = 0; i < 5; ++i)
        {
            const double t = 100.0 * i;
            a.feed(E(P_SHOW, SHOW, t, i + 1, { 0, 0, 0, 0, 0, 0, 30, 6 }));
            a.feed(E(P_HITCH, SHOW, t, i + 1, { 30, 6 }));
        }
        (void)a.take(true, [](long long) { return std::string(); });
        CK(a.timelines() == 2 && a.hitches() == 5);
    }
    std::printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad ? 1 : 0;
}
