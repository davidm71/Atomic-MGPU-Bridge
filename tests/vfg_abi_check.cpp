// LR139 (VF3): checks src/vfg_abi.hpp against NVIDIA's own headers, at compile time.
//
// NOT part of the normal build: NVIDIA's headers are not in this repository.
// Build it for 64-bit Windows (MSVC, or MinGW-w64 with -fsyntax-only) with
//   -I<CUDA 12.x include>  (cuda.h)
//   -I<VFX SDK 1.3 nvvfx\include>  (nvVideoEffects.h, nvCVImage.h, nvCVStatus.h)
// and, for the VFG parameter names, -DMGPU_VFG_FEATURE_HEADER with
//   -I<features\nvvfxvideoframegeneration\include>.
// Checked for LR139 against CUDA 12.9 (nvidia-cuda-runtime-cu12 12.9.79) and the
// VFX SDK 1.3 headers.
#include <cstdio>
#include <tuple>
#include <type_traits>

#include <cuda.h>
#include "nvVideoEffects.h"
#include "nvCVImage.h"
#ifdef MGPU_VFG_FEATURE_HEADER
#include "nvVFXVideoFrameGeneration.h"
#endif

#include "vfg_abi.hpp"

namespace abi = mgpu::vfg::abi;

// ---- function signatures: same arity, return and parameters of the same kind and size ----
template <class T> struct sig;
template <class R, class... A> struct sig<R (*)(A...)>
{
    using ret = R;
    using args = std::tuple<A...>;
    static constexpr std::size_t n = sizeof...(A);
};
template <class T> constexpr int kind()
{
    return std::is_pointer<T>::value ? 1 : (std::is_enum<T>::value || std::is_integral<T>::value) ? 2 : std::is_void<T>::value ? 3 : 0;
}
template <class A, class B> constexpr bool same_kind()
{
    return kind<A>() == kind<B>() && (std::is_void<A>::value || sizeof(typename std::conditional<std::is_void<A>::value, char, A>::type) ==
                                                                    sizeof(typename std::conditional<std::is_void<B>::value, char, B>::type)) &&
           (std::is_signed<A>::value == std::is_signed<B>::value || std::is_pointer<A>::value || std::is_enum<A>::value ||
            std::is_enum<B>::value);
}
template <class A, class B, std::size_t... I> constexpr bool args_ok(std::index_sequence<I...>)
{
    return (true && ... && same_kind<typename std::tuple_element<I, typename sig<A>::args>::type,
                                     typename std::tuple_element<I, typename sig<B>::args>::type>());
}
template <class Ours, class Theirs> constexpr bool compatible()
{
    return sig<Ours>::n == sig<Theirs>::n && same_kind<typename sig<Ours>::ret, typename sig<Theirs>::ret>() &&
           args_ok<Ours, Theirs>(std::make_index_sequence<sig<Ours>::n>{});
}
#define SAME_SIG(ours, theirs) static_assert(compatible<abi::ours, decltype(&::theirs)>(), #theirs " signature")

