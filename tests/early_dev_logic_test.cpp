// ED1 (LR183): early neural device decisions (portable; builds with g++/clang).
#include "early_dev_logic.hpp"

#include <cstdio>
#include <cstdlib>
#include <cwchar>

using namespace mgpu::early_dev_logic;

static int g_fail = 0;
static void require(bool ok, const char *what)
{
    if (!ok) { std::fprintf(stderr, "early_dev_logic: FAIL %s\n", what); ++g_fail; }
}

static candidate make(unsigned vendor, unsigned dev, unsigned sub, const wchar_t *desc, bool hw = true)
{
    candidate c;
    c.id.vendor = vendor; c.id.device = dev; c.id.subsys = sub; c.id.revision = 0xA1;
    std::wcsncpy(c.id.desc, desc, 127);
    c.nvidia_hw = hw && vendor == 0x10DE;
    return c;
}

int main()
{
    // modes
    require(parse_mode(nullptr) == mode::automatic, "missing key -> auto");
    require(parse_mode(L"") == mode::automatic, "empty -> auto");
    require(parse_mode(L"auto") == mode::automatic, "auto");
    require(parse_mode(L"AUTO ; comment") == mode::automatic, "AUTO with comment");
    require(parse_mode(L"2") == mode::automatic, "2 -> auto");
    require(parse_mode(L"0") == mode::off, "0");
    require(parse_mode(L" Off") == mode::off, "Off");
    require(parse_mode(L"1") == mode::on, "1");
    require(parse_mode(L"on ; x") == mode::on, "on");
    require(parse_mode(L"10") == mode::automatic, "10 is not 1");

    // name matching
    require(name_contains(L"NVIDIA GeForce RTX 5080", L"rtx 5080"), "case-insensitive");
    require(!name_contains(L"NVIDIA GeForce RTX 5080", L"5090"), "no false match");
    require(!name_contains(L"NVIDIA GeForce RTX 5080", L""), "empty needle");

    const candidate rig[] = {
        make(0x10DE, 0x2C02, 0x1111, L"NVIDIA GeForce RTX 5080"),
        make(0x10DE, 0x2684, 0x2222, L"NVIDIA GeForce RTX 4090"),
        make(0x8086, 0x4C8A, 0x3333, L"Intel(R) UHD Graphics 750"),
        make(0x1414, 0x008C, 0x0000, L"Microsoft Basic Render Driver", false),
    };
    int m = -1;
    require(pick(rig, 4, L"RTX 5080", nullptr, &m) == 0 && m == 1, "by name");
    require(pick(rig, 4, L"RTX", nullptr, &m) == -1 && m == 2, "ambiguous name refused");
    require(pick(rig, 4, L"UHD", nullptr, &m) == -1 && m == 0, "non-NVIDIA never picked");
    require(pick(rig, 4, nullptr, &rig[1].id, &m) == 1 && m == 1, "by saved card");
    card_id other = rig[1].id; other.subsys = 0x9999;
    require(pick(rig, 4, nullptr, &other, &m) == -1 && m == 0, "saved card gone");
    require(pick(rig, 4, nullptr, nullptr, &m) == -1 && m == 0, "nothing to go by");
    require(pick(rig, 4, L"RTX 5080", &rig[1].id, &m) == 0, "name wins over saved");

    // twin cards: refuse
    const candidate twins[] = {
        make(0x10DE, 0x2C05, 0x1111, L"NVIDIA GeForce RTX 5060 Ti"),
        make(0x10DE, 0x2C05, 0x1111, L"NVIDIA GeForce RTX 5060 Ti"),
    };
    require(pick(twins, 2, nullptr, &twins[0].id, &m) == -1 && m == 2, "identical twins refused");

    // LR184: NVAPI answers - only a query that ran and said no is "unsupported"
    require(classify(0, 0, true) == interop::supported, "ok + yes");
    require(classify(0, 0, false) == interop::unsupported, "ok + no");
    require(classify(-1, 0, false) == interop::error, "NvAPI_Initialize failed is not 'unsupported'");
    require(classify(-1, -1, false) == interop::error, "NvAPI_Initialize failed, query -1: still error");
    require(classify(0, -1, false) == interop::unsupported, "LR185: NVAPI_ERROR from the query is the measured 'no'");
    require(classify(0, -3, true) == interop::error, "other query error with stale yes");
    require(classify(0, -104, false) == interop::error, "NVAPI_NOT_SUPPORTED (API missing) stays error");

    // verdicts
    require(after_platform_error(interop::error, false) == verdict::unknown, "query failed -> unknown");
    require(after_platform_error(interop::error, true) == verdict::unknown, "query failed, early -> unknown");
    require(after_platform_error(interop::supported, false) == verdict::not_this, "interop fine -> other cause");
    require(after_platform_error(interop::unsupported, false) == verdict::remember, "interop lost -> remember");
    require(after_platform_error(classify(0, -1, false), false) == verdict::remember,
            "LR185: the 5080 + 4090 answer (status -1) switches auto on");
    require(after_platform_error(interop::unsupported, true) == verdict::early_no_help, "already first -> no help");

    // LR184: the environment record is accepted only in the process that wrote it
    env_rec r;
    require(parse_env(L"4242 1f00aa0 0 14e65 R", 4242, r) && r.ptr == 0x1f00aa0ull && r.lo == 0x14e65 && r.path == L'R',
            "own record");
    require(!parse_env(L"4242 1f00aa0 0 14e65 R", 777, r), "inherited by a child process -> refused");
    require(!parse_env(L"1f00aa0 0 14e65 R", 4242, r), "old LR183 record (no pid) -> refused");
    require(!parse_env(L"4242 0 0 14e65 F", 4242, r), "null pointer -> refused");
    require(!parse_env(L"4242 1f00aa0 0 14e65 X", 4242, r), "bad path -> refused");
    require(!parse_env(L"4242 1f00aa0 0 14e65 F junk", 4242, r), "trailing junk -> refused");
    require(!parse_env(L"4242 1f00aa0 0 1ffffffff F", 4242, r), "LUID part too large -> refused");
    require(!parse_env(L"", 4242, r) && !parse_env(nullptr, 4242, r), "empty -> refused");
    require(!parse_env(L"4242 11112222333344445 0 1 F", 4242, r), "pointer too long -> refused");

    if (g_fail == 0) std::printf("early_dev_logic: all checks passed\n");
    return g_fail == 0 ? 0 : 1;
}
