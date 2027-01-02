// Atomic MGPU Bridge - LR263 (HK17): keeping our key combinations from a game when the keyboard hook is blind.
//
// The main key of a combination (the H of CTRL+ALT+H) is kept from the game by a low-level keyboard hook. In a game that
// reads the keyboard as RAW INPUT Windows does not call such a hook when it belongs to the same program: Cyberpunk 2077 and
// Rise of the Tomb Raider, "hook last called: never". The game then used the H as well.
// There ReShade holds the game's input back instead, one frame at a time (as it does under the open panel; releases of
// keys the game saw go down still reach it). This decides for which frames - no Windows calls, tested on its own:
//  - from the moment exactly the modifiers of one of our combinations are held, if there are two or more of them (the
//    main key would reach the game before the next frame could stop it) - for hold_ms (HotkeyHoldMs), then not until
//    something changes. LR264: only when they went down together (within together_ms) or one of our keys was used just now:
//    a player who crouches with CTRL and later presses ALT must not lose the mouse for that;
//  - with one modifier (CTRL+H chosen by the user) only from the main key on: CTRL alone belongs to the game;
//  - until the main key is up again, also when the modifiers are let go first (a held key repeats).
// LR270 (HK18): until_up, now the default (HotkeyHold=2: the rules above alone). Control Resonant still got the H: CTRL+ALT kept
// down for repeated presses outlast the limit, and CTRL a moment before ALT did not count as "together". So with two or more
// modifiers the game's input is held back from the moment they are all down until they are not - at most hold_cap_ms, in case
// Windows ever leaves a modifier reading as down.
#pragma once
#include <cstdint>

namespace mgpu
{
namespace hotkey_hold
{
enum : unsigned char { ctrl = 1, alt = 2, shift = 4 };
constexpr unsigned long long hold_ms = 700, hold_ms_max = 3000;   // modifiers alone (LR263: 1500, fixed)
constexpr unsigned long long together_ms = 400, again_ms = 3000;
constexpr unsigned long long hold_cap_ms = 30000;
constexpr unsigned long long blind_ms = 300;    // a hook that works was called for the very keys we see held
struct combo { unsigned char mods = 0, vk = 0; bool any_shift = false; };
inline int bits(unsigned char m) { return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1); }

struct state
{
    unsigned char mods = 0, vk = 0;             // what was held last time; the main key being held back
    bool blind = false;
    unsigned long long since = 0, first = 0, used = 0;   // first: when CTRL or ALT alone went down; used: our last key
    unsigned long long limit = hold_ms;                  // HotkeyHoldMs; 0: from the main key on only
    bool until_up = false;                               // HK18: HotkeyHold=1
    // For the log line, set in the frame a main key is first seen down: was the input held back before it, and for how long.
    bool fresh = false, before = false;
    unsigned long long held_from = 0, lead = 0, apart = 0;   // apart: ms between the first modifier and the last

    // down(vk): is the key physically held? esc_ours: the panel was drawn just now, Esc closes it.
    template <class Down>
    bool step(unsigned long long now, unsigned char m, unsigned long long hook_age_ms, bool ours_in_front, bool esc_ours,
              const combo *c, unsigned n, Down down)
    {
        const unsigned char was = vk;
        const unsigned long long from = held_from;
        const bool r = decide(now, m, hook_age_ms, ours_in_front, esc_ours, c, n, down);
        fresh = r && vk != 0 && vk != 0x1B && was != vk;
        if (fresh) { before = from != 0; lead = before ? now - from : 0; apart = since_mods - first; }
        held_from = !r ? 0 : from != 0 ? from : now;
        return r;
    }

private:
    unsigned long long since_mods = 0;   // when the held modifiers last changed
    template <class Down>
    bool decide(unsigned long long now, unsigned char m, unsigned long long hook_age_ms, bool ours_in_front, bool esc_ours,
              const combo *c, unsigned n, Down down)
    {
        if (!ours_in_front) { const unsigned long long l = limit; const bool u = until_up; *this = state{}; limit = l; until_up = u; return false; }
        if (m != mods)
        {
            if ((m & ~mods) != 0) blind = hook_age_ms > blind_ms;   // a modifier went down: did the hook hear of it?
            if ((mods & (ctrl | alt)) == 0) first = now;
            mods = m; since = since_mods = now;
        }
        if (vk != 0) { if (down(vk)) { since = used = now; return true; } vk = 0; }
        if (esc_ours && hook_age_ms > blind_ms && down(0x1B)) { vk = 0x1B; return true; }
        if (!blind || (m & (ctrl | alt)) == 0) return false;
        bool wait = false;
        for (unsigned i = 0; i < n; ++i)
        {
            const unsigned char want = c[i].any_shift ? (unsigned char)(c[i].mods & ~shift) : c[i].mods;
            const unsigned char have = c[i].any_shift ? (unsigned char)(m & ~shift) : m;
            if (c[i].vk == 0 || (want & (ctrl | alt)) == 0 || want != have) continue;
            if (down(c[i].vk)) { vk = c[i].vk; since = used = now; return true; }
            if (bits(want) >= 2) wait = true;
        }
        if (until_up && limit != 0) return wait && now - since < hold_cap_ms;   // HK18
        const bool meant = since - first <= together_ms || (used != 0 && now - used <= again_ms);
        return wait && meant && now - since < limit;
    }
};
} // namespace hotkey_hold
} // namespace mgpu
