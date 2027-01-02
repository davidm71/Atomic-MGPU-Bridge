#pragma once
#include "mgpu_ini_parser.hpp"
#include <cstring>
// LR271: one key of mgpu.ini set to a new value, without touching anything else. Taken out of ini_write_text unchanged, so the
// result can be tested - and measured BEFORE it is written: a file over MAX_BYTES is ignored whole by the add-on.
namespace mgpu::config
{
constexpr bool fits(unsigned long long bytes) { return bytes <= MAX_BYTES; }

inline bool same_nocase(const char *a, const char *b, std::size_t n)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        const char x = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] + 32) : a[i], y = b[i] >= 'A' && b[i] <= 'Z' ? (char)(b[i] + 32) : b[i];
        if (x != y) return false;
    }
    return true;
}
// line_new: "Key=value". Returns the length of the new text in out, 0 if out (cap bytes) is too small.
inline std::size_t set_key(const char *buf, std::size_t len, char *out, std::size_t cap, const char *key, const char *line_new, bool &replaced)
{
    const std::size_t klen = std::strlen(key), nl = std::strlen(line_new);
    std::size_t oi = 0, i = 0;
    replaced = false;
    while (i <= len)
    {
        std::size_t e = i;
        while (e < len && buf[e] != '\n') ++e;
        // [i, e) is the line without its newline; e is '\n' or end.
        std::size_t p = i;
        while (p < e && (buf[p] == ' ' || buf[p] == '\t')) ++p;
        bool is_key = false;
        // Rule 1: a comment is never a key, whatever it contains.
        if (p < e && buf[p] != ';' && buf[p] != '#' && e - p > klen && same_nocase(buf + p, key, klen))
        {
            std::size_t q = p + klen;
            while (q < e && (buf[q] == ' ' || buf[q] == '\t')) ++q;
            is_key = q < e && buf[q] == '=';
        }
        if (is_key && !replaced)
        {
            if (oi + nl + 2 >= cap) return 0;
            std::memcpy(out + oi, line_new, nl); oi += nl;
            replaced = true;
        }
        else if (!is_key)
        {
            if (oi + (e - i) + 2 >= cap) return 0;
            std::memcpy(out + oi, buf + i, e - i); oi += e - i;
        }
        // is_key && replaced -> a duplicate of the key later in the file. Dropped on purpose: two lines for one key is
        // exactly the trap where the file says one thing and the run does another.
        if (e < len) { out[oi++] = '\n'; i = e + 1; }
        else break;
    }
    if (!replaced)
    {
        if (oi + nl + 3 >= cap) return 0;
        if (oi > 0 && out[oi - 1] != '\n') out[oi++] = '\n';
        std::memcpy(out + oi, line_new, nl); oi += nl;
        out[oi++] = '\n';
    }
    out[oi] = '\0';
    return oi;
}
}   // namespace mgpu::config
