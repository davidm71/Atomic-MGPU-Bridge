// flight_rec.hpp - FL1 (LR241): the flight recorder's Windows half (see
// flight.hpp). mgpu.ini FlightRecorder=1 / 0, read when the bridge starts.
//
// Off: every site is one relaxed atomic load. On: a site is one or two
// QueryPerformanceCounter reads and one write into a fixed block - never a
// lock, an allocation, a file or a log line on a frame's thread. A thread of
// its own, below normal priority, reads the block 4 times a second, writes
// mgpu\flight\MGPU_flight_<time>.txt and four or five log lines every 30 s.
#pragma once
#include <windows.h>
#include "flight.hpp"

namespace mgpu
{
namespace flight
{
extern std::atomic<int> g_on;
inline bool on() { return g_on.load(std::memory_order_relaxed) == 1; }
inline long long qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double to_ms(long long ticks);
void push(const event &e);

void start();   // bridge thread, once its window exists
void stop();    // bridge thread, on its way out: the last hitches are written, the thread is gone

void bind(who w);        // this thread's name in the report
unsigned bound();

inline event make(type t, unsigned long long frame, int slot = -1)
{
    event e; e.ty = (unsigned char)t; e.wh = (unsigned char)bound(); e.qpc = qpc(); e.frame = frame; e.slot = (signed char)slot;
    return e;
}
void note1(type t, unsigned long long frame, int slot, double dur_ms, double f0 = 0.0, double f1 = 0.0, double f2 = 0.0);

// One piece of background work. floor_ms: shorter ones are not recorded (for
// sites that run hundreds of times a second and normally do nothing).
struct op_scope
{
    long long t0; op o; double floor_ms;
    explicit op_scope(op o_, double floor = 0.0) : t0(on() ? qpc() : 0), o(o_), floor_ms(floor) {}
    ~op_scope()
    {
        if (t0 == 0) return;
        const double d = to_ms(qpc() - t0);
        if (d >= floor_ms) note1(OP, 0, (int)o, d);
    }
    op_scope(const op_scope &) = delete;
    op_scope &operator=(const op_scope &) = delete;
};

// ---- the game's thread ----
void game_frame();                 // a frame ends (the finish-effects hook, on the game's queue)
void game_wait(double ms);         // a wait the mod makes on purpose on this thread (Limiter, GamePresentSkip's brake)
void game_done(unsigned long long produced, long long entered);   // the hook returns
struct game_work                   // other mod work on the game's thread (its Present hook)
{
    long long t0;
    game_work() : t0(on() && bound() == GAME ? qpc() : 0) {}
    ~game_work();
    game_work(const game_work &) = delete;
    game_work &operator=(const game_work &) = delete;
};

// ---- the present thread ----
void show_state(pstate p);                          // what it is doing now (read by the hand-off)
void show_state_read(unsigned &p, double &for_ms);
void show_thread_started();                         // the first gap is a restart, not a hitch
bool show_restarted();                              // true once after that
unsigned away_flags();                              // X_AWAY while another window is, or just was, in front
} // namespace flight
} // namespace mgpu
