// stall.cpp - SR1 (LR212): the stall recorder. See stall.hpp.
#include <windows.h>
#include <process.h>
#include <cstdio>
#include <cstring>
#include "stall.hpp"
#include "diag.hpp"
#include "gpu1_context.hpp"

namespace mgpu
{
namespace stall
{
std::atomic<int> g_on{ 0 };

namespace
{
struct slot_t
{
    std::atomic<const char *> what{ nullptr };   // nullptr = idle / nothing reported
    std::atomic<long long>    since{ 0 };        // QPC when this step began
    std::atomic<unsigned>     det{ 0 };
};
slot_t g_slot[WHO_N];
const char *const k_name[WHO_N] = { "bridge", "fg-present", "game", "input" };

thread_local int t_who = -1;

std::atomic<bool> g_quit{ false };
HANDLE g_thread = nullptr;
HANDLE g_wake = nullptr;
double g_qpf_ms = 0.0;   // QPC ticks per ms

long long qpc()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double ms_since(long long t0, long long now)
{
    return (g_qpf_ms > 0.0) ? (double)(now - t0) / g_qpf_ms : 0.0;
}

unsigned __stdcall watchdog(void *)
{
    // Per slot: the step being watched (by its start time) and the next
    // threshold at which to report it.
    long long watch_since[WHO_N] = {};
    const char *watch_what[WHO_N] = {};
    double next_ms[WHO_N] = {};
    bool reported[WHO_N] = {};
    unsigned long long win_t0 = GetTickCount64();
    unsigned lines = 0, dropped = 0;
    char l[900];

    while (!g_quit.load())
    {
        WaitForSingleObject(g_wake, 20);
        if (g_quit.load()) break;
        const long long now = qpc();
        const unsigned long long tick = GetTickCount64();
        if (tick - win_t0 >= 10000ull)
        {
            if (dropped != 0)
            {
                snprintf(l, sizeof l, "[MGPU][SR1] %u more stall lines in the last 10 s were not written (limit 30).", dropped);
                mgpu::diag::warn(l);
            }
            win_t0 = tick; lines = 0; dropped = 0;
        }
        for (int i = 0; i < WHO_N; ++i)
        {
            const char *w = g_slot[i].what.load(std::memory_order_acquire);
            const long long s = g_slot[i].since.load(std::memory_order_acquire);
            if (reported[i] && (s != watch_since[i] || w != watch_what[i]))
            {
                // The step that was reported has ended.
                const double took = ms_since(watch_since[i], (s != 0 && s > watch_since[i]) ? s : now);
                if (lines < 30)
                {
                    snprintf(l, sizeof l, "[MGPU][SR1] %s thread free again after %.0f ms in \"%s\".",
                             k_name[i], took, watch_what[i] ? watch_what[i] : "?");
                    mgpu::diag::info(l);
                    ++lines;
                }
                else ++dropped;
                reported[i] = false;
            }
            if (w == nullptr || s == 0) { watch_since[i] = 0; watch_what[i] = nullptr; continue; }
            if (s != watch_since[i] || w != watch_what[i])
            {
                watch_since[i] = s; watch_what[i] = w; next_ms[i] = 100.0; reported[i] = false;
            }
            const double age = ms_since(s, now);
            if (age < next_ms[i]) continue;
            // Report, with what every other thread is doing right now.
            int n = snprintf(l, sizeof l, "[MGPU][SR1] STALL: %s thread stuck %.0f ms in \"%s\"",
                             k_name[i], age, w);
            const unsigned d = g_slot[i].det.load(std::memory_order_relaxed);
            if (d != 0 && n > 0 && n < (int)sizeof l) n += snprintf(l + n, sizeof l - n, " (0x%04X)", d);
            if (n > 0 && n < (int)sizeof l) n += snprintf(l + n, sizeof l - n, " | others:");
            for (int j = 0; j < WHO_N && n > 0 && n < (int)sizeof l; ++j)
            {
                if (j == i) continue;
                const char *wj = g_slot[j].what.load(std::memory_order_acquire);
                const long long sj = g_slot[j].since.load(std::memory_order_acquire);
                if (wj == nullptr || sj == 0)
                    n += snprintf(l + n, sizeof l - n, " %s idle;", k_name[j]);
                else
                    n += snprintf(l + n, sizeof l - n, " %s \"%s\" %.0f ms;", k_name[j], wj, ms_since(sj, now));
            }
            if (lines < 30) { mgpu::diag::warn(l); ++lines; }
            else ++dropped;
            reported[i] = true;
            next_ms[i] = (next_ms[i] < 500.0) ? 500.0 : next_ms[i] * 2.0;
        }
    }
    return 0;
}
} // namespace

void start()
{
    if (g_thread != nullptr) return;
    if (mgpu::gpu1::ui_ini_read("StallLog", 0) != 1) { g_on.store(0); return; }
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpf_ms = (double)f.QuadPart / 1000.0;
    g_quit.store(false);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    unsigned tid = 0;
    const uintptr_t th = _beginthreadex(nullptr, 0, &watchdog, nullptr, 0, &tid);
    if (th == 0)
    {
        mgpu::diag::warn("[MGPU][SR1] the stall recorder could not start a thread - StallLog is off for this run.");
        if (g_wake) { CloseHandle(g_wake); g_wake = nullptr; }
        return;
    }
    g_thread = (HANDLE)th;
    g_on.store(1);
    mgpu::diag::info("[MGPU][SR1] stall recorder ON (StallLog=1): any mod thread stuck more than 100 ms in one "
                     "step is logged as [MGPU][SR1] STALL, with what the other threads were doing.");
}

void stop()
{
    g_on.store(0);
    if (g_thread == nullptr) return;
    g_quit.store(true);
    if (g_wake) SetEvent(g_wake);
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = nullptr;
    if (g_wake) { CloseHandle(g_wake); g_wake = nullptr; }
    for (auto &s : g_slot) { s.what.store(nullptr); s.since.store(0); s.det.store(0); }
}

void bind(who w) { t_who = (w >= 0 && w < WHO_N) ? (int)w : -1; }
bool bound() { return t_who >= 0; }

step_state set(const char *what)
{
    step_state prev{ nullptr, 0 };
    if (t_who < 0) return prev;
    slot_t &s = g_slot[t_who];
    prev.what = s.what.load(std::memory_order_relaxed);
    prev.since = s.since.load(std::memory_order_relaxed);
    s.det.store(0, std::memory_order_relaxed);
    s.since.store(qpc(), std::memory_order_release);
    s.what.store(what, std::memory_order_release);
    return prev;
}

void restore(const step_state &prev)
{
    if (t_who < 0) return;
    slot_t &s = g_slot[t_who];
    // The outer step resumes, timed afresh: what it does from here on is what
    // a later stall would be about.
    // The time first: the watchdog reads the step then its start, so it can
    // never pair the outer step's name with the inner step's (old) start.
    s.since.store(prev.what != nullptr ? qpc() : 0, std::memory_order_release);
    s.what.store(prev.what, std::memory_order_release);
}

void detail(unsigned v)
{
    if (t_who < 0 || g_on.load(std::memory_order_relaxed) == 0) return;
    g_slot[t_who].det.store(v, std::memory_order_relaxed);
}

} // namespace stall
} // namespace mgpu
