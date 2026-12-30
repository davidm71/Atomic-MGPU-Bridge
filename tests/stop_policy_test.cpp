// LR256 (SE2): after a stop the picture leaves the screen, whatever the panel settings and the graphics API.
#include "stop_policy.hpp"
#include <cstdio>
using namespace mgpu::stop_policy;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main()
{
    int old_stuck = 0;
    for (int overlay = 0; overlay < 2; ++overlay) for (int over_picture = 0; over_picture < 2; ++over_picture)
    for (int one_display = 0; one_display < 2; ++one_display) for (int dx11 = 0; dx11 < 2; ++dx11)
    for (int panel_open = 0; panel_open < 2; ++panel_open) for (int game_closes = 0; game_closes < 2; ++game_closes) for (int race = 0; race < 2; ++race)
    {
        view v; bool rooted = overlay != 0, window = overlay == 0, panel = panel_open && over_picture && !overlay; int put_back = 0, hides = 0;
        for (unsigned long long t = 0; t < 1000; t += 100) CHECK(v.next(false, overlay, rooted, panel, t) == act::none);   // playing: never touched
        unsigned long long clear_at = 0;
        for (unsigned long long t = 1000; t < 6000; t += 100)
        {
            if (panel && game_closes && t >= 1300) panel = false;              // the game's thread closes it
            switch (v.next(true, overlay, rooted, panel, t))
            {
            case act::take_visual: rooted = false; break;
            case act::hide_window: window = false; ++hides; CHECK(!panel || t - 1000 >= PANEL_MS); break;
            case act::wait_panel: CHECK(panel && window); break;
            default: break;
            }
            if (race && overlay && t == 2000 && put_back == 0) { rooted = true; put_back = 1; }   // another thread was half way through showing it
            if (may_show(true, true)) rooted = true;                                             // peek, "overlay closed", size back: all refused
            if (!rooted && !window && clear_at == 0) clear_at = t;
        }
        CHECK(!rooted); CHECK(!window); CHECK(hides == (overlay ? 0 : 1));
        CHECK(clear_at - 1000 <= (panel_open && over_picture && !overlay ? PANEL_MS : 0ull));
        // LR255: only from the game's present handler, behind these conditions
        const bool reached = dx11 ? over_picture != 0 : (one_display && !overlay) || over_picture;
        if (overlay && !reached) ++old_stuck;
    }
    CHECK(old_stuck > 0);                                                                        // PanelOverPicture=0, D3D11 and D3D12: the fault
    CHECK(may_show(true, false)); CHECK(!may_show(false, false)); CHECK(!may_show(false, true));
    printf("stop_policy_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
