// shader_cache.cpp - SHC (LR220). See shader_cache.hpp.
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string>
#include <vector>
#include "shader_cache.hpp"
#include "shader_cache_format.hpp"
#include "gpu1_context.hpp"
#include "diag.hpp"

namespace mgpu
{
namespace shcache
{
namespace
{
typedef HRESULT (WINAPI *pfn_createblob)(SIZE_T, ID3DBlob **);

// <add-on folder>\mgpu\shadercache\ , made on first use; empty = no usable folder.
const std::wstring &folder()
{
    static std::once_flag once;
    static std::wstring d;
    std::call_once(once, [] {
        HMODULE m = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&folder), &m)) return;
        wchar_t p[MAX_PATH * 2] = {};
        const DWORD n = GetModuleFileNameW(m, p, MAX_PATH * 2);
        if (n == 0 || n >= MAX_PATH * 2) return;
        wchar_t *s = wcsrchr(p, L'\\');
        if (s == nullptr) return;
        s[1] = L'\0';
        std::wstring t = std::wstring(p) + L"mgpu";
        CreateDirectoryW(t.c_str(), nullptr);
        t += L"\\shadercache";
        CreateDirectoryW(t.c_str(), nullptr);
        const DWORD a = GetFileAttributesW(t.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) == 0)
        {
            mgpu::diag::warn("[MGPU][SHC] ShaderCache=1, but the folder mgpu\\shadercache cannot be made here - shaders are "
                             "compiled at every launch, as without the cache.");
            return;
        }
        d = t + L"\\";
    });
    return d;
}

// The compiler's own identity: a Windows update that replaces d3dcompiler_47.dll starts fresh files.
unsigned long long compiler_id()
{
    static std::once_flag once;
    static unsigned long long id = 0;
    std::call_once(once, [] {
        HMODULE m = sys_d3dcompiler_module();
        wchar_t p[MAX_PATH * 2] = {};
        if (m == nullptr || GetModuleFileNameW(m, p, MAX_PATH * 2) == 0) return;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (!GetFileAttributesExW(p, GetFileExInfoStandard, &a)) return;
        hasher h;
        h.num(((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow);
        h.num(((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime);
        id = h.done().a | 1ull;
    });
    return id;
}

bool read_file(const std::wstring &path, std::vector<unsigned char> &out)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart <= (LONGLONG)(MAX_SHADER + sizeof(header));
    if (ok)
    {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ok = ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    }
    CloseHandle(f);
    return ok;
}

// Written beside its final name and moved over it, so a game killed half-way never leaves half a file there.
bool write_file(const std::wstring &path, const std::vector<unsigned char> &d)
{
    wchar_t t[64];
    _snwprintf_s(t, 64, _TRUNCATE, L".%lu-%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    const std::wstring tmp = path + t;
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(f, d.data(), (DWORD)d.size(), &put, nullptr) && put == d.size();
    CloseHandle(f);
    ok = ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

// Files of older builds are never asked for again: once per launch that stores something, those not written
// in the last 90 days go. One that was still in use is compiled and stored again, once.
void tidy_once(const std::wstring &dir)
{
    static std::atomic<bool> done{ false };
    if (done.exchange(true)) return;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG n = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
    const ULONGLONG age = 90ull * 24 * 3600 * 10000000ull;
    for (const wchar_t *pat : { L"*.dxbc", L"*.tmp" })
    {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((dir + pat).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do
        {
            const ULONGLONG w = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && w < n && n - w > age)
                DeleteFileW((dir + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}
} // namespace

bool on()
{
    static const bool v = mgpu::gpu1::ui_ini_read("ShaderCache", 1) == 1;
    return v;
}

static HRESULT compile_in(pfn_d3dcompile_t fn, const char *src, size_t src_n, const char *name, const D3D_SHADER_MACRO *defs,
                ID3DInclude *inc, unsigned long long extra, const char *entry, const char *target, UINT flags,
                ID3DBlob **code, ID3DBlob **err, counts &c, bool fresh)
{
    const unsigned long long cid = on() ? compiler_id() : 0ull;
    std::wstring path;
    key k;
    if (cid != 0ull && !folder().empty() && (inc == nullptr || extra != 0ull))
    {
        hasher h;
        h.num(cid); h.num(extra); h.num(flags);
        h.text(entry); h.text(target);
        h.bytes(src, src_n);
        for (const D3D_SHADER_MACRO *d = defs; d != nullptr && d->Name != nullptr; ++d) { h.text(d->Name); h.text(d->Definition); }
        k = h.done();
        char nm[NAME_LEN + 1];
        file_name(k, nm);
        path = folder();
        for (const char *p = nm; *p != 0; ++p) path += (wchar_t)*p;

        std::vector<unsigned char> f;
        size_t off = 0, n = 0;
        static const pfn_createblob mk = (pfn_createblob)(void *)GetProcAddress(sys_d3dcompiler_module(), "D3DCreateBlob");
        if (!fresh && mk != nullptr && read_file(path, f) && decode(k, f.data(), f.size(), &off, &n))
        {
            ID3DBlob *b = nullptr;
            if (SUCCEEDED(mk(n, &b)) && b != nullptr)
            {
                std::memcpy(b->GetBufferPointer(), f.data() + off, n);
                *code = b;
                if (err != nullptr) *err = nullptr;
                ++c.loaded;
                return S_OK;
            }
        }
    }
    const HRESULT hr = fn(src, src_n, name, defs, inc, entry, target, flags, 0, code, err);
    if (SUCCEEDED(hr) && *code != nullptr)
    {
        ++c.compiled;
        if (!path.empty())
        {
            const std::vector<unsigned char> f = encode(k, (*code)->GetBufferPointer(), (*code)->GetBufferSize());
            if (!f.empty() && write_file(path, f)) { ++c.stored; tidy_once(folder()); }
        }
    }
    return hr;
}

HRESULT compile(pfn_d3dcompile_t fn, const char *src, size_t src_n, const char *name, const D3D_SHADER_MACRO *defs,
                ID3DInclude *inc, unsigned long long extra, const char *entry, const char *target, UINT flags,
                ID3DBlob **code, ID3DBlob **err, counts &c, bool fresh)
{
    // The cache may only ever save time: if its own code fails (out of memory), the shader is still made.
    try { return compile_in(fn, src, src_n, name, defs, inc, extra, entry, target, flags, code, err, c, fresh); }
    catch (...)
    {
        if (*code != nullptr) return S_OK;   // compiled already; only storing it failed
        return fn(src, src_n, name, defs, inc, entry, target, flags, 0, code, err);
    }
}
} // namespace shcache
} // namespace mgpu
