// vfg_abi.hpp - LR139 (VF3): the CUDA driver API and NVIDIA VFX SDK declarations
// VFG uses, written here instead of including NVIDIA's headers.
//
// Verified against (tests/vfg_abi_check.cpp, built when the headers are given):
//   - cuda.h from CUDA 12.9 (nvidia-cuda-runtime-cu12 12.9.79): struct sizes and
//     member offsets, enum values, the entry points' signatures (CUDAAPI is
//     __stdcall on 32-bit Windows only; x64 has one calling convention);
//   - nvVideoEffects.h and nvCVImage.h from the VFX SDK 1.3 (MIT): NvCVImage
//     layout, pixel-format / component-type / layout / memory values, and every
//     NvVFX_ / NvCVImage_ entry point used (NvVFX_API = __cdecl);
//   - the VFG parameter names, against the 1.3 VFG feature header.
// 64-bit Windows only: the bridge is x64, and the layouts below are checked there.
#pragma once
#include <cstddef>

namespace mgpu
{
namespace vfg
{
namespace abi
{
static_assert(sizeof(void *) == 8, "VFG's declarations are for 64-bit builds only");

// ---- CUDA driver API (nvcuda.dll) ----
typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st *CUcontext;
typedef struct CUstream_st *CUstream;
typedef unsigned long long CUdeviceptr;   // CUdeviceptr_v2
typedef struct CUextMemory_st *CUexternalMemory;

constexpr CUresult R_SUCCESS = 0;
constexpr CUresult R_NOT_READY = 600;
constexpr int EXT_MEM_D3D12_RESOURCE = 5;
constexpr unsigned EXT_MEM_DEDICATED = 0x1u;
constexpr int ATTR_CC_MAJOR = 75;
constexpr int ATTR_CC_MINOR = 76;

struct cu_ext_mem_handle_desc   // CUDA_EXTERNAL_MEMORY_HANDLE_DESC_v1
{
    int type;
    union
    {
        int fd;
        struct { void *handle; const void *name; } win32;
        const void *nvSciBufObject;
    } handle;
    unsigned long long size;
    unsigned int flags;
    unsigned int reserved[16];
};
struct cu_ext_mem_buffer_desc   // CUDA_EXTERNAL_MEMORY_BUFFER_DESC_v1
{
    unsigned long long offset;
    unsigned long long size;
    unsigned int flags;
    unsigned int reserved[16];
};
static_assert(sizeof(cu_ext_mem_handle_desc) == 104, "CUDA_EXTERNAL_MEMORY_HANDLE_DESC");
static_assert(offsetof(cu_ext_mem_handle_desc, handle) == 8, "CUDA_EXTERNAL_MEMORY_HANDLE_DESC.handle");
static_assert(offsetof(cu_ext_mem_handle_desc, size) == 24, "CUDA_EXTERNAL_MEMORY_HANDLE_DESC.size");
static_assert(offsetof(cu_ext_mem_handle_desc, flags) == 32, "CUDA_EXTERNAL_MEMORY_HANDLE_DESC.flags");
static_assert(sizeof(cu_ext_mem_buffer_desc) == 88, "CUDA_EXTERNAL_MEMORY_BUFFER_DESC");

// Entry points (exported names in comments where they differ).
typedef CUresult (*fn_cuInit)(unsigned);
typedef CUresult (*fn_cuDeviceGetCount)(int *);
typedef CUresult (*fn_cuDeviceGet)(CUdevice *, int);
typedef CUresult (*fn_cuDeviceGetLuid)(char *, unsigned *, CUdevice);
typedef CUresult (*fn_cuDeviceGetAttribute)(int *, int, CUdevice);
typedef CUresult (*fn_cuDeviceGetName)(char *, int, CUdevice);
typedef CUresult (*fn_cuDevicePrimaryCtxRetain)(CUcontext *, CUdevice);
typedef CUresult (*fn_cuCtxSetCurrent)(CUcontext);
typedef CUresult (*fn_cuCtxGetCurrent)(CUcontext *);   // LR140: to put the caller's context back
typedef CUresult (*fn_cuImportExternalMemory)(CUexternalMemory *, const cu_ext_mem_handle_desc *);
typedef CUresult (*fn_cuExternalMemoryGetMappedBuffer)(CUdeviceptr *, CUexternalMemory, const cu_ext_mem_buffer_desc *);
typedef CUresult (*fn_cuDestroyExternalMemory)(CUexternalMemory);
typedef CUresult (*fn_cuMemAlloc)(CUdeviceptr *, size_t);                          // cuMemAlloc_v2
typedef CUresult (*fn_cuMemFree)(CUdeviceptr);                                     // cuMemFree_v2
typedef CUresult (*fn_cuMemcpyDtoDAsync)(CUdeviceptr, CUdeviceptr, size_t, CUstream);   // cuMemcpyDtoDAsync_v2
typedef CUresult (*fn_cuStreamQuery)(CUstream);

// ---- VFX SDK (NVVideoEffects.dll, NVCVImage.dll) ----
typedef struct NvVFX_Object *NvVFX_Handle;
typedef int NvCV_Status;
constexpr NvCV_Status CV_SUCCESS = 0;

struct cv_image   // NvCVImage (its C++ members are not used: no constructor, no destructor)
{
    unsigned int width;
    unsigned int height;
    int pitch;
    int pixelFormat;       // NvCVImage_PixelFormat
    int componentType;     // NvCVImage_ComponentType
    unsigned char pixelBytes;
    unsigned char componentBytes;
    unsigned char numComponents;
    unsigned char planar;
    unsigned char gpuMem;
    unsigned char colorspace;
    unsigned char reserved[2];
    void *pixels;
    void *deletePtr;
    void (*deleteProc)(void *);
    unsigned long long bufferBytes;
};
static_assert(sizeof(cv_image) == 64, "NvCVImage");
static_assert(offsetof(cv_image, pixels) == 32, "NvCVImage.pixels");
static_assert(offsetof(cv_image, bufferBytes) == 56, "NvCVImage.bufferBytes");

constexpr int PF_RGBA = 6, PF_BGRA = 7, PF_RGB10A2 = 13;   // NvCVImage_PixelFormat
constexpr int CT_U8 = 1, CT_P32 = 11;                         // NvCVImage_ComponentType
constexpr unsigned LAYOUT_CHUNKY = 0u, MEM_CUDA = 1u;

typedef NvCV_Status (*fn_NvVFX_GetVersion)(unsigned *);
typedef NvCV_Status (*fn_NvVFX_CreateEffect)(const char *, NvVFX_Handle *);
typedef void (*fn_NvVFX_DestroyEffect)(NvVFX_Handle);
typedef NvCV_Status (*fn_NvVFX_SetU32)(NvVFX_Handle, const char *, unsigned);
typedef NvCV_Status (*fn_NvVFX_SetS32)(NvVFX_Handle, const char *, int);
typedef NvCV_Status (*fn_NvVFX_SetCudaStream)(NvVFX_Handle, const char *, CUstream);
typedef NvCV_Status (*fn_NvVFX_SetImage)(NvVFX_Handle, const char *, cv_image *);
typedef NvCV_Status (*fn_NvVFX_Load)(NvVFX_Handle);
typedef NvCV_Status (*fn_NvVFX_Run)(NvVFX_Handle, int);
typedef NvCV_Status (*fn_NvVFX_CudaStreamCreate)(CUstream *);
typedef NvCV_Status (*fn_NvVFX_CudaStreamDestroy)(CUstream);
typedef NvCV_Status (*fn_NvCVImage_Init)(cv_image *, unsigned, unsigned, int, void *, int, int, unsigned, unsigned);
typedef const char *(*fn_NvCV_GetErrorStringFromCode)(NvCV_Status);

// Effect and parameter names.
constexpr const char *FX_VIDEO_FRAME_GENERATION = "VideoFrameGeneration";
constexpr const char *P_INPUT_IMAGE_0 = "SrcImage0";
constexpr const char *P_INPUT_IMAGE_1 = "SrcImage1";
constexpr const char *P_OUTPUT_IMAGE_0 = "DstImage0";
constexpr const char *P_CUDA_STREAM = "CudaStream";
constexpr const char *P_INPUT_WIDTH = "InputWidth";
constexpr const char *P_INPUT_HEIGHT = "InputHeight";
constexpr const char *P_GPU = "GPU";
constexpr const char *P_MODE = "Mode";
constexpr const char *P_FRAME_MULTIPLIER = "FrameMultiplier";
constexpr const char *P_FRAME_INDEX = "FrameIndex";
constexpr const char *P_SHOT_CHANGE = "ShotChange";
constexpr const char *P_AUTO_SHOT_CHANGE = "AutomaticShotChangeDetectionEnabled";
}  // namespace abi
}  // namespace vfg
}  // namespace mgpu
