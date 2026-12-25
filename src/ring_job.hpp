// ring_job.hpp - RB1 (RingBackground): the hand-over between the thread that makes the ring and the
// thread that uses it, kept free of Windows and D3D12 so it can be tested anywhere
// (tests/ring_job_test.cpp). Whoever does not get the result never has to guess who frees it:
//   publish() false  -> the job was cancelled: the WORKER still owns the result and frees it;
//   take() true      -> the caller owns it;
//   cancel() true    -> the result had been published and nobody took it: the CANCELLER owns it.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace mgpu
{
namespace ringjob
{
template <class R>
class slot
{
    std::mutex m_;
    std::condition_variable cv_;
    bool cancelled_ = false, has_ = false, finished_ = false;
    R r_{};
public:
    std::atomic<bool> stop{ false };   // the worker looks at this between copies

    bool publish(const R &r)
    {
        std::lock_guard<std::mutex> g(m_);
        if (cancelled_) return false;
        r_ = r; has_ = true;
        return true;
    }
    // The worker's last act: it holds nothing any more.
    void finish()
    {
        std::lock_guard<std::mutex> g(m_);
        finished_ = true;
        cv_.notify_all();
    }
    bool ready()
    {
        std::lock_guard<std::mutex> g(m_);
        return has_;
    }
    bool take(R &out)
    {
        std::lock_guard<std::mutex> g(m_);
        if (!has_) return false;
        out = r_; r_ = R{}; has_ = false;
        return true;
    }
    bool cancel(R &out)
    {
        stop.store(true);
        std::lock_guard<std::mutex> g(m_);
        cancelled_ = true;
        if (!has_) return false;
        out = r_; r_ = R{}; has_ = false;
        return true;
    }
    bool wait_finished(unsigned ms)
    {
        std::unique_lock<std::mutex> g(m_);
        return cv_.wait_for(g, std::chrono::milliseconds(ms), [this] { return finished_; });
    }
};

// RB2: has the card left its idle state? The first copies against the latest ones.
class wake
{
    static const unsigned N = 8;
    double first_[N] = {}, last_[N] = {};
    unsigned n_ = 0;
    double best_ = 0.0, ref_ = 0.0, flat_ = 0.0;   // LR221: fastest median; the last clear step; ms of copying since that step
    static double mid(const double *v, unsigned n)   // median: one late wake-up of the thread does not count
    {
        double s[N];
        for (unsigned i = 0; i < n; ++i)
        {
            unsigned k = i;
            while (k > 0 && s[k - 1] > v[i]) { s[k] = s[k - 1]; --k; }
            s[k] = v[i];
        }
        return n != 0 ? s[n / 2] : 0.0;
    }
public:
    void add(double ms)
    {
        if (n_ < N) first_[n_] = ms;
        last_[n_ % N] = ms;
        ++n_;
        if (n_ < N) return;
        const double m = last();
        if (best_ <= 0.0 || m < best_) best_ = m;
        if (ref_ <= 0.0 || m < 0.93 * ref_) { ref_ = m; flat_ = 0.0; }
        else flat_ += ms;
    }
    double first() const { return mid(first_, n_ < N ? n_ : N); }
    double last() const { return mid(last_, n_ < N ? n_ : N); }
    bool awake() const { return n_ >= 2 * N && last() > 0.0 && first() > 1.6 * last(); }
    // LR221: awake is not the end - the card speeds up in steps (2.86, 1.54, then about 0.85 ms for 8 MB in the
    // lab's logs). Settled = awake, and flat_ms of copying brought nothing more.
    bool settled(double flat_ms) const { return awake() && flat_ >= flat_ms; }
    double best() const { return best_; }
};

// RB2: ms until AutoArm fires, as far as it can be told. It needs (all the frames OR all the time) AND a quiet
// swap chain.
inline unsigned long long autoarm_left(unsigned long long frame, unsigned long long frames_at, unsigned long long ms,
                                       unsigned long long ms_at, unsigned long long quiet, unsigned long long quiet_at)
{
    const unsigned long long by_time = ms >= ms_at ? 0 : ms_at - ms;
    unsigned long long by_frame = frame >= frames_at ? 0 : by_time;
    if (frame > 0 && frame < frames_at) by_frame = (frames_at - frame) * ms / frame;
    const unsigned long long left = by_frame < by_time ? by_frame : by_time;
    const unsigned long long q = quiet >= quiet_at ? 0 : quiet_at - quiet;
    return left > q ? left : q;
}

// What a ring was made for. A ring is used only when every part matches the arm that asks for it.
struct key
{
    const void *device = nullptr;
    unsigned long long heap = 0, slot = 0, copy = 0, payload = 0;
    unsigned slots = 0;
    bool operator==(const key &o) const
    {
        return device == o.device && heap == o.heap && slot == o.slot && copy == o.copy && payload == o.payload &&
               slots == o.slots;
    }
};

// The arm is at the point where it needs a ring.
enum class step
{
    foreground,   // make it here, as before
    start,        // start a background job and come back next frame
    wait,         // a job is running: come back next frame
    adopt,        // the finished ring fits: use it
    replace       // the finished ring does not fit (the picture or the vectors changed): drop it, start again
};
const unsigned MAX_STARTS = 3;   // then the ring is made in the foreground
inline step decide(bool on, bool have_job, bool ready, bool fits, unsigned starts)
{
    if (have_job) return !ready ? step::wait : fits ? step::adopt : starts < MAX_STARTS ? step::replace : step::foreground;
    return on && starts < MAX_STARTS ? step::start : step::foreground;
}
} // namespace ringjob
} // namespace mgpu
