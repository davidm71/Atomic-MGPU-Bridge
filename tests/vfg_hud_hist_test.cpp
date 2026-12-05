// vfg_hud_hist_test.cpp - LR149/LR150: HUD-keep history validity (vfg_hud_hist.hpp).
#include <cstdio>

#include "../src/vfg_hud_hist.hpp"

static int g_fail = 0, g_n = 0;
static void is(bool v, const char *what)
{
    ++g_n;
    if (!v) { ++g_fail; std::printf("FAIL %s\n", what); }
}

int main()
{
    using mgpu::vfg_hud::history;
    // ---- LR149: trusted only once confirmed to have run ----
    {
        history h;
        is(h.begin_pass(10), "a new history starts over on its first pass");
        is(h.fresh, "... and stays fresh until confirmed");
        h.confirm(true);
        is(!h.fresh, "confirmed: the history counts from now");
        is(!h.begin_pass(11), "next consecutive pass continues it");
        h.confirm(true);
        is(!h.fresh, "still trusted");
    }
    {
        history h;
        is(h.begin_pass(10), "first pass resets");
        h.confirm(false);
        is(h.fresh, "the resetting list never ran: still fresh");
        is(h.begin_pass(11), "so the next pass resets again");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.begin_pass(11); h.confirm(false);
        is(h.fresh, "a continuing pass whose list failed: untrusted, start over");
        is(h.begin_pass(12), "next pass resets");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.reset();
        is(h.fresh, "reset (pair broken / mode change) starts over");
        is(h.begin_pass(11), "the next pass resets even though consecutive");
        h.confirm(true);
        is(!h.fresh, "and then counts");
    }
    {
        history h;
        is(h.begin_pass(10), "pass with reset pending");
        h.reset();
        h.confirm(true);
        is(h.fresh, "a reset asked for after recording wins over that pass's confirmation");
    }
    {
        history h;
        is(!h.confirm(true), "confirm with nothing recorded reports no pass");
        is(h.fresh, "... and changes nothing");
        h.begin_pass(10); h.confirm(true);
        is(!h.confirm(false), "a second confirm for the same pass is ignored");
        is(!h.fresh, "... and does not untrust it");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.begin_pass(11);
        h.drop();
        is(h.fresh && !h.recorded, "drop: new textures, nothing pending");
        h.confirm(true);
        is(h.fresh, "a confirm after drop does not trust the new textures");
    }
    // ---- LR150: only consecutive confirmed observations count ----
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.begin_pass(11); h.confirm(true);
        is(h.begin_pass(13), "a frame skipped (CUDA failed for 12, nothing recorded): starts over");
        h.confirm(true);
        is(!h.begin_pass(14), "then consecutive again");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.missed();   // the copy failed before the mask, or the frames went out as plain copies
        is(h.fresh, "missed observation: starts over");
        is(h.begin_pass(11), "even for the next frame number");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        h.begin_pass(11); h.confirm(false);   // recorded, never confirmed to have run
        is(h.begin_pass(12), "after an unconfirmed observation, the next frame starts over");
        h.confirm(true);
        is(!h.begin_pass(13), "and counts on from 12");
    }
    {
        history h;
        h.begin_pass(10); h.confirm(true);
        is(h.begin_pass(10), "the same frame again is not the next observation");
        h.confirm(true);
        is(h.begin_pass(9), "nor is an earlier one");
    }
    {
        history h;
        h.begin_pass(20);   // pending, then the observation is abandoned
        h.missed();
        is(!h.recorded && h.fresh, "missed clears a pending pass");
        is(!h.confirm(true), "so a late confirm finds nothing");
    }
    std::printf("%d of %d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