// ---- CUDA ----
static_assert(sizeof(abi::cu_ext_mem_handle_desc) == sizeof(CUDA_EXTERNAL_MEMORY_HANDLE_DESC), "handle desc size");
static_assert(offsetof(abi::cu_ext_mem_handle_desc, type) == offsetof(CUDA_EXTERNAL_MEMORY_HANDLE_DESC, type), "type");
static_assert(offsetof(abi::cu_ext_mem_handle_desc, handle) == offsetof(CUDA_EXTERNAL_MEMORY_HANDLE_DESC, handle), "handle");
static_assert(offsetof(abi::cu_ext_mem_handle_desc, size) == offsetof(CUDA_EXTERNAL_MEMORY_HANDLE_DESC, size), "size");
static_assert(offsetof(abi::cu_ext_mem_handle_desc, flags) == offsetof(CUDA_EXTERNAL_MEMORY_HANDLE_DESC, flags), "flags");
static_assert(sizeof(abi::cu_ext_mem_buffer_desc) == sizeof(CUDA_EXTERNAL_MEMORY_BUFFER_DESC), "buffer desc size");
static_assert(offsetof(abi::cu_ext_mem_buffer_desc, offset) == offsetof(CUDA_EXTERNAL_MEMORY_BUFFER_DESC, offset), "offset");
static_assert(offsetof(abi::cu_ext_mem_buffer_desc, size) == offsetof(CUDA_EXTERNAL_MEMORY_BUFFER_DESC, size), "bsize");
static_assert(offsetof(abi::cu_ext_mem_buffer_desc, flags) == offsetof(CUDA_EXTERNAL_MEMORY_BUFFER_DESC, flags), "bflags");
static_assert(sizeof(abi::CUdeviceptr) == sizeof(CUdeviceptr_v2), "CUdeviceptr");
static_assert(abi::R_SUCCESS == (int)CUDA_SUCCESS && abi::R_NOT_READY == (int)CUDA_ERROR_NOT_READY, "CUresult values");
static_assert(abi::EXT_MEM_D3D12_RESOURCE == (int)CU_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE, "D3D12_RESOURCE");
static_assert(abi::EXT_MEM_DEDICATED == CUDA_EXTERNAL_MEMORY_DEDICATED, "DEDICATED");
static_assert(abi::ATTR_CC_MAJOR == (int)CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, "CC major");
static_assert(abi::ATTR_CC_MINOR == (int)CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, "CC minor");
SAME_SIG(fn_cuInit, cuInit);
SAME_SIG(fn_cuDeviceGetCount, cuDeviceGetCount);
SAME_SIG(fn_cuDeviceGet, cuDeviceGet);
SAME_SIG(fn_cuDeviceGetLuid, cuDeviceGetLuid);
SAME_SIG(fn_cuDeviceGetAttribute, cuDeviceGetAttribute);
SAME_SIG(fn_cuDeviceGetName, cuDeviceGetName);
SAME_SIG(fn_cuDevicePrimaryCtxRetain, cuDevicePrimaryCtxRetain);
SAME_SIG(fn_cuCtxSetCurrent, cuCtxSetCurrent);
SAME_SIG(fn_cuCtxGetCurrent, cuCtxGetCurrent);
SAME_SIG(fn_cuImportExternalMemory, cuImportExternalMemory);
SAME_SIG(fn_cuExternalMemoryGetMappedBuffer, cuExternalMemoryGetMappedBuffer);
SAME_SIG(fn_cuDestroyExternalMemory, cuDestroyExternalMemory);
SAME_SIG(fn_cuMemAlloc, cuMemAlloc_v2);
SAME_SIG(fn_cuMemFree, cuMemFree_v2);
SAME_SIG(fn_cuMemcpyDtoDAsync, cuMemcpyDtoDAsync_v2);
SAME_SIG(fn_cuStreamQuery, cuStreamQuery);

