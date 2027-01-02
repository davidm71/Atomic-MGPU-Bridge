// LR271: one key set in mgpu.ini; the result is never over the limit without the caller knowing.
#include "ini_edit.hpp"
#include <cstdio>
#include <string>
#include <vector>
using namespace mgpu::config;
static int bad = 0, n = 0;
static void ok(bool c, const char *w) { ++n; if (!c) { ++bad; std::printf("FAILED: %s\n", w); } }
static std::string set(const std::string &in, const char *key, const char *line, bool &rep, std::size_t cap = MAX_BYTES + 257)
{ std::vector<char> o(cap); const std::size_t k = set_key(in.data(), in.size(), o.data(), cap, key, line, rep); return std::string(o.data(), k); }
int main()
{
    bool r = false;
    ok(set("[MGPU]\nA=1\nB=2\n", "A", "A=5", r) == "[MGPU]\nA=5\nB=2\n" && r, "replaced in place");
    ok(set("; A=9\n a = 1\nA=2\nAB=3", "A", "A=5", r) == "; A=9\nA=5\n\nAB=3", "comment and longer names kept");
    ok(set("; A=9\n", "A", "A=5", r) == "; A=9\nA=5\n" && !r, "a comment is not the key: appended");
    ok(set("B=1", "A", "A=5", r) == "B=1\nA=5\n" && !r, "appended after a last line without an end");
    ok(set("", "A", "A=5", r) == "A=5\n", "empty file");
    // the review's case: 65535 bytes, QueueTrim=1 added -> 65547
    std::string full = "[MGPU]\n"; while (full.size() < MAX_BYTES - 1) full += ';'; full += '\n';
    ok(full.size() == MAX_BYTES && fits(full.size()), "exactly at the limit is fine");
    const std::string grown = set(full, "QueueTrim", "QueueTrim=1", r);
    ok(grown.size() == 65547 && !fits(grown.size()), "one key more does not fit");
    std::string edge = full.substr(0, MAX_BYTES - 13) + "\n"; const std::string e2 = set(edge, "QueueTrim", "QueueTrim=1", r);
    ok(e2.size() == MAX_BYTES && !fits(e2.size() + 1) && fits(e2.size()), "the last key that does");
    std::string with = "QueueTrim=100000\n" + full.substr(0, MAX_BYTES - 18) + "\n"; ok(with.size() <= MAX_BYTES && fits(set(with, "QueueTrim", "QueueTrim=1", r).size()) && r, "a full file can still be made smaller");
    ok(set(full, "K", "K=1", r, 100).empty(), "a buffer that is too small: nothing");
    std::printf("ini_edit_test: %d checks, %d failed\n", n, bad); return bad != 0;
}
