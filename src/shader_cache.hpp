// shader_cache.hpp - SHC (LR220): compiled shaders kept in <add-on folder>\mgpu\shadercache, so a launch
// after the first loads them instead of compiling them again (the motion estimator alone takes ~6 s).
// Off unless ShaderCache=1. For background threads only: it reads and writes files.
#pragma once
#include "d3dc.hpp"

namespace mgpu
{
namespace shcache
{
struct counts { unsigned loaded = 0, compiled = 0, stored = 0, refused = 0; };

// Same as D3DCompile (fn), but looks in the cache first and stores what it had to compile. extra: whatever
// `inc` can serve, hashed by the caller (0 with no include handler).
// Fallback: a file that is missing, damaged, cut short or unreadable is ignored and the shader is compiled as
// without the cache, then stored again. fresh = true skips the file and replaces it: for a caller whose driver
// refused the shader that came from the cache.
HRESULT compile(pfn_d3dcompile_t fn, const char *src, size_t src_n, const char *name, const D3D_SHADER_MACRO *defs,
                ID3DInclude *inc, unsigned long long extra, const char *entry, const char *target, UINT flags,
                ID3DBlob **code, ID3DBlob **err, counts &c, bool fresh = false);
bool on();
} // namespace shcache
} // namespace mgpu
