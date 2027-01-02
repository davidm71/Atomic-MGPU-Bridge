// LR267 (DD1): the depth direction - the game's announcement, the ini, the samples.
#include "depth_dir.hpp"
#include <cstdio>
#include <atomic>
#include <initializer_list>
#include <thread>
using namespace mgpu::depthdir;
static int bad = 0, n = 0;
static void ok(bool c, const char *what) { ++n; if (!c) { ++bad; std::printf("FAILED: %s\n", what); } }
int main()
{
    // Create flags as logged from the real games.
    const struct { const char *game; unsigned flags; int want; } g[] = {
        { "Rise of the Tomb Raider", 0x3, 0 }, { "Cyberpunk 2077", 0x4b, 1 }, { "RoboCop / Black Myth", 0x49, 1 },
        { "Shadow of the Tomb Raider", 0xb, 1 }, { "The Witcher 3", 0x4b, 1 }, { "AtomicPatternLab", 0x2, 0 } };
    for (auto &x : g)
        for (int ini = 0; ini < 2; ++ini)
        {
            const choice c = choose(true, true, true, x.flags, ini);
            ok(c.inverted == x.want && c.from_game, x.game);
            ok(c.differs == (ini != x.want), "differs");
        }
    // No announcement, no DLSS of the game's own, or switched off: the ini, as before.
    for (int ini = 0; ini < 2; ++ini)
        for (unsigned f : { 0u, 0x3u, 0x49u })
        {
            const choice a = choose(true, true, false, f, ini), b = choose(true, false, true, f, ini), c = choose(false, true, true, f, ini);
            ok(a.inverted == ini && !a.from_game && !a.differs, "flags unknown");
            ok(b.inverted == ini && !b.from_game && !b.differs, "not the game's DLSS");
            ok(c.inverted == ini && !c.from_game && !c.differs, "DepthFromGame=0");
        }
    // LR268: the announcement goes with its feature.
    { announcement a; unsigned f = 99u; ok(!a.get(f) && f == 99u, "nothing yet");
      a.created(1, true, 0x49u); ok(a.get(f) && f == 0x49u, "first feature");
      a.created(2, false, 0u); ok(!a.get(f), "a new feature without readable flags does not inherit");
      a.evaluated(2, 0x3u); ok(a.get(f) && f == 0x3u, "its evaluate fills the gap");
      a.evaluated(2, 0x49u); ok(a.get(f) && f == 0x3u, "and is not overruled by the next");
      a.released(1); ok(a.get(f), "the old one's release changes nothing");
      a.released(0); ok(a.get(f), "nor does a null handle");
      a.released(2); ok(!a.get(f), "its own release ends it");
      a.created(3, true, 0u); ok(a.get(f) && f == 0u, "flags of 0 are an announcement too"); }
    // LR271: evaluates of a feature that is gone.
    { announcement a; unsigned f = 99u; a.created(7, true, 0x49u); a.released(7); a.evaluated(7, 0x49u); ok(!a.get(f), "late evaluate after the release: nothing comes back");
      a.created(8, false, 0u); a.evaluated(7, 0x49u); ok(!a.get(f), "the old feature does not speak for the new one"); a.evaluated(8, 0x3u); ok(a.get(f) && f == 0x3u, "the new one does");
      a.released(7); ok(a.get(f), "a second release of the old one"); a.evaluated(0, 0x49u); ok(a.get(f) && f == 0x3u, "null handle"); }
    { announcement a; unsigned f = 99u; a.evaluated(5, 0xbu); ok(a.get(f) && f == 0xbu, "no create seen (loaded late): the first evaluate is believed");
      a.evaluated(6, 0x3u); ok(a.get(f) && f == 0xbu, "and stays"); a.released(5); ok(!a.get(f), "its release ends it"); a.evaluated(5, 0xbu); ok(!a.get(f), "for good"); }
    { announcement a; unsigned f = 0u; a.created(0x7ffffffffff0ull, true, 0x4bu); a.released(0x7fffffffffe0ull); ok(a.get(f) && f == 0x4bu, "real addresses are told apart"); }
    // Threads: one makes and releases features, two evaluate the ones just gone. After each release nothing may be known.
    { announcement a; std::atomic<unsigned long long> last{0}; std::atomic<bool> stop{false}; int wrong = 0;
      auto ev = [&] { while (!stop) a.evaluated(last.load(), 0x49u); }; std::thread x(ev), y(ev);
      for (unsigned long long h = 16; h < 16 + 16 * 40000ull; h += 16) { a.created(h, (h & 16) != 0, 0x3u); last = h; a.released(h); unsigned g; for (int i = 0; i < 4; ++i) wrong += a.get(g); }
      stop = true; x.join(); y.join(); ok(wrong == 0, "40000 features, two late evaluators: none came back"); }
    // The samples: rewrite once, never against the game, never without a verdict.
    ok(may_rewrite(0, 1, false, false), "as before: corrects the ini");
    ok(may_rewrite(1, 0, false, false), "as before: the other way");
    ok(!may_rewrite(0, 1, false, true), "once per session");
    ok(!may_rewrite(1, 1, false, false), "agrees");
    ok(!may_rewrite(-1, 1, false, false), "undecided");
    ok(!may_rewrite(0, 1, true, false), "The Witcher 3's false reading does not touch the ini");
    std::printf("%d checks, %d failed\n", n, bad);
    return bad != 0;
}
