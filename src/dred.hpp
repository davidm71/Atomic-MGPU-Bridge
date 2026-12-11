// ---------------------------------------------------------------------------
// dred.hpp - GC1 (LR175): the crash recorder for the neural card.
//
// GpuCrashInfo=1 (mgpu.ini, off by default) turns on Direct3D 12's Device
// Removed Extended Data (DRED) before the add-on makes its device on the second
// card. After a driver reset (TDR) the log then names the GPU work that was
// running (auto-breadcrumbs: which command list, which operation had not
// finished) and the address the GPU faulted on, with the allocations found at
// that address - including ones already FREED, which is what a use-after-free
// looks like (user report 2026-12-11: "Graphics SM Warp Exception ... MMU
// Fault" on the RTX 5060 Ti).
//
// DRED settings are process-wide and apply to devices created AFTER they are
// set, so the game's own devices made later are covered too; that costs a
// little GPU time, which is why it is off unless asked for.
// ---------------------------------------------------------------------------
#pragma once

struct ID3D12Device;
struct ID3D12Object;

namespace mgpu { namespace dred {

// Before D3D12CreateDevice: turns DRED on when GpuCrashInfo=1. Once per process.
void enable_if_asked(bool asked);
// True when enable_if_asked turned it on.
bool on();
// Names an object so the breadcrumbs can say which list was running. A no-op
// unless DRED is on.
void name(ID3D12Object *obj, const wchar_t *label);
// After the device was removed: writes the breadcrumbs and the page fault to
// the log as [MGPU][GC1] lines. Once per process; a no-op unless DRED is on.
void report(ID3D12Device *dev, const char *who);

}} // namespace mgpu::dred
