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
#pragma once
#include <cstdint>

namespace mgpu
{
namespace hotkey_hold
{
enum : unsigned char { ctrl = 1, alt = 2, shift = 4 };
constexpr unsigned long long hold_ms = 700, hold_ms_max = 3000;   // modifiers alone (LR263: 1500, fixed)
constexpr unsigned long long together_ms = 400, again_ms = 3000;
constexpr unsigned long long blind_ms = 300;    // a hook that works was called for the very keys we see held
struct combo { unsigned char mods = 0, vk = 0; bool any_shift = false; };
inline int bits(unsigned char m) { return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1); }

struct state
{
    unsigned char mods = 0, vk = 0;             // what was held last time; the main key being held back
    bool blind = false;
    unsigned long long since = 0, first = 0, used = 0;   // first: when CTRL or ALT alone went down; used: our last key
    unsigned long long limit = hold_ms;                  // HotkeyHoldMs; 0: from the main key on only

    // down(vk): is the key physically held? esc_ours: the panel was drawn just now, Esc closes it.
    template <class Down>
    bool step(unsigned long long now, unsigned char m, unsigned long long hook_age_ms, bool ours_in_front, bool esc_ours,
              const combo *c, unsigned n, Down down)
    {
        if (!ours_in_front) { const unsigned long long l = limit; *this = state{}; limit = l; return false; }
        if (m != mods)
        {
            if ((m & ~mods) != 0) blind = hook_age_ms > blind_ms;   // a modifier went down: did the hook hear of it?
            if ((mods & (ctrl | alt)) == 0) first = now;
            mods = m; since = now;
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
        const bool meant = since - first <= together_ms || (used != 0 && now - used <= again_ms);
        return wait && meant && now - since < limit;
    }
};
} // namespace hotkey_hold
} // namespace mgpu
