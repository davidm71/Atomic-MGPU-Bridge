// send_sooner.hpp - LR247 (SA2): when a finished frame is announced to the second card.
//
// The frame's copy is recorded into the list ReShade submits AFTER the effects event, so the
// effects event itself is too early to announce it. Until LR246 the announcement therefore came
// with the NEXT frame's effects event: a whole game frame later (measured: hand-over to arrival
// 28.0 ms at a 25.0 ms frame with a 2.8 ms copy). ReShade submits the list and then calls the
// swap chain's own Present, where GamePresentSkip already has a hook - the first moment the
// announcement is safe. A frame not announced there (no hook, another thread) is announced with
// the next effects event, exactly as before.
//
// Kept free of D3D12 so it can be tested anywhere (tests/send_sooner_test.cpp).
#pragma once

namespace mgpu
{
namespace send_sooner
{
constexpr unsigned AT_EFFECTS = 0u, AT_PRESENT_EVENT = 1u, AT_SUBMITTED = 2u;   // stream_state::signal_at

// The effects event of the next frame: does frame `produced` still have to be announced?
inline bool due_at_effects(unsigned mode, unsigned long long produced, unsigned long long announced)
{
    return produced != 0ull && mode != AT_PRESENT_EVENT && announced < produced;   // once each, also when switched in play
}

// The game's own Present, after ReShade submitted the list: announce `pending` now?
inline bool due_at_submitted(unsigned mode, unsigned long long pending, unsigned long long produced, unsigned long long announced)
{
    return mode == AT_SUBMITTED && pending != 0ull && pending == produced && announced < pending;
}

// LR248: may the second card's copy of frame f be prepared now? What the copy carries (motion
// vectors, HUD-less picture) is only known once the game has recorded f. Announced a frame late,
// f + 1 was always recorded by the time f arrived; announced with the frame it often is not, and
// a copy prepared then left the vectors out: "motion vectors: OFF" and no generated frames.
inline bool may_prepare_copy(unsigned long long f, unsigned long long produced) { return f != 0ull && f <= produced; }

// LR250 (SA4): how each frame was really announced. The setting says how it was meant to be: with it on, a
// frame whose own moment was missed still goes out with the next effects event, and was counted as early.
enum class way : unsigned { unknown = 0, early, fallback, effects, present_event, count };
inline const char *way_name(way w)
{
    static const char *const n[] = { "unknown", "announced early", "early announcement missed, sent with the next frame", "sent with the next frame", "present event" };
    return w < way::count ? n[(unsigned)w] : "?";
}
// At the next effects event: `recorded_mode` is the mode when the frame was recorded, not the one set since.
inline way way_at_effects(unsigned recorded_mode) { return recorded_mode == AT_SUBMITTED ? way::fallback : way::effects; }
// Written by the game's thread, read by the bridge, both under the stream lock. Deeper than any backlog the ring allows.
struct way_log
{
    static constexpr unsigned N = 64u;
    unsigned long long frame[N] = {};
    way how[N] = {};
    void note(unsigned long long f, way w) { if (f != 0ull) { frame[f % N] = f; how[f % N] = w; } }
    way of(unsigned long long f) const { return f != 0ull && frame[f % N] == f ? how[f % N] : way::unknown; }
    void clear() { for (unsigned i = 0; i < N; ++i) { frame[i] = 0ull; how[i] = way::unknown; } }
};
// "Not working here": 300 frames in a row missed their moment. One real early announcement ends it at once.
struct hook_watch
{
    unsigned missed = 0; bool dead = false;
    bool miss() { if (missed < 300u && ++missed == 300u) { dead = true; return true; } return false; }   // true once: say so
    void success() { missed = 0; dead = false; }
};

// GP2's brake waits for the render card to finish an older frame. Announced sooner, "announced"
// is one frame further on at that moment: step back one more, so the game is held exactly as before.
inline unsigned long long brake_target(unsigned mode, unsigned long long produced, unsigned long long announced, unsigned latency)
{
    const unsigned long long back = (unsigned long long)latency + ((mode == AT_SUBMITTED && announced != 0ull && announced == produced) ? 1ull : 0ull);
    return announced > back ? announced - back : 0ull;
}
}   // namespace send_sooner
}   // namespace mgpu
