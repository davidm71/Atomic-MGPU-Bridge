#pragma once
#include <cstdint>
#include <limits>
namespace mgpu { namespace ringlab {
// Alignment is relative to the heap base, not a promise of physical placement.
inline bool align_up(uint64_t n, uint64_t a, uint64_t &out) {
    if (!a || (a & (a-1)) || n > UINT64_MAX-(a-1)) return false;
    out = (n+a-1)&~(a-1); return true;
}
inline bool layout(uint64_t payload, uint64_t alignment, unsigned slots,
                   uint64_t &stride, uint64_t &heap) {
    return payload && slots && alignment >= 512 && align_up(payload,alignment,stride)
        && stride <= UINT64_MAX/slots && align_up(stride*slots,65536,heap);
}
inline bool valid_kb(int kb) {
    return kb==0 || kb==64 || kb==256 || kb==1024 || kb==2048 || kb==4096;
}
inline double signed_ms(uint64_t a, uint64_t b, uint64_t freq) {
    if (!freq) return 0.0;
    return b>=a ? double(b-a)*1000.0/double(freq) : -double(a-b)*1000.0/double(freq);
}
inline double milliseconds(uint64_t begin, uint64_t end, uint64_t freq) {
    return freq && end>=begin ? double(end-begin)*1000.0/double(freq) : -1.0;
}
// Estimate submit-to-first-GPU-mark from a calibrated pair of clocks.
// Reject implausible estimates rather than reporting a negative or larger-than-wall queue delay.
inline double start_delay(uint64_t gpu_cal, uint64_t cpu_cal, uint64_t gpu_begin,
                          uint64_t cpu_submit, uint64_t gpu_freq, uint64_t cpu_freq,
                          double wall_ms, double gpu_ms) {
    if (!gpu_freq || !cpu_freq || wall_ms < 0 || gpu_ms < 0) return -1;
    const double estimate = signed_ms(gpu_cal,gpu_begin,gpu_freq) - signed_ms(cpu_cal,cpu_submit,cpu_freq);
    if (estimate < -0.1 || estimate + gpu_ms > wall_ms + 0.1) return -1;
    return estimate < 0 ? 0 : estimate;
}
}}
