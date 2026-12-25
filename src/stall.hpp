#pragma once
// ---------------------------------------------------------------------------
// stall.hpp - SR1 (LR212): the stall recorder.
//
// OFF unless mgpu.ini says StallLog=1 (read once, when the bridge thread
// starts). Off, every site costs one relaxed atomic load.
//
// Each of the mod's busy threads says what it is doing (a short fixed label,
// never a formatted string) as it goes. A watchdog thread looks every 20 ms;
// when a thread has spent more than 100 ms in one step it logs
//   [MGPU][SR1] STALL: <thread> stuck 100 ms in "<step>" | others: ...
// with what every other thread was doing at that moment (that is what tells a
// lock wait from slow work), then again at 500 ms, 1 s, 2 s, 4 s ..., and
// once more when the step ends, with how long it took. At most 30 stall lines
// per 10 s, so a bad run cannot flood the log.
//
// Nothing here waits, locks or allocates on the busy threads.
// ---------------------------------------------------------------------------
#include <atomic>

namespace mgpu
{
namespace stall
{
enum who : int
{
    BRIDGE = 0,   // the bridge thread: neural work, the poll, the window title
    FGPRESENT,    // the frame-generation present thread
    GAME,         // the game's present (ReShade's present hook on the game's swapchain)
    INPUT,        // the bridge window's own message thread (BridgeInputThread=1)
    WHO_N
};

extern std::atomic<int> g_on;   // 0 off, 1 on

// Reads StallLog (through the ini mirror) and starts the watchdog. Bridge thread.
void start();
// Stops the watchdog (bridge teardown). Safe to call when it never started.
void stop();

// Which slot the calling thread reports into. Unbound threads report nothing.
void bind(who w);
bool bound();

// The calling thread is now doing `what` (a string literal). Returns the
// previous step so a scope can put it back.
struct step_state { const char *what; long long since; };
step_state set(const char *what);
void restore(const step_state &prev);
// Optional number shown with the step (e.g. a window message id).
void detail(unsigned v);

// RAII: the step for this block; the step before it resumes (timed afresh)
// when the block ends. One relaxed load when the recorder is off.
struct scope
{
    explicit scope(const char *what)
    {
        if (g_on.load(std::memory_order_relaxed) != 0 && bound()) { live = true; prev = set(what); }
    }
    ~scope() { end(); }
    void end() { if (live) { live = false; restore(prev); } }
    scope(const scope &) = delete;
    scope &operator=(const scope &) = delete;
    bool live = false;
    step_state prev{ nullptr, 0 };
};

} // namespace stall
} // namespace mgpu
