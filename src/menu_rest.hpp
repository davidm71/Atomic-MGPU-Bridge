// menu_rest.hpp - LR265 (MR1): DLSS 5 rests in menus and loading screens (NrMenuRest).
//
// While the game's own DLSS does not run there is no 3D scene: a menu, loading, a film. Neural rendering has nothing to add
// there, can leave traces of the scene before, and keeps the second card busy. With NrMenuRest=1 those frames take the way
// they take with neural rendering switched off in the panel.
//
// The sign is HistoryGate's (history_gate.hpp), whose rules against games where it means nothing apply here too. That the
// game's DLSS can tell this was Marcelo Guibout's idea (upstream Neural-coprocessor 0.4.0, R323, MIT). New here:
//   - in slowly: the sign has to last DELAY more game frames. A hitch or a camera change must not make the picture's look blink.
//   - out at once: the first frame that has the scene back is a neural one, with a fresh history.
//   - counted in game frames by number, so frames the bridge leaves out change nothing; a frame without a known sign keeps
//     the state as it is.
//   - LR266: only one and the same stop counts. Two short ones with the scene between them, whose frames the bridge left out,
//     look like one long stop here; the number in HistoryGate's sign tells them apart. Switched off, the count is forgotten.
//
// Pure arithmetic: tests/menu_rest_test.cpp.
#pragma once
#include "history_gate.hpp"

namespace mgpu
{
namespace menu_rest
{
constexpr unsigned long long DELAY = 12ull;

struct rest
{
    bool resting = false; unsigned epoch = 0; unsigned long long since = 0, first = 0, rested = 0;
    bool idle() const { return !resting && since == 0; }   // off and nothing to forget: need not be asked
    enum change : int { none = 0, begins, ends };
    // One frame of the bridge. known: this frame's sign is there.
    change next(bool on, bool known, history_gate::stamp s, unsigned long long f)
    {
        if (on && !known) { if (resting) ++rested; return none; }
        if (!on || !s.stopped())
        {
            since = 0;
            if (!resting) return none;
            resting = false;
            return ends;
        }
        if (since == 0 || f < since || s.epoch() != epoch) { since = f; epoch = s.epoch(); }   // f < since: the stream started over
        if (resting) { ++rested; return none; }
        if (f - since < DELAY) return none;
        resting = true; first = f; rested = 1;
        return begins;
    }
};
}   // namespace menu_rest
}   // namespace mgpu
