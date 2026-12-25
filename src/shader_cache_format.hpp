// shader_cache_format.hpp - SHC (LR220): the shader disk cache's key and file format, free of Windows and
// D3D so they can be tested anywhere (tests/shader_cache_test.cpp).
//
// The key covers everything that decides the compiled result: the source, every define, the included
// files, the entry point, the target, the flags and the compiler's own version. Change one of them and the
// old file is simply never asked for again. The file carries the key and a checksum of its contents, and
// what comes out must look like a compiled shader (a DXBC container of exactly that size) - anything else
// reads as "not there" and the shader is compiled as if there were no cache.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mgpu
{
namespace shcache
{
struct key { std::uint64_t a = 0, b = 0; bool operator==(const key &o) const { return a == o.a && b == o.b; } };

// Two independent 64-bit hashes over the same fields. Every field is preceded by its length, so moving
// text from one field to the next changes the key.
class hasher
{
    std::uint64_t a_ = 1469598103934665603ull, b_ = 0x9E3779B97F4A7C15ull;
    void byte(unsigned char c)
    {
        a_ = (a_ ^ c) * 1099511628211ull;
        b_ = (b_ + c + 1u) * 0xff51afd7ed558ccdull;
        b_ ^= b_ >> 29;
    }
public:
    void num(std::uint64_t v) { for (int i = 0; i < 8; ++i) byte((unsigned char)(v >> (8 * i))); }
    void bytes(const void *p, std::size_t n)
    {
        num(n);
        const unsigned char *c = (const unsigned char *)p;
        for (std::size_t i = 0; i < n; ++i) byte(c[i]);
    }
    void text(const char *s) { if (s == nullptr) num(~0ull); else bytes(s, std::strlen(s)); }
    key done() const { return key{ a_, b_ }; }
};
inline std::uint64_t checksum(const void *p, std::size_t n) { hasher h; h.bytes(p, n); return h.done().a ^ h.done().b; }

// "0123456789abcdef0123456789abcdef.dxbc"
const std::size_t NAME_LEN = 37;
inline void file_name(const key &k, char (&out)[NAME_LEN + 1])
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i)
    {
        out[i] = hx[(k.a >> (60 - 4 * i)) & 15u];
        out[16 + i] = hx[(k.b >> (60 - 4 * i)) & 15u];
    }
    std::memcpy(out + 32, ".dxbc", 6);
}

struct header
{
    char magic[8];          // "MGPUSHC1"
    std::uint64_t ka, kb;   // the key
    std::uint64_t size;     // bytes that follow
    std::uint64_t sum;      // their checksum
};
static_assert(sizeof(header) == 40, "file layout");
const std::size_t MAX_SHADER = 4u * 1024u * 1024u;

inline bool looks_like_dxbc(const unsigned char *p, std::size_t n)
{
    if (n < 32 || std::memcmp(p, "DXBC", 4) != 0) return false;
    std::uint32_t total = 0;
    std::memcpy(&total, p + 24, 4);   // the container's own total size
    return total == n;
}

inline std::vector<unsigned char> encode(const key &k, const void *shader, std::size_t n)
{
    std::vector<unsigned char> f;
    if (n > MAX_SHADER || !looks_like_dxbc((const unsigned char *)shader, n)) return f;
    header h{};
    std::memcpy(h.magic, "MGPUSHC1", 8);
    h.ka = k.a; h.kb = k.b; h.size = n; h.sum = checksum(shader, n);
    f.resize(sizeof h + n);
    std::memcpy(f.data(), &h, sizeof h);
    std::memcpy(f.data() + sizeof h, shader, n);
    return f;
}

// The shader inside a file's bytes, or false. *off / *n point into the file.
inline bool decode(const key &k, const unsigned char *file, std::size_t len, std::size_t *off, std::size_t *n)
{
    header h;
    if (file == nullptr || len < sizeof h) return false;
    std::memcpy(&h, file, sizeof h);
    if (std::memcmp(h.magic, "MGPUSHC1", 8) != 0 || h.ka != k.a || h.kb != k.b) return false;
    if (h.size > MAX_SHADER || h.size != len - sizeof h) return false;
    const unsigned char *p = file + sizeof h;
    if (checksum(p, (std::size_t)h.size) != h.sum || !looks_like_dxbc(p, (std::size_t)h.size)) return false;
    *off = sizeof h; *n = (std::size_t)h.size;
    return true;
}
} // namespace shcache
} // namespace mgpu
