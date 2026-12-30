// stop_policy.hpp - LR256 (SE2): taking the picture off the screen once the neural stream has stopped.
// Asked ~10x a second on the bridge's own thread, which made both the window and the DirectComposition visual.
// It takes no panel, ReShade or graphics-API setting on purpose: none of them may decide whether the game is
// seen again. Free of Windows, tested by tests/stop_policy_test.cpp.
#pragma once

namespace mgpu
{
namespace stop_policy
{
enum class act { none, wait_panel, take_visual, hide_window };
constexpr unsigned long long PANEL_MS = 1000ull;   // for an open panel to close by itself first (the game's thread owns it)

struct view
{
    unsigned long long since = 0;
    bool timing = false, window_done = false;

    // overlay: the picture is a visual on the game's window (DcompOverlay=1), else a window of ours.
    // rooted: that visual is on the screen now - asked again every time, so one put back by a race goes again.
    act next(bool stopped, bool overlay, bool rooted, bool panel_on_window, unsigned long long now_ms)
    {
        if (!stopped) return act::none;
        if (!timing) { timing = true; since = now_ms; }
        if (overlay) return rooted ? act::take_visual : act::none;
        if (window_done) return act::none;
        if (panel_on_window && now_ms - since < PANEL_MS) return act::wait_panel;
        window_done = true;
        return act::hide_window;
    }
};
// The one gate every way of showing the visual goes through.
inline bool may_show(bool want, bool stopped) { return want && !stopped; }
}   // namespace stop_policy
}   // namespace mgpu