// ---- VFX SDK ----
static_assert(sizeof(abi::cv_image) == sizeof(NvCVImage), "NvCVImage size");
static_assert(offsetof(abi::cv_image, width) == offsetof(NvCVImage, width), "width");
static_assert(offsetof(abi::cv_image, pitch) == offsetof(NvCVImage, pitch), "pitch");
static_assert(offsetof(abi::cv_image, pixelFormat) == offsetof(NvCVImage, pixelFormat), "pixelFormat");
static_assert(offsetof(abi::cv_image, componentType) == offsetof(NvCVImage, componentType), "componentType");
static_assert(offsetof(abi::cv_image, pixelBytes) == offsetof(NvCVImage, pixelBytes), "pixelBytes");
static_assert(offsetof(abi::cv_image, gpuMem) == offsetof(NvCVImage, gpuMem), "gpuMem");
static_assert(offsetof(abi::cv_image, pixels) == offsetof(NvCVImage, pixels), "pixels");
static_assert(offsetof(abi::cv_image, deleteProc) == offsetof(NvCVImage, deleteProc), "deleteProc");
static_assert(offsetof(abi::cv_image, bufferBytes) == offsetof(NvCVImage, bufferBytes), "bufferBytes");
static_assert(sizeof(NvCVImage_PixelFormat) == sizeof(int) && sizeof(NvCVImage_ComponentType) == sizeof(int), "enum sizes");
static_assert(abi::PF_RGBA == (int)NVCV_RGBA && abi::PF_BGRA == (int)NVCV_BGRA && abi::PF_RGB10A2 == (int)NVCV_RGB10A2, "formats");
static_assert(abi::CT_U8 == (int)NVCV_U8 && abi::CT_P32 == (int)NVCV_P32, "component types");
static_assert(abi::LAYOUT_CHUNKY == (unsigned)NVCV_CHUNKY && abi::MEM_CUDA == (unsigned)NVCV_CUDA, "layout / memory");
SAME_SIG(fn_NvVFX_GetVersion, NvVFX_GetVersion);
SAME_SIG(fn_NvVFX_CreateEffect, NvVFX_CreateEffect);
SAME_SIG(fn_NvVFX_DestroyEffect, NvVFX_DestroyEffect);
SAME_SIG(fn_NvVFX_SetU32, NvVFX_SetU32);
SAME_SIG(fn_NvVFX_SetS32, NvVFX_SetS32);
SAME_SIG(fn_NvVFX_SetCudaStream, NvVFX_SetCudaStream);
SAME_SIG(fn_NvVFX_SetImage, NvVFX_SetImage);
SAME_SIG(fn_NvVFX_Load, NvVFX_Load);
SAME_SIG(fn_NvVFX_Run, NvVFX_Run);
SAME_SIG(fn_NvVFX_CudaStreamCreate, NvVFX_CudaStreamCreate);
SAME_SIG(fn_NvVFX_CudaStreamDestroy, NvVFX_CudaStreamDestroy);
SAME_SIG(fn_NvCVImage_Init, NvCVImage_Init);
SAME_SIG(fn_NvCV_GetErrorStringFromCode, NvCV_GetErrorStringFromCode);

// ---- parameter names, compared at compile time ----
constexpr bool streq(const char *a, const char *b) { return *a == *b && (*a == '\0' || streq(a + 1, b + 1)); }
#define SAME_STR(ours, theirs) static_assert(streq(abi::ours, theirs), #theirs " name")
SAME_STR(P_INPUT_IMAGE_0, NVVFX_INPUT_IMAGE_0);
SAME_STR(P_INPUT_IMAGE_1, NVVFX_INPUT_IMAGE_1);
SAME_STR(P_OUTPUT_IMAGE_0, NVVFX_OUTPUT_IMAGE_0);
SAME_STR(P_CUDA_STREAM, NVVFX_CUDA_STREAM);
SAME_STR(P_INPUT_WIDTH, NVVFX_INPUT_WIDTH);
SAME_STR(P_INPUT_HEIGHT, NVVFX_INPUT_HEIGHT);
SAME_STR(P_GPU, NVVFX_GPU);
SAME_STR(P_MODE, NVVFX_MODE);
#ifdef MGPU_VFG_FEATURE_HEADER
SAME_STR(FX_VIDEO_FRAME_GENERATION, NVVFX_FX_VIDEO_FRAME_GENERATION);
SAME_STR(P_FRAME_MULTIPLIER, NVVFXVIDEOFRAMEGENERATION_FRAME_MULTIPLIER);
SAME_STR(P_FRAME_INDEX, NVVFXVIDEOFRAMEGENERATION_FRAME_INDEX);
SAME_STR(P_SHOT_CHANGE, NVVFXVIDEOFRAMEGENERATION_SHOT_CHANGE);
SAME_STR(P_AUTO_SHOT_CHANGE, NVVFXVIDEOFRAMEGENERATION_AUTOMATIC_SHOT_CHANGE_DETECTION_ENABLED);
SAME_STR(P_MODE, NVVFXVIDEOFRAMEGENERATION_MODE);
#endif

// Everything above is checked while compiling; building this file is the test.
int main()
{
    std::printf("vfg_abi_check: all declarations match\n");
    return 0;
}
