// nr_early.hpp - NI1 (LR222, NREarlyStart): may NVIDIA's runtime be started during AutoArm's countdown?
// Free of Windows and NGX so it can be tested anywhere (tests/nr_early_test.cpp).
#pragma once
#include <atomic>

namespace mgpu
{
namespace nrearly
{
// Our first NGX Init must never come before the game's own (R282 Tomb Raider DX12, R287 Lunar Eclipse:
// the game's DLSS then failed or was never seen). So: only where nothing points to a game that has one.
struct facts
{
    int setting = 0;              // NREarlyStart
    int mvec_mode = 0;            // MVec: 2 = estimated from the picture. 3 = the game's own, so the game has DLSS or similar
    bool driver_ok = false;       // new enough for neural rendering
    bool game_ngx = false;        // the game started NGX, or is doing so now
    bool dlss_loaded = false;     // the NGX core, a DLSS DLL or Streamline is in the process
    bool dlss_beside = false;     // or lies beside the program
    bool recovery = false;        // V43: a recovery launch leaves NGX alone
    bool probe_first = false;     // NgxProbeAtStart=1: the probe makes the first Init
};
// nullptr = go; otherwise why not.
inline const char *refusal(const facts &f)
{
    if (f.setting != 1) return "off";
    if (f.mvec_mode != 2) return "MVec is not 2 (estimated): this looks like a game with DLSS, whose own start must come first";
    if (!f.driver_ok) return "the NVIDIA driver is too old for neural rendering";
    if (f.game_ngx) return "the game uses NVIDIA NGX itself, so its files are loaded already";
    if (f.dlss_loaded) return "DLSS or Streamline is loaded: the game's own start must come first";
    if (f.dlss_beside) return "DLSS or Streamline files lie beside the program: its own start must come first";
    if (f.recovery) return "this is a recovery launch";
    if (f.probe_first) return "NgxProbeAtStart=1";
    return nullptr;
}

// NL1 (LR225, NRLazyLoad): may the arm leave NVIDIA's session out until it is needed?
struct lazy_facts
{
    int setting = 0;           // NRLazyLoad
    bool neural = true;        // Neural
    bool super_res = false;    // SRUpscale: DLSS on the second card, uses the session
    int frame_gen = 0;         // FrameGen: 4 = NVIDIA's, uses the session
    bool nv_warp = false;      // FrameWarpEngine=1: NVIDIA's Frame Warp
    bool probe = false;        // a test that needs it from the start
};
inline const char *lazy_refusal(const lazy_facts &f)
{
    if (f.setting != 1) return "off";
    if (f.neural) return "neural rendering is on";
    if (f.super_res) return "SRUpscale=1 needs NVIDIA's runtime";
    if (f.frame_gen == 4) return "NVIDIA frame generation needs NVIDIA's runtime";
    if (f.nv_warp) return "FrameWarpEngine=1 needs NVIDIA's runtime";
    if (f.probe) return "a test setting needs neural rendering";
    return nullptr;
}

// LR227: "someone needs the session", asked again on every frame that needs it. LR225 kept the first request for
// good: NVIDIA frame generation chosen and dropped again while the files were loading still brought neural rendering up.
class request
{
    std::atomic<unsigned long long> at_{ 0 };
public:
    static const unsigned long long LAPSE_MS = 1000;
    void ask(unsigned long long now) { at_.store(now == 0 ? 1ull : now, std::memory_order_relaxed); }
    void clear() { at_.store(0, std::memory_order_relaxed); }
    bool on(unsigned long long now) const
    {
        const unsigned long long a = at_.load(std::memory_order_relaxed);
        return a != 0 && (now < a || now - a <= LAPSE_MS);
    }
};
struct load_facts
{
    bool deferred = false;     // the stage is up without the session
    bool stage_ok = false;
    bool failed = false;       // tried in this run and refused: final
    bool wanted = false;       // neural rendering is on, or a live request
    bool started = false;      // the start was launched
    bool busy = false;         // ... and is still inside NVIDIA's code
};
enum class load_step { none, launch, wait, create };
inline load_step next_load(const load_facts &f)
{
    if (!f.deferred || !f.stage_ok || f.failed || !f.wanted) return load_step::none;
    if (!f.started) return load_step::launch;
    return f.busy ? load_step::wait : load_step::create;
}

// NI2 (LR223): what the bridge does while the early start has not come back. asked = when it first needed it.
enum class wait { go, hold, give_up };
inline wait waiting(bool finished, unsigned long long asked_ms, unsigned long long now_ms, unsigned long long limit_ms)
{
    if (finished) return wait::go;
    return now_ms - asked_ms >= limit_ms ? wait::give_up : wait::hold;
}
}   // namespace nrearly
}   // namespace mgpu
