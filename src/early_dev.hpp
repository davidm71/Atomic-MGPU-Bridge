// ED1 (LR183): make the neural card's D3D12 device BEFORE the game's.
//
// Why: on some rigs NVIDIA's D3D12 interop (NvAPI_D3D12_IsFatbinPTXSupported)
// is "supported" only on the first D3D12 device the process makes, and DLSS-NR
// CreateFeature on a later device fails with FAIL_PlatformError on every try
// (field report 2026-12-12: RTX 5080 + RTX 4090, 621.47). Other rigs (the
// reference RTX 5060 Ti + RTX 3080 Ti) are not affected at all.
//
// EarlyNeuralDevice= in mgpu.ini:
//   auto (default) nothing changes until a run's NR start-up fails that way;
//                  EarlyNeuralLearned=1 and the card are then written to mgpu.ini and the
//                  NEXT launch of this game makes its device first.
//   1              always make it first (the card comes from
//                  EarlyNeuralAdapter=, filled in after one run if empty).
//   0              never.
// Making it first is the risk: the GAME's device then comes second, and on an
// affected rig that is where the interop would be lost instead. That is why
// it is not on for everyone.
#pragma once

#include <windows.h>

struct ID3D12Device;

namespace mgpu::early_dev
{
    // AddonInit (ReShade calls it after LoadLibrary returns, outside the
    // loader lock, and usually from inside the game's first D3D12CreateDevice).
    void at_addon_init(HMODULE self, HMODULE reshade_module);

    // True while at_addon_init is making its device: init_device events for
    // it must not be taken for the game's device.
    bool creating_now();

    // T3, just before it makes the neural device (every bridge start,
    // including a restart after a driver reset): releases a removed early
    // device and clears what was cached for the previous bridge device.
    void before_t3_create();

    // T3, right after the neural device exists. selected_adapter is T2's
    // IDXGIAdapter1 (the card actually chosen this run).
    void on_t3_device(ID3D12Device *dev, void *selected_adapter);

    // The game's D3D12 device (its swapchain's), once per run: the interop
    // answer on the game's side, so a rig where ED1 hurts the game shows it.
    void on_game_device(ID3D12Device *dev);

    // DLSS-NR CreateFeature on the neural card returned `result`.
    void on_nr_create(unsigned result, ID3D12Device *ndev);
}
