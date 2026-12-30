// flight.hpp - FL1 (LR241): the flight recorder's portable half. No Windows in
// here: tests/flight_test.cpp builds it on any compiler.
//
//   ring      a fixed block of 64-byte events, allocated with the program. Any
//             thread writes to it with two atomic steps and plain stores: no
//             lock, no allocation, no file, no wait. The oldest are overwritten.
//   analyser  runs on the recorder's own low-priority thread only. It keeps a
//             few seconds of events, says for each hitch which stage of the
//             frame took longer than it usually does, and writes the timeline
//             from 2 s before to 1 s after.
//
// It measures. Nothing in the mod reads anything back from it.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace mgpu
{
namespace flight
{
enum who : unsigned { OTHER = 0, GAME, BRIDGE, SHOW, WHO_N };
inline const char *who_name(unsigned w)
{
    static const char *const n[WHO_N] = { "other", "game", "bridge", "present" };
    return w < WHO_N ? n[w] : "?";
}

// f[] by type (all times in ms):
enum type : unsigned
{
    NONE = 0,
    G_FRAME,    // game: a frame ends. f0 since the last one, f1 the game's own part, f2 waits the mod makes on purpose (Limiter), f3 the mod's work
    G_DONE,     // game: the frame was handed over (frame = its number). dur = the mod's work in this call
    B_SEEN,     // bridge: picked the frame up. f0 = hand-over to landed on the neural card, f1 = landed to picked up
    B_COPY,     // bridge: dur = neural card's copy, f0 = the game card's staging copy (0 = not measured)
    B_NRSUB,    // bridge: neural work sent. f0 = since the frame was picked up
    B_NRDONE,   // bridge: neural work finished (the wait returned). f0 = since sent
    B_HAND,     // bridge: the pair handed to the present thread. f0 = in-between frames in it
    B_DROP,     // bridge: an older pair, not shown yet, was thrown away. See drop_* below
    P_PICK,     // present: took the pair. f0 = waited for it, f1 = hand-over to picked up, f2 = in-between frames
    P_WAKE,     // present: a timed wait ended. f0 = asked for, f1 = late by (+) / early (-), f2 = already late on entry
    P_SHOW,     // present: a frame was shown. f0 lock, f1 latency wait, f2 allocator fence, f3 recording, f4 submit, f5 Present, f6 gap, f7 expected gap
    P_HITCH,    // present: that gap was a hitch. f0 = gap, f1 = expected
    OP,         // any: background work. slot = op, dur = how long
    TYPE_N
};
// B_DROP: frame / slot are the thrown-away pair's. f0 its age, f1 its copy time, f2 generated frames lost,
// f3 presents still on the GPU, f4 what the present thread was doing (pstate), f5 for how long,
// f6 how long ago its first frame was due (- = still to come), f7 the same for its real frame.
enum pstate : unsigned { PS_IDLE = 0, PS_REPORT, PS_WAIT, PS_PRESENT, PS_WORK, PS_N };
inline const char *pstate_name(unsigned p)
{
    static const char *const n[PS_N] = { "idle", "writing a report", "waiting for a frame's slot", "in a Present", "between frames" };
    return p < PS_N ? n[p] : "?";
}

enum op : unsigned
{
    OP_TRAY_STATUS = 0, OP_TRAY_ICON, OP_VMEM_1S, OP_VMEM_REPORT, OP_HDR, OP_REFRESH, OP_WINDOW, OP_INI, OP_RECLAIM,
    OP_HOOKPROBE, OP_LOG, OP_REPORT10, OP_REPORT30, OP_TITLE, OP_MESSAGES, OP_AWAY, OP_N
};
inline const char *op_name(unsigned o)
{
    static const char *const n[OP_N] = {
        "tray status", "tray icon (Shell_NotifyIcon)", "memory query (1 s)", "memory report", "HDR check",
        "screen refresh query", "window sync", "ini write", "memory reclaim", "hook check", "log line",
        "10 s report", "30 s report", "window title", "window messages", "game-window-away check" };
    return o < OP_N ? n[o] : "?";
}

// flags on P_SHOW / P_HITCH: why this gap may be deliberate.
enum : unsigned { X_MENU = 1, X_PANEL = 2, X_AWAY = 4, X_RESIZE = 8, X_RESTART = 16 };

// LR250: event::slot is the PHYSICAL slot of the hand-over memory for every frame event (-1 = not known).
// The logical place follows from the frame number - six, whatever the adaptive ring moves - so it is not stored.
constexpr unsigned PLACES = 6;
inline int place(unsigned long long frame) { return frame != 0ull ? (int)((frame - 1ull) % PLACES) : -1; }

struct event
{
    long long qpc = 0;
    unsigned long long frame = 0;
    unsigned char ty = NONE, wh = OTHER;
    signed char slot = -1;
    unsigned char flags = 0;
    unsigned dur_us = 0;
    float f[8] = {};
    double dur() const { return (double)dur_us / 1000.0; }
};
static_assert(sizeof(event) == 56, "an event and its sequence number fill one 64-byte line");

template <unsigned N>
class ring
{
    static_assert((N & (N - 1u)) == 0u, "a power of two");
    struct alignas(64) cell { std::atomic<unsigned long long> seq{ 0 }; std::atomic<unsigned long long> w[7]; };
    cell c_[N];
    std::atomic<unsigned long long> head_{ 0 };

public:
    unsigned long long head() const { return head_.load(std::memory_order_acquire); }
    void push(const event &e)
    {
        unsigned long long w[7];
        std::memcpy(w, &e, sizeof w);
        const unsigned long long i = head_.fetch_add(1, std::memory_order_acq_rel);
        cell &c = c_[i & (N - 1u)];
        c.seq.store(0, std::memory_order_relaxed);   // being written
        std::atomic_thread_fence(std::memory_order_release);
        for (unsigned k = 0; k < 7; ++k) c.w[k].store(w[k], std::memory_order_relaxed);
        c.seq.store(i + 1u, std::memory_order_release);
    }
    // 1 = read, 0 = not written yet, -1 = already overwritten.
    int read(unsigned long long i, event &e) const
    {
        const cell &c = c_[i & (N - 1u)];
        const unsigned long long s = c.seq.load(std::memory_order_acquire);
        if (s != i + 1u) return s > i + 1u ? -1 : 0;
        unsigned long long w[7];
        for (unsigned k = 0; k < 7; ++k) w[k] = c.w[k].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (c.seq.load(std::memory_order_relaxed) != s) return -1;
        std::memcpy(static_cast<void *>(&e), w, sizeof w);
        return 1;
    }
    static constexpr unsigned size() { return N; }
};

// The reader's place in the ring. A cell its writer never finished (a thread
// stopped half way) is passed over once the ring has moved well past it.
template <unsigned N, class F>
unsigned long long drain(const ring<N> &r, unsigned long long &at, F &&sink)
{
    unsigned long long lost = 0;
    const unsigned long long h = r.head();
    if (h > at + N) { lost += h - N - at; at = h - N; }
    while (at < h)
    {
        event e;
        const int k = r.read(at, e);
        if (k == 0 && h - at < 256u) break;   // its writer is still at it: next time
        if (k == 1) sink(e); else ++lost;
        ++at;
    }
    return lost;
}

inline double pct(std::vector<float> &v, double p)   // sorts
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t i = (size_t)(p * (double)(v.size() - 1) + 0.5);
    return v[i < v.size() ? i : v.size() - 1];
}

// The stages one shown pair passes through, in order. For a hitch, the stage
// that took the most over its own usual time is named as the cause.
enum stage : unsigned
{
    ST_GAME = 0, ST_LIMITER, ST_MODGAME, ST_TRANSFER, ST_PICKUP, ST_NRREC, ST_NRGPU, ST_HAND, ST_SHOWPICK,
    ST_WAKE, ST_LOCK, ST_LATENCY, ST_FENCE, ST_RECORD, ST_SUBMIT, ST_PRESENT, ST_REPORT, ST_DROP, ST_UNKNOWN, ST_N
};
inline const char *stage_name(unsigned s)
{
    static const char *const n[ST_N] = {
        "the game itself (its own frame, its graphics card included, took longer)", "the Limiter's wait", "the mod's work on the game's thread",
        "the copy to the neural card (or the game's card finishing late)", "the bridge picking the frame up late",
        "the bridge preparing the neural pass", "the neural card's work", "the hand-over to the present thread",
        "the present thread picking the pair up late", "the timer waking late", "the present lock", "the latency wait",
        "the present allocator's fence wait", "recording the shown frame", "sending the shown frame", "the Present call",
        "the mod writing its own report", "a finished pair thrown away at hand-off", "not clear" };
    return s < ST_N ? n[s] : "?";
}

struct verdict { unsigned cause = ST_UNKNOWN; double over = 0.0; double took[ST_N] = {}, usual[ST_N] = {}; bool have[ST_N] = {}; };

class analyser
{
    double tpm_ = 10000.0;   // ticks per ms
    std::deque<event> h_;
    std::deque<event> todo_;   // hitches waiting for their second after
    long long newest_ = 0, last_timeline_ = 0;
    unsigned timelines_ = 0, hitch_no_ = 0;

    // window totals (since the last summary)
    struct opst { unsigned n = 0, over1 = 0, near_hitch = 0; double sum = 0.0, mx = 0.0; };
    opst op_[WHO_N][OP_N];
    std::vector<float> wake_, iv_, own_;
    unsigned wake_late1_ = 0, wake_entry_ = 0;
    double wake_max_ = 0.0, entry_max_ = 0.0;
    unsigned late_n_ = 0, late_by_[3] = {};
    double late_max_ = 0.0, late_max_own_ = 0.0;
    unsigned shown_ = 0, bunched_ = 0, excluded_ = 0, severe_ = 0, abs_[8] = {}, rel_[4] = {};
    double severe_max_ = 0.0, gap_max_ = 0.0;
    double prev_gap_ = 0.0;
    std::vector<float> part_[6];
    unsigned drops_ = 0, dropped_gen_ = 0, drop_state_[PS_N] = {};
    unsigned hit_ = 0, cause_[ST_N] = {};
    unsigned long long lost_ = 0;

    double ms(long long a, long long b) const { return (double)(a - b) / tpm_; }

    static double median(std::vector<float> v)
    {
        if (v.empty()) return 0.0;
        std::nth_element(v.begin(), v.begin() + (long)(v.size() / 2), v.end());
        return v[v.size() / 2];
    }

public:
    static constexpr double BEFORE_MS = 2000.0, AFTER_MS = 1000.0;
    unsigned max_timelines = 40;
    double timeline_every_ms = 5000.0;

    explicit analyser(double ticks_per_ms) : tpm_(ticks_per_ms > 0.0 ? ticks_per_ms : 10000.0) {}
    void note_lost(unsigned long long n) { lost_ += n; }
    unsigned timelines() const { return timelines_; }
    unsigned hitches() const { return hitch_no_; }

    static const double *abs_limits() { static const double a[8] = { 8, 12, 16.7, 25, 33, 50, 100, 200 }; return a; }
    static const double *rel_limits() { static const double a[4] = { 1.5, 2, 3, 5 }; return a; }

    void feed(const event &e)
    {
        if (e.ty == NONE || e.ty >= TYPE_N) return;
        if (e.qpc > newest_) newest_ = e.qpc;
        h_.push_back(e);
        while (!h_.empty() && ms(newest_, h_.front().qpc) > BEFORE_MS + AFTER_MS + 3000.0) h_.pop_front();
        switch (e.ty)
        {
        case G_FRAME:
            if (e.f[0] > 0.0f && e.f[0] < 1000.0f)
            {
                // Late: over 1.5x the usual spacing (the median so far in this window).
                if (iv_.size() >= 20)
                {
                    const double m = median(iv_);
                    if (e.f[0] > 1.5 * m)
                    {
                        ++late_n_;
                        const double mo = median(own_);
                        const double a = e.f[1] - mo, b = e.f[2], c = e.f[3];
                        // The Limiter only fills what is left, so in a late frame it counts only
                        // when it is itself longer than a whole usual frame.
                        ++late_by_[(b > m && b >= a) ? 1 : (c > a && c > b) ? 2 : 0];
                        if (e.f[0] > late_max_) { late_max_ = e.f[0]; late_max_own_ = e.f[1]; }
                    }
                }
                iv_.push_back(e.f[0]); own_.push_back(e.f[1]);
            }
            break;
        case P_WAKE:
            if (e.f[2] > 0.0f) { ++wake_entry_; entry_max_ = (std::max)(entry_max_, (double)e.f[2]); }
            else
            {
                wake_.push_back(e.f[1]);
                if (e.f[1] > 1.0f) ++wake_late1_;
                wake_max_ = (std::max)(wake_max_, (double)e.f[1]);
            }
            break;
        case P_SHOW:
        {
            ++shown_;
            for (unsigned k = 0; k < 6; ++k) part_[k].push_back(e.f[k]);
            const double g = e.f[6], st = e.f[7];
            if (g <= 0.0) break;
            if (e.flags != 0) { if (st > 0.0 && g > 2.0 * st) ++excluded_; prev_gap_ = 0.0; break; }
            for (unsigned k = 0; k < 8; ++k) if (g > abs_limits()[k]) ++abs_[k];
            if (g >= 200.0) { ++severe_; severe_max_ = (std::max)(severe_max_, g); }
            gap_max_ = (std::max)(gap_max_, g);
            if (st > 0.0)
            {
                for (unsigned k = 0; k < 4; ++k) if (g > rel_limits()[k] * st) ++rel_[k];
                if (prev_gap_ > 1.4 * st && g < 0.6 * st) ++bunched_;   // the frame after a late one came right behind it
            }
            prev_gap_ = g;
            break;
        }
        case B_DROP:
            ++drops_; dropped_gen_ += (unsigned)e.f[2];
            { const unsigned p = (unsigned)e.f[4]; ++drop_state_[p < PS_N ? p : PS_IDLE]; }
            break;
        case OP:
            if (e.slot >= 0 && e.slot < (int)OP_N && e.wh < WHO_N)
            {
                opst &o = op_[e.wh][e.slot];
                ++o.n; o.sum += e.dur(); o.mx = (std::max)(o.mx, e.dur()); if (e.dur() > 1.0) ++o.over1;
            }
            break;
        case P_HITCH:
            todo_.push_back(e);
            break;
        default: break;
        }
    }

    // Per frame number: when each stage ended.
    struct chain { long long done = 0, sub = 0, nrdone = 0, hand = 0; double v[ST_N] = {}; bool have[ST_N] = {}; };
    // Stage times of the pair with this frame number, from the events kept.
    chain walk(unsigned long long frame) const
    {
        chain c;
        const event *gf = nullptr;
        long long seen = 0;
        auto put = [&](unsigned s, double x) { if (x < 0.0) x = 0.0; c.v[s] = c.have[s] ? (std::max)(c.v[s], x) : x; c.have[s] = true; };
        for (const event &e : h_)
        {
            if (e.ty == G_FRAME) { gf = &e; continue; }
            if (e.frame != frame || frame == 0ull) continue;
            switch (e.ty)
            {
            case G_DONE:
                c.done = e.qpc;
                if (gf != nullptr && ms(e.qpc, gf->qpc) < 500.0) { put(ST_GAME, gf->f[1]); put(ST_LIMITER, gf->f[2]); put(ST_MODGAME, gf->f[3]); }
                break;
            case B_SEEN: seen = e.qpc; put(ST_TRANSFER, e.f[0]); put(ST_PICKUP, e.f[1]); break;
            case B_NRSUB: c.sub = e.qpc; if (seen != 0) put(ST_NRREC, ms(e.qpc, seen)); break;
            case B_NRDONE: c.nrdone = e.qpc; put(ST_NRGPU, e.f[0]); break;
            case B_HAND:
                c.hand = e.qpc;
                { const long long from = c.nrdone != 0 ? c.nrdone : c.sub; if (from != 0) put(ST_HAND, ms(e.qpc, from)); }
                break;
            case P_PICK: put(ST_SHOWPICK, e.f[1]); break;
            default: break;
            }
        }
        return c;
    }

    verdict judge(const event &hit) const
    {
        verdict v;
        const long long from = hit.qpc - (long long)((double)hit.f[0] * tpm_);
        const double excess = (double)hit.f[0] - (double)hit.f[1];
        // This pair, and what the pairs before it usually took.
        const chain me = walk(hit.frame);
        std::vector<unsigned long long> fr;
        for (const event &e : h_)
            if (e.ty == P_PICK && e.frame != 0ull && e.frame < hit.frame && (fr.empty() || fr.back() != e.frame)) fr.push_back(e.frame);
        if (fr.size() > 40) fr.erase(fr.begin(), fr.end() - 40);
        std::vector<float> us[ST_N];
        for (unsigned long long f : fr)
        {
            const chain c = walk(f);
            for (unsigned s = 0; s < ST_WAKE; ++s) if (c.have[s]) us[s].push_back((float)c.v[s]);
        }
        for (unsigned s = 0; s < ST_WAKE; ++s) if (me.have[s]) { v.have[s] = true; v.took[s] = me.v[s]; v.usual[s] = median(us[s]); }
        // The present thread's own parts, inside the gap.
        bool dropped = false;
        std::vector<float> pu[6];
        for (const event &e : h_)
        {
            if (e.qpc < from && e.ty == P_SHOW) for (unsigned k = 0; k < 6; ++k) pu[k].push_back(e.f[k]);
            if (e.qpc < from || e.qpc > hit.qpc) continue;
            if (e.ty == P_WAKE && e.f[2] <= 0.0f) { v.have[ST_WAKE] = true; v.took[ST_WAKE] = (std::max)(v.took[ST_WAKE], (double)e.f[1]); }
            if (e.ty == B_DROP) dropped = true;
            if (e.ty == OP && e.wh == SHOW && (e.slot == (int)OP_REPORT10 || e.slot == (int)OP_REPORT30))
            { v.have[ST_REPORT] = true; v.took[ST_REPORT] += e.dur(); }
            if (e.ty == P_SHOW && e.qpc == hit.qpc)
                for (unsigned k = 0; k < 6; ++k) { v.have[ST_LOCK + k] = true; v.took[ST_LOCK + k] = e.f[k]; }
        }
        for (unsigned k = 0; k < 6; ++k) v.usual[ST_LOCK + k] = median(pu[k]);
        for (unsigned s = 0; s < ST_DROP; ++s)
        {
            if (!v.have[s]) continue;
            // The Limiter's wait shrinks when the game is slow; it is a cause only when it grows the frame.
            double over = v.took[s] - v.usual[s];
            if (s == ST_LIMITER && v.have[ST_GAME]) over += (std::min)(0.0, v.took[ST_GAME] - v.usual[ST_GAME]);
            if (s == ST_GAME && v.have[ST_LIMITER]) over += (std::min)(0.0, v.took[ST_LIMITER] - v.usual[ST_LIMITER]);
            if (over > v.over) { v.over = over; v.cause = s; }
        }
        if (v.over < 0.3 * excess) { if (dropped) v.cause = ST_DROP; else v.cause = ST_UNKNOWN; }
        return v;
    }

    // Everything ready to be written to the report file.
    template <class Clock>
    std::string take(bool all, Clock &&clock)
    {
        std::string out;
        while (!todo_.empty() && (all || ms(newest_, todo_.front().qpc) >= AFTER_MS))
        {
            const event hit = todo_.front();
            todo_.pop_front();
            const verdict v = judge(hit);
            ++hit_; ++hitch_no_; ++cause_[v.cause];
            char l[700];
            int n = snprintf(l, sizeof l, "HITCH %u  %s  frame %llu  gap %.1f ms (expected %.1f)  cause: %s", hitch_no_,
                             clock(hit.qpc).c_str(), hit.frame, hit.f[0], hit.f[1], stage_name(v.cause));
            if (v.cause < ST_DROP && n > 0 && n < (int)sizeof l)
                n += snprintf(l + n, sizeof l - (size_t)n, ", %.1f ms where %.1f is usual", v.took[v.cause], v.usual[v.cause]);
            out += l; out += "\r\n";
            // Background work that ran inside the gap or in the 30 ms before it.
            const long long from = hit.qpc - (long long)(((double)hit.f[0] + 30.0) * tpm_);
            bool seen[WHO_N][OP_N] = {};
            for (const event &e : h_)
                if (e.ty == OP && e.wh != OTHER && e.qpc >= from && e.qpc - (long long)(e.dur() * tpm_) <= hit.qpc && e.slot >= 0 && e.slot < (int)OP_N)
                {
                    if (!seen[e.wh][e.slot]) { seen[e.wh][e.slot] = true; ++op_[e.wh][e.slot].near_hitch; }
                    if (e.dur() >= 0.2)
                    {
                        snprintf(l, sizeof l, "    background work close by: %s on the %s thread, %.2f ms\r\n", op_name((unsigned)e.slot), who_name(e.wh), e.dur());
                        out += l;
                    }
                }
            const bool big = hit.f[0] >= 15.0f || v.cause != ST_GAME;
            if (big && timelines_ < max_timelines && (last_timeline_ == 0 || ms(hit.qpc, last_timeline_) >= timeline_every_ms))
            {
                last_timeline_ = hit.qpc;
                ++timelines_;
                timeline(out, hit, v);
            }
        }
        return out;
    }

    void timeline(std::string &out, const event &hit, const verdict &v) const
    {
        char l[400];
        out += "    stage by stage (this pair / usual, ms):\r\n";
        for (unsigned s = 0; s < ST_DROP; ++s)
            if (v.have[s]) { snprintf(l, sizeof l, "      %8.2f / %6.2f  %s\r\n", v.took[s], v.usual[s], stage_name(s)); out += l; }
        out += "    timeline, ms from the hitch:\r\n";
        std::vector<const event *> p;
        for (const event &e : h_)
        {
            const double t = ms(e.qpc, hit.qpc);
            if (t >= -BEFORE_MS && t <= AFTER_MS) p.push_back(&e);
        }
        std::stable_sort(p.begin(), p.end(), [](const event *a, const event *b) { return a->qpc < b->qpc; });
        for (const event *e : p) { line(l, sizeof l, *e, ms(e->qpc, hit.qpc)); out += l; }
        out += "\r\n";
    }

    static void line(char *l, size_t cap, const event &e, double t)
    {
        const float *f = e.f;
        char b[300]; b[0] = 0;
        switch (e.ty)
        {
        case G_FRAME: snprintf(b, sizeof b, "game frame ends: %.2f since the last (game %.2f, waits %.2f, mod %.2f)", f[0], f[1], f[2], f[3]); break;
        case G_DONE: snprintf(b, sizeof b, "frame %llu handed over (mod's work %.2f)", e.frame, e.dur()); break;
        case B_SEEN: snprintf(b, sizeof b, "frame %llu picked up, slot %d (place %d): hand-over to landed %.2f, landed to picked up %.2f", e.frame, e.slot, place(e.frame), f[0], f[1]); break;
        case B_COPY: snprintf(b, sizeof b, "frame %llu copy times, slot %d (place %d): neural card %.2f, game card %.2f", e.frame, e.slot, place(e.frame), e.dur(), f[0]); break;
        case B_NRSUB: snprintf(b, sizeof b, "frame %llu neural work sent, slot %d (place %d), %.2f after pick-up", e.frame, e.slot, place(e.frame), f[0]); break;
        case B_NRDONE: snprintf(b, sizeof b, "frame %llu neural work done, slot %d (place %d), %.2f after sending", e.frame, e.slot, place(e.frame), f[0]); break;
        case B_HAND: snprintf(b, sizeof b, "frame %llu pair handed to the present thread, slot %d (place %d) (%.0f in-between)", e.frame, e.slot, place(e.frame), f[0]); break;
        case B_DROP: snprintf(b, sizeof b, "frame %llu PAIR THROWN AWAY, slot %d (place %d): age %.2f, copy %.2f, %.0f generated lost, %.0f present(s) still on the GPU, "
                              "present thread %s for %.2f, first frame overdue by %.2f, real frame by %.2f", e.frame, e.slot, place(e.frame), f[0], f[1], f[2], f[3],
                              pstate_name((unsigned)f[4]), f[5], f[6], f[7]); break;
        case P_PICK: snprintf(b, sizeof b, "frame %llu pair taken, slot %d (place %d): waited %.2f, %.2f after hand-over, %.0f in-between", e.frame, e.slot, place(e.frame), f[0], f[1], f[2]); break;
        case P_WAKE:
            if (f[2] > 0.0f) snprintf(b, sizeof b, "slot was already %.2f past when reached", f[2]);
            else snprintf(b, sizeof b, "wait %.2f, woke %+.3f", f[0], f[1]);
            break;
        case P_SHOW: snprintf(b, sizeof b, "SHOWN frame %llu, slot %d (place %d), gap %.2f (expected %.2f) | lock %.2f latency %.2f fence %.2f record %.2f submit %.2f Present %.2f%s",
                              e.frame, e.slot, place(e.frame), f[6], f[7], f[0], f[1], f[2], f[3], f[4], f[5], e.flags ? " (menu/panel/Alt-Tab/resize: not counted)" : ""); break;
        case P_HITCH: snprintf(b, sizeof b, "<<<<<<<< HITCH, gap %.2f", f[0]); break;
        case OP: snprintf(b, sizeof b, "background: %s %.3f", op_name((unsigned)e.slot), e.dur()); break;
        default: break;
        }
        snprintf(l, cap, "      %+9.2f  %-7s  %s\r\n", t, who_name(e.wh), b);
    }

    // The log's short version: up to four lines, then a fresh window.
    std::vector<std::string> summary(double seconds, int precise_wait)
    {
        std::vector<std::string> r;
        char l[1000];
        if (shown_ != 0 || iv_.size() > 10)
        {
            int n = snprintf(l, sizeof l, "[MGPU][FL1] last %.0f s: %u hitch(es)", seconds, hit_);
            for (unsigned k = 0; k < ST_N; ++k)   // most frequent first
            {
                unsigned best = ST_N;
                for (unsigned s = 0; s < ST_N; ++s) if (cause_[s] != 0 && (best == ST_N || cause_[s] > cause_[best])) best = s;
                if (best == ST_N || n <= 0 || n > (int)sizeof l - 160) break;
                n += snprintf(l + n, sizeof l - (size_t)n, "%s %u x %s", k == 0 ? ":" : ",", cause_[best], stage_name(best));
                cause_[best] = 0;
            }
            r.push_back(l);
            const double im = median(iv_), om = median(own_);
            snprintf(l, sizeof l, "[MGPU][FL1] game frames %u, usual spacing %.2f ms (game's own part %.2f): %u late (over 1.5x) - the game itself %u, "
                     "the Limiter %u, the mod's work %u; latest %.1f ms, of which the game itself %.1f.",
                     (unsigned)iv_.size(), im, om, late_n_, late_by_[0], late_by_[1], late_by_[2], late_max_, late_max_own_);
            r.push_back(l);
            n = snprintf(l, sizeof l, "[MGPU][FD3] shown %u, gaps over 8/12/16.7/25/33/50/100/200 ms: %u/%u/%u/%u/%u/%u/%u/%u, over 1.5x/2x/3x/5x the "
                     "expected gap: %u/%u/%u/%u, longest %.1f ms; stalls of 200 ms or more %u; left out (menu, panel, Alt-Tab, resize, restart) %u; "
                     "bunched after a late frame %u | pairs thrown away %u (%u generated frames)",
                     shown_, abs_[0], abs_[1], abs_[2], abs_[3], abs_[4], abs_[5], abs_[6], abs_[7], rel_[0], rel_[1], rel_[2], rel_[3], gap_max_,
                     severe_, excluded_, bunched_, drops_, dropped_gen_);
            for (unsigned p = 0; p < PS_N && n > 0 && n < (int)sizeof l - 80; ++p)
                if (drop_state_[p]) n += snprintf(l + n, sizeof l - (size_t)n, ", present thread %s %u", pstate_name(p), drop_state_[p]);
            r.push_back(l);
            const double w95 = pct(wake_, 0.95), w99 = pct(wake_, 0.99), w999 = pct(wake_, 0.999);
            n = snprintf(l, sizeof l, "[MGPU][FL2] timer (FGPreciseWait=%d) late by p95 %.2f, p99 %.2f, p99.9 %.2f, max %.2f ms (%u waits, %u over 1 ms); "
                         "slot already past on arrival %u (max %.2f) | shown-frame parts p50/p99/max:",
                         precise_wait, w95, w99, w999, wake_max_, (unsigned)wake_.size(), wake_late1_, wake_entry_, entry_max_);
            static const char *const pn[6] = { "lock", "latency", "fence", "record", "submit", "Present" };
            for (unsigned k = 0; k < 6 && n > 0 && n < (int)sizeof l - 60; ++k)
                n += snprintf(l + n, sizeof l - (size_t)n, " %s %.2f/%.2f/%.2f", pn[k], pct(part_[k], 0.5), pct(part_[k], 0.99), pct(part_[k], 1.0));
            r.push_back(l);
        }
        // Background work on the three frame threads, the longest first.
        struct ref { unsigned w, o; };
        std::vector<ref> o;
        for (unsigned w = GAME; w < WHO_N; ++w) for (unsigned i = 0; i < OP_N; ++i) if (op_[w][i].n) o.push_back({ w, i });
        if (!o.empty())
        {
            std::sort(o.begin(), o.end(), [&](const ref &a, const ref &b) { return op_[a.w][a.o].mx > op_[b.w][b.o].mx; });
            int n = snprintf(l, sizeof l, "[MGPU][FL3] background work on frame threads (thread: work, count, avg/max ms, near a hitch):");
            for (size_t i = 0; i < o.size() && i < 9 && n > 0 && n < (int)sizeof l - 110; ++i)
            {
                const opst &s = op_[o[i].w][o[i].o];
                n += snprintf(l + n, sizeof l - (size_t)n, "%s %s: %s %u, %.2f/%.2f, %u", i ? " |" : "", who_name(o[i].w), op_name(o[i].o), s.n,
                              s.sum / s.n, s.mx, s.near_hitch);
            }
            r.push_back(l);
        }
        if (lost_ != 0) { snprintf(l, sizeof l, "[MGPU][FL1] %llu event(s) were overwritten before they were read.", lost_); r.push_back(l); }
        reset();
        return r;
    }

    void reset()
    {
        for (auto &w : op_) for (auto &x : w) x = opst{};
        wake_.clear(); iv_.clear(); own_.clear(); for (auto &x : part_) x.clear();
        wake_late1_ = wake_entry_ = late_n_ = shown_ = bunched_ = excluded_ = severe_ = drops_ = dropped_gen_ = hit_ = 0;
        wake_max_ = entry_max_ = late_max_ = late_max_own_ = severe_max_ = gap_max_ = prev_gap_ = 0.0;
        for (auto &x : late_by_) x = 0;
        for (auto &x : abs_) x = 0;
        for (auto &x : rel_) x = 0;
        for (auto &x : drop_state_) x = 0;
        for (auto &x : cause_) x = 0;
        lost_ = 0;
    }
};
} // namespace flight
} // namespace mgpu
