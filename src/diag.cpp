// MGPU Bridge - structured diagnostic logging (brief, section 08)
#include <reshade.hpp>

#include "diag.hpp"
#include "flight_rec.hpp"   // FL1 (LR241): how long a log line holds its thread

#include <atomic>
#include <cstring>

#ifdef MGPU_PRODUCTION
#include <windows.h>
#endif

namespace mgpu::diag
{
namespace
{
#ifndef MGPU_PRODUCTION
std::atomic<bool> g_detailed{true};   // until the ini is read at arm (startup lines stay)
#else
// PR1: the release build. Information lines are written only when they are
// on the short list below, or when DetailedLog=1 - read here, straight from
// the mgpu.ini beside the add-on, so a bug report run gets its startup lines
// too. Warnings and errors are always written.
std::atomic<bool> g_detailed{false};
std::atomic<int>  g_detailed_ini{-1};   // -1 not read yet
const char *const kRelease[] = {
    "[MGPU][R141]",                        // which build this is
    "[MGPU][P7.2]",                        // which mgpu.ini is in force
    "[MGPU][P7.10] window placement",      // which monitor the picture went to
    "[MGPU][P1.6]", "[MGPU][R53]",         // is the depth tap loaded (install check)
    "[MGPU][PF1]",                         // the performance summary, when PerfLog=1
    "[MGPU][HD2]",                         // the game's own HDR, followed
    "[MGPU][P1.0c]",                       // DL1: the neural rendering check and its result code
    "[MGPU][DL1]",                         // DL1: which nvngx_dlssnr.dll: path, version, size
    "[MGPU][RS2]",                         // RS2: ReShade Effect Runtime Sync on/off (it loops with the bridge)
    "[MGPU][RC1]",                         // RC1: resolution changed after the stream started - restart
    "[MGPU][PG1]",                         // PG1 (LR99): the bridge's own Present guard - on, off, or a step-over
    "[MGPU][PG2]",                         // PG2 (LR103): the game's Present guard - a step-over or why not
    "[MGPU][VH1]",                         // VH1 (LR275): started on rotating vector textures
    "[MGPU][NX2]", "[MGPU][BL1]",                         // BL1 (LR273): blending
    "[MGPU][PG4]", "[MGPU][PG5]",          // PG5 (LR272): the guard on a D3D11 game's own Present
    "[MGPU][DD1]",                         // DD1 (LR268): the depth direction the game announced (once per arm)
    "[MGPU][GD1]",                         // GD1 (LR277): the depth map from the game's DLSS call - not with DepthGrabFromDLSS=0
    "[MGPU][SD1]", "[MGPU][SD2]",          // SD1 / SD2 (LR239): SmallDepth, DepthEdges - only when used
    "[MGPU][MV1]",                         // MV1 (LR242): the arm refused a texture that cannot be motion vectors - only when it happens
    "[MGPU][HG1]",                         // HG1 (LR260): DLSS 5 starts afresh after loading, menus, cuts (first 40 a session)
    "[MGPU][SA7]",                         // SA7 (LR258): SendSooner in D3D11 games - measured, chosen (a few lines a session)
    "[MGPU][SA2]",                         // SA2 (LR247): SendSooner - on, off, and what it gains (only when used)
    "[MGPU][MC1]",                         // MC1 (LR243): the motion-vector check is skipped (once per start)
    "[MGPU][LR1]",                         // LR1 (LR97): a vector / depth change followed live, or why not
    "[MGPU][BM2]",                         // LR102: input path record / save and its recording report (a few lines per use)
    "[MGPU][FL1]", "[MGPU][FL2]", "[MGPU][FL3]", "[MGPU][FD3]",   // FL1 (LR241): the flight recorder (every 30 s, FlightRecorder=1)
    "[MGPU][CP1]",                         // CP1: CPU profile (only when CpuProfile=1)
    "[MGPU][TC1]",                         // TC1: temporal stabilisation (only when TemporalStab is on)
    "[MGPU][NE1]",                         // NE1 (LR107): neural on 1 of every N frames - only when NrInterval > 1
    "[MGPU][FV5]",                         // FV5 (LR112): foveation region only (FovNR=4) - once, and on a failure
    "[MGPU][FV6]",                         // FV6 (LR112): NR cost per neural frame incl. the foveated region (PerfLog=1)
    "[MGPU][FV7]",                         // FV7 (LR114): native foveation available, or the mix pass missing
    "[MGPU][NE2]",                         // NE2 (LR109): reused-frame hold for even timing - only when NrInterval > 1
    "[MGPU][PT1]",                         // PT1 (LR122): predictive frame transport - only when PredictSend=1
    "[MGPU][NA1]",                         // NA1 (LR124): NrInterval motion guard - only when NrAdapt=1
    "[MGPU][FP1]",                         // FP1 (LR125): first in-between frame on the timetable (every 30 s with FG)
    "[MGPU][FP2]",                         // FP2 (LR126): per-slot timing of shown frames (every 30 s with FG)
    "[MGPU][FP3]", "[MGPU][FP4]",          // FP3 / FP4 (LR127): precise waits, first-frame hold switched
    "[MGPU][FP5]",                         // FP5 (LR128): screen times by slot, screen trim (every 30 s with FGScreenTrim on)
    "[MGPU][GL1]",                         // GL1 (LR136): last in-between frame advance (GenLastAdvance=1)
    "[MGPU][FP6]",                         // FP6 (LR137): padding from GPU-ready times (FGPadding=1)
    "[MGPU][DR9]",                         // DR9 (LR137): evenness-driven NR resolution (SRDynEvenness=1)
    "[MGPU][VFG]",                         // VF1/VF2 (LR138): NVIDIA Video Frame Generation (FrameGen=5 / VFGFallback=1)
    "[MGPU][NG1]",                         // NG1 (LR135): neural gate (NeuralGate=1)
    "[MGPU][PD1]",                         // PD1 (LR131): pacing probe - GPU timing of each presented frame (PacingProbe=1)
    "[MGPU][PO1]",                         // PO1: panel shown by itself, opened/closed
    "[MGPU][PO3]",                         // PO3 (IN87): pointer put back when the panel closes
    "[MGPU][GS1]",                         // GPU safety (SF1, IN70): a GPU error path took the safe branch
    "[MGPU][HX1]",                         // HX1 (IN92): overlay key mirrored to the picture's runtime, ignored
    "[MGPU][RC3]",                         // RC3 (IN91): picture hidden while the game runs at another size
    "[MGPU][EX1]",                         // EX1 (IN89): the game is closing - ordered shutdown started
    "[MGPU][XT1]",                         // exit trace (IN85): what is alive at each destroy event
    "[MGPU][GS2]",                         // GPU safety (SF2, IN82): teardown summary / GPU 0 resources kept
    "[MGPU][RC2]",                         // RC2: colour copy refused / resumed after a resolution change
    "[MGPU][KS1]",                         // KS2: slider picked / first arrow nudge (hook state)
    "[MGPU][PO4]",                         // PO4: Esc closed ReShade's menu / back to the panel
    "[MGPU][HK10]",                        // HK10: a hotkey combination refused / duplicate repaired
    "[MGPU][HK12]",                        // HK12: a hotkey could not be written to mgpu.ini
    "[MGPU][HK13]",                        // HK13: a fixed hotkey put back
    "[MGPU][HK14]",                        // HK14: the keyboard hook missed a key / its thread is stuck
    "[MGPU][HK17]",                        // HK17 (LR263): hotkeys kept from a raw-input game through ReShade
    "[MGPU][HK15]",                        // HK15: a hotkey moved off an earlier default
    "[MGPU][LP2]",                         // LP2 (LR175): low-latency present set aside / paused for frame generation
    "[MGPU][GC1]",                         // GC1 (LR175): crash recorder on (GpuCrashInfo=1) and its report
    "[MGPU][RR1]",                         // RR1 (LR175): restart after a driver reset (RestartAfterReset=1)
    "[MGPU][LWP1]",                        // LWP1 (LR176): the NVIDIA Frame Warp probe (LatewarpProbe=1)
    "[MGPU][KG1]",                         // KG1 (LR177): Frame Warp keeps the gun steady
    "[MGPU][NE1]",                         // NE1 (LR179): NVIDIA Frame Warp as the warp engine
    "[MGPU][HS1]",                         // HS1 (LR180): Frame Warp keeps the HUD still
    "[MGPU][NRT1]",                        // NRT1 (LR181): process state at our first NGX use
    "[MGPU][ED1]",                         // ED1 (LR183): early neural device (EarlyNeuralDevice=)
    "[MGPU][SHC]",                         // SHC (LR220): shader disk cache, one line per launch
    "[MGPU][NI1]",                         // NI1 (LR222): NVIDIA's runtime started during the countdown (once per launch)
    "[MGPU][NL1]",                         // NL1 (LR225): neural rendering loaded when switched on (NRLazyLoad=1)
    "[MGPU][RV1]",                         // RV1 (LR228): the ring's large pages taken early (once per launch)
    "[MGPU][RG6]",                         // RG6 (LR225): slow ring slots timed again (once per ring made)
    "[MGPU][LV1]",                         // LV2 (LR227): the runtime table is full (a warning, at most once)
    "[MGPU][RF1]",                         // RF1 (LR218): the bridge's runtime marked for the Atomic MGPU Edition ReShade (once per chain)
    "[MGPU][FE1]",                         // FE1 (LR221): AMD frame generation set up ahead of the picture (once per arm)
    "[MGPU][RB1]", "[MGPU][RB2]",          // RB1/RB2 (LR219): what the arm cost the game's thread, the card's wake-up (once per launch)
    "[MGPU][OF1]",                         // OF1 (LR187): MVec=estimated, the motion estimator
    "[MGPU][NC1]",                         // NC1: NR runtime compatibility (RTX 20/30/40)
};
bool release_line(const char *line)
{
    if (line == nullptr) return false;
    for (const char *t : kRelease) if (std::strstr(line, t) != nullptr) return true;
    return false;
}
bool detailed_from_ini()
{
    int v = g_detailed_ini.load(std::memory_order_relaxed);
    if (v >= 0) return v != 0;
    v = 0;
    HMODULE h = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&detailed_from_ini), &h) != FALSE && h != nullptr)
    {
        wchar_t p[1024];
        const DWORD got = GetModuleFileNameW(h, p, 1000);
        if (got > 0 && got < 1000)
        {
            wchar_t *cut = wcsrchr(p, L'\\');
            if (cut != nullptr)
            {
                wcscpy_s(cut + 1, 1000 - (size_t)(cut + 1 - p), L"mgpu.ini");
                v = (GetPrivateProfileIntW(L"MGPU", L"DetailedLog", 0, p) == 1) ? 1 : 0;
            }
        }
    }
    g_detailed_ini.store(v, std::memory_order_relaxed);
    return v != 0;
}
#endif
// The lines that repeat every few seconds for the whole run.
const char *const kPeriodic[] = {
    "[MGPU][SEAL]", "[MGPU][P9.1]", "[MGPU][R82]", "[MGPU][R71]", "[MGPU][R167]",
    "[MGPU][R101]", "[MGPU][R78]", "[MGPU][R87]", "[MGPU][R63]", "[MGPU][HL1]",
    "[MGPU][T5]", "[MGPU][OPT]", "[MGPU][FW1]", "[MGPU][R258]",
};
bool periodic(const char *line)
{
    if (line == nullptr) return false;
    for (const char *t : kPeriodic) if (std::strstr(line, t) != nullptr) return true;
    return false;
}
}

void set_detailed(bool on)
{
    g_detailed.store(on, std::memory_order_relaxed);
#ifdef MGPU_PRODUCTION
    g_detailed_ini.store(on ? 1 : 0, std::memory_order_relaxed);   // the panel/arm value wins from here on
#endif
}
bool detailed()            { return g_detailed.load(std::memory_order_relaxed); }

void info (const char *line)
{
#ifndef MGPU_PRODUCTION
    if (!g_detailed.load(std::memory_order_relaxed) && periodic(line)) return;
#else
    if (!release_line(line) && !g_detailed.load(std::memory_order_relaxed) &&
        !detailed_from_ini())
        return;
#endif
    mgpu::flight::op_scope fl(mgpu::flight::OP_LOG);
    reshade::log::message(reshade::log::level::info, line);
}

void warn (const char *line)
{
    mgpu::flight::op_scope fl(mgpu::flight::OP_LOG);
    reshade::log::message(reshade::log::level::warning, line);
}

void error(const char *line)
{
    mgpu::flight::op_scope fl(mgpu::flight::OP_LOG);
    reshade::log::message(reshade::log::level::error, line);
}
}
