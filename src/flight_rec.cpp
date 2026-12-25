// flight_rec.cpp - FL1 (LR241): see flight_rec.hpp.
#include <windows.h>
#include <process.h>
#include <cstdio>
#include "flight_rec.hpp"
#include "diag.hpp"
#include "gpu1_context.hpp"

namespace mgpu
{
namespace flight
{
std::atomic<int> g_on{ 0 };

namespace
{
ring<16384> g_ring;   // 1 MB, part of the add-on's own data: nothing is allocated while playing
std::atomic<double> g_tpm{ 10000.0 };   // QPC ticks per ms

thread_local unsigned t_who = OTHER;
thread_local long long t_last_frame = 0;          // game thread
thread_local double t_wait = 0.0, t_mod = 0.0;    // since the last game_frame
thread_local unsigned long long t_produced = 0;

std::atomic<long long> g_ps{ 0 };    // (qpc << 3) | pstate
std::atomic<bool> g_restarted{ false };
std::atomic<unsigned long long> g_away_ms{ 0 };   // GetTickCount64 when another window was last in front

HANDLE g_thread = nullptr, g_wake = nullptr;
std::atomic<bool> g_quit{ false };

bool report_path(wchar_t *out, size_t n)
{
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&report_path), &m)) return false;
    const DWORD len = GetModuleFileNameW(m, out, (DWORD)n);
    if (len == 0 || len >= n - 80) return false;
    wchar_t *cut = wcsrchr(out, L'\\');
    if (cut == nullptr) return false;
    cut[1] = 0;
    wcscat_s(out, n, L"mgpu");         (void)CreateDirectoryW(out, nullptr);
    wcscat_s(out, n, L"\\flight");     (void)CreateDirectoryW(out, nullptr);
    SYSTEMTIME t{}; GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\MGPU_flight_%04u%02u%02u_%02u%02u%02u.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    wcscat_s(out, n, name);
    return true;
}

unsigned __stdcall recorder(void *)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    analyser a(g_tpm.load());
    // Wall-clock time of a QPC value, for matching the report with ReShade.log.
    FILETIME ft0{}; GetSystemTimeAsFileTime(&ft0);
    const long long q0 = qpc();
    auto clock = [&](long long q) -> std::string
    {
        ULARGE_INTEGER u; u.LowPart = ft0.dwLowDateTime; u.HighPart = ft0.dwHighDateTime;
        u.QuadPart = (ULONGLONG)((long long)u.QuadPart + (long long)(to_ms(q - q0) * 10000.0));
        FILETIME f, l; f.dwLowDateTime = u.LowPart; f.dwHighDateTime = u.HighPart;
        SYSTEMTIME s{};
        if (!FileTimeToLocalFileTime(&f, &l) || !FileTimeToSystemTime(&l, &s)) return "?";
        char b[32]; snprintf(b, sizeof b, "%02u:%02u:%02u.%03u", s.wHour, s.wMinute, s.wSecond, s.wMilliseconds);
        return b;
    };
    HANDLE file = INVALID_HANDLE_VALUE;
    bool tried = false;
    auto write = [&](const std::string &s)
    {
        if (s.empty()) return;
        if (!tried)   // made with the first hitch, so a smooth run leaves no empty file
        {
            tried = true;
            wchar_t p[1024];
            if (report_path(p, 1024))
                file = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            char l[1500], n[1100] = "";
            (void)WideCharToMultiByte(CP_UTF8, 0, p, -1, n, sizeof n, nullptr, nullptr);
            if (file == INVALID_HANDLE_VALUE) mgpu::diag::warn("[MGPU][FL1] the flight report file could not be made - only the log lines are written.");
            else { snprintf(l, sizeof l, "[MGPU][FL1] flight report: %s", n); mgpu::diag::info(l); }
            static const char head[] =
                "Atomic MGPU Bridge flight report. One HITCH row per hitch (a gap over twice what it should be), with the stage of the\r\n"
                "frame that took longer than usual; the bigger ones with a timeline from 2 s before to 1 s after. Times in ms.\r\n\r\n";
            DWORD w = 0;
            if (file != INVALID_HANDLE_VALUE) (void)WriteFile(file, head, (DWORD)(sizeof head - 1), &w, nullptr);
        }
        DWORD w = 0;
        if (file != INVALID_HANDLE_VALUE) (void)WriteFile(file, s.data(), (DWORD)s.size(), &w, nullptr);
    };
    unsigned long long at = g_ring.head();
    ULONGLONG sum_at = GetTickCount64();
    const DWORD me = GetCurrentProcessId();
    auto sum = [&](ULONGLONG now)
    {
        for (const std::string &s : a.summary((double)(now - sum_at) / 1000.0, mgpu::gpu1::fg_precise_wait()))
        {
            mgpu::diag::info(s.c_str());
            if (file != INVALID_HANDLE_VALUE) write(s + "\r\n");
        }
        sum_at = now;
    };
    for (;;)
    {
        (void)WaitForSingleObject(g_wake, 250);
        const bool last = g_quit.load();
        // The window in front is asked for here, so no frame's thread has to.
        DWORD pid = 0;
        const HWND fw = GetForegroundWindow();
        if (fw != nullptr) (void)GetWindowThreadProcessId(fw, &pid);
        const ULONGLONG now = GetTickCount64();
        if (pid != me) g_away_ms.store(now, std::memory_order_relaxed);
        a.note_lost(drain(g_ring, at, [&](const event &e) { a.feed(e); }));
        write(a.take(last, clock));
        if (last || now - sum_at >= 30000ull) sum(now);
        if (last) break;
    }
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    return 0;
}
} // namespace

