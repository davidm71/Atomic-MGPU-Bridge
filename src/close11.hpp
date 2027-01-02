#pragma once
// NX1/NX2 (LR272, LR274): the close of a D3D11 game that made its own DLSS. Pure rules; tests/close11_test.cpp.
namespace mgpu::close11
{
// Does this CreateFeature on D3D11 count as "the game has its own DLSS"? The scene's upscaler (or Ray Reconstruction) with a
// handle; not frame generation or another NGX feature, and not a create that failed.
inline bool counts(bool succeeded, bool has_handle, bool scene_feature) { return succeeded && has_handle && scene_feature; }

// Why DLSS 5's objects are kept: the two reasons are told apart in the log.
inline const char *why(bool game_dlss11, bool unproven)
{
    return game_dlss11 && unproven ? "the game had its own DirectX 11 DLSS, and the neural card was not seen to finish"
         : game_dlss11             ? "the game had its own DirectX 11 DLSS, and NVIDIA's file faults when they are released after it"
         : unproven                ? "the neural card was not seen to finish"
                                   : "-";
}
}   // namespace mgpu::close11
