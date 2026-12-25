// SHC (LR220): the cache's key and file format. A damaged, cut, foreign or swapped file must read as "not there".
#include "shader_cache_format.hpp"
#include <cstdio>
#include <string>
using namespace mgpu::shcache;
static int bad = 0, good = 0;
#define CHECK(x) do { if (x) ++good; else { ++bad; std::printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

static std::vector<unsigned char> shader(std::uint32_t n)
{
    std::vector<unsigned char> s(n);
    for (std::uint32_t i = 0; i < n; ++i) s[i] = (unsigned char)(i * 31u);
    std::memcpy(s.data(), "DXBC", 4);
    std::memcpy(s.data() + 24, &n, 4);
    return s;
}
static key K(const char *src, const char *def, const char *val, const char *entry, unsigned flags, unsigned long long extra)
{
    hasher h; h.num(7); h.num(extra); h.num(flags); h.text(entry); h.text("cs_5_1"); h.bytes(src, std::strlen(src)); h.text(def); h.text(val);
    return h.done();
}
int main()
{
    const key k = K("float4 x;", "KERNEL", "1", "main", 0, 0);
    CHECK(k == K("float4 x;", "KERNEL", "1", "main", 0, 0));
    CHECK(!(k == K("float4 y;", "KERNEL", "1", "main", 0, 0)));
    CHECK(!(k == K("float4 x;", "KERNEL", "2", "main", 0, 0)));
    CHECK(!(k == K("float4 x;", "KERNEL1", "", "main", 0, 0)));     // text moved between fields
    CHECK(!(k == K("float4 x;", "KERNEL", "1", "mainx", 0, 0)));
    CHECK(!(k == K("float4 x;", "KERNEL", "1", "main", 1, 0)));
    CHECK(!(k == K("float4 x;", "KERNEL", "1", "main", 0, 9)));      // an included file changed
    { hasher a, b; a.text(nullptr); b.text(""); CHECK(!(a.done() == b.done())); }
    char nm[NAME_LEN + 1]; file_name(k, nm);
    CHECK(std::strlen(nm) == NAME_LEN && std::string(nm).substr(32) == ".dxbc");
    CHECK(std::string(nm).find_first_not_of("0123456789abcdef") == 32);

    const std::vector<unsigned char> s = shader(5000);
    std::vector<unsigned char> f = encode(k, s.data(), s.size());
    std::size_t off = 0, n = 0;
    CHECK(f.size() == s.size() + 40 && decode(k, f.data(), f.size(), &off, &n) && n == s.size() && std::memcmp(f.data() + off, s.data(), n) == 0);
    CHECK(!decode(K("other", "KERNEL", "1", "main", 0, 0), f.data(), f.size(), &off, &n));   // renamed / foreign
    unsigned caught = 0;
    for (std::size_t i = 0; i < f.size(); ++i) { f[i] ^= 0x10; if (!decode(k, f.data(), f.size(), &off, &n)) ++caught; f[i] ^= 0x10; }
    CHECK(caught == f.size());                                                              // any one byte damaged
    caught = 0;
    for (std::size_t i = 0; i < f.size(); ++i) if (!decode(k, f.data(), i, &off, &n)) ++caught;
    CHECK(caught == f.size());                                                              // cut short anywhere
    { auto g = f; g.push_back(0); CHECK(!decode(k, g.data(), g.size(), &off, &n)); }
    { std::vector<unsigned char> z(5040, 0); CHECK(!decode(k, z.data(), z.size(), &off, &n)); }   // zeros after a power cut
    CHECK(!decode(k, nullptr, 0, &off, &n));
    { auto x = s; x[0] = 'X'; CHECK(encode(k, x.data(), x.size()).empty()); }
    CHECK(encode(k, s.data(), 100).empty());                                                // size does not match the container
    std::printf("shader_cache_test: %d passed, %d failed\n", good, bad);
    return bad != 0;
}