double to_ms(long long ticks) { return (double)ticks / g_tpm.load(std::memory_order_relaxed); }
void push(const event &e) { if (on()) g_ring.push(e); }
void bind(who w) { t_who = w; }
unsigned bound() { return t_who; }

void note1(type t, unsigned long long frame, int slot, double dur_ms, double f0, double f1, double f2)
{
    if (!on()) return;
    event e = make(t, frame, slot);
    e.dur_us = dur_ms > 0.0 ? (unsigned)(dur_ms * 1000.0) : 0u;
    e.f[0] = (float)f0; e.f[1] = (float)f1; e.f[2] = (float)f2;
    g_ring.push(e);
}

void start()
{
    if (g_thread != nullptr) return;
    if (mgpu::gpu1::ui_ini_read("FlightRecorder", 0) != 1) { g_on.store(0); return; }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    g_tpm.store((double)f.QuadPart / 1000.0);
    g_quit.store(false);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const uintptr_t th = g_wake != nullptr ? _beginthreadex(nullptr, 0, &recorder, nullptr, 0, nullptr) : 0;
    if (th == 0)
    {
        mgpu::diag::warn("[MGPU][FL1] the flight recorder could not start - it is off for this run.");
        if (g_wake != nullptr) { CloseHandle(g_wake); g_wake = nullptr; }
        return;
    }
    g_thread = (HANDLE)th;
    g_on.store(1);
    mgpu::diag::info("[MGPU][FL1] flight recorder ON (FlightRecorder=1): every hitch is written to mgpu\\flight with its cause. "
                     "It only measures; FlightRecorder=0 turns it off.");
}

void stop()
{
    g_on.store(0);
    if (g_thread == nullptr) return;
    g_quit.store(true);
    SetEvent(g_wake);
    // The thread's own work is short (a few file writes); the code it runs must
    // not be unloaded under it, so this waits for it rather than give up.
    (void)WaitForSingleObject(g_thread, 10000);
    CloseHandle(g_thread); g_thread = nullptr;
    CloseHandle(g_wake); g_wake = nullptr;
}

void game_frame()
{
    if (!on()) return;
    t_who = GAME;
    const long long now = qpc();
    if (t_last_frame != 0)
    {
        event e = make(G_FRAME, 0);
        e.qpc = now;
        const double iv = to_ms(now - t_last_frame);
        e.f[0] = (float)iv; e.f[2] = (float)t_wait; e.f[3] = (float)t_mod;
        e.f[1] = (float)(iv - t_wait - t_mod);
        g_ring.push(e);
    }
    t_last_frame = now;
    t_wait = t_mod = 0.0;
}
void game_wait(double ms) { if (on() && t_who == GAME && ms > 0.0) t_wait += ms; }
void game_done(unsigned long long produced, long long entered)
{
    if (!on() || t_who != GAME) return;
    // Everything in the hook but the deliberate waits made in it (t_wait was 0 on entry).
    double w = to_ms(qpc() - entered) - t_wait;
    if (w < 0.0) w = 0.0;
    t_mod += w;
    if (produced != 0ull && produced != t_produced) { t_produced = produced; note1(G_DONE, produced, -1, w); }
}
game_work::~game_work() { if (t0 != 0) t_mod += to_ms(qpc() - t0); }

void show_state(pstate p) { if (on()) g_ps.store((qpc() << 3) | (long long)p, std::memory_order_relaxed); }
void show_state_read(unsigned &p, double &for_ms)
{
    const long long v = g_ps.load(std::memory_order_relaxed);
    p = (unsigned)(v & 7);
    for_ms = v != 0 ? to_ms(qpc() - (v >> 3)) : 0.0;
}
void show_thread_started() { g_restarted.store(true, std::memory_order_relaxed); }
bool show_restarted() { return g_restarted.exchange(false, std::memory_order_relaxed); }
unsigned away_flags()
{
    const unsigned long long a = g_away_ms.load(std::memory_order_relaxed);
    return (a != 0ull && GetTickCount64() - a < 1000ull) ? (unsigned)X_AWAY : 0u;
}
} // namespace flight
} // namespace mgpu
