// ED1 (LR183): the decisions behind the early neural device, kept free of
// Windows and D3D types so tests/early_dev_logic_test.cpp can check them on
// any compiler.
//
// Background (field report 2026-12-12, RTX 5080 + RTX 4090, driver 621.47,
// nrcheck by Marcelo Guibout / miterio100): NVIDIA's D3D12 interop
// (NvAPI_D3D12_IsFatbinPTXSupported) answered "supported" only for the FIRST
// D3D12 device made in the process. DLSS-NR CreateFeature on the neural card
// returned FAIL_PlatformError on every try when the game's device came first,
// and succeeded when the neural card's device came first. The reference rig
// (RTX 5060 Ti + RTX 3080 Ti) is not affected. ED1 makes the neural card's
// device first, but only where it is needed (auto) or asked for (1).
#pragma once

#include <cstddef>
#include <cstring>
#include <cwchar>

namespace mgpu::early_dev_logic
{
    // EarlyNeuralDevice= in mgpu.ini.
    enum class mode { off = 0, on = 1, automatic = 2 };

    // "0"/"off"/"no" -> off, "1"/"on"/"yes" -> on, anything else (missing,
    // empty, "auto", "2") -> automatic. Case-insensitive; leading/trailing
    // blanks ignored.
    inline mode parse_mode(const wchar_t *v)
    {
        if (v == nullptr) return mode::automatic;
        while (*v == L' ' || *v == L'\t') ++v;
        wchar_t buf[16] = {};
        std::size_t n = 0;
        while (v[n] != L'\0' && v[n] != L' ' && v[n] != L'\t' && v[n] != L';' && n < 15)
        {
            wchar_t c = v[n];
            if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
            buf[n] = c;
            ++n;
        }
        buf[n] = L'\0';
        if (std::wcscmp(buf, L"0") == 0 || std::wcscmp(buf, L"off") == 0 || std::wcscmp(buf, L"no") == 0)
            return mode::off;
        if (std::wcscmp(buf, L"1") == 0 || std::wcscmp(buf, L"on") == 0 || std::wcscmp(buf, L"yes") == 0)
            return mode::on;
        return mode::automatic;
    }

    inline const char *mode_name(mode m)
    {
        return m == mode::off ? "0 (off)" : m == mode::on ? "1 (always)" : "auto";
    }

    // Who the neural card is, as it can be recognised in a later run. LUIDs
    // change across boots, so the card is remembered by its PCI identity and
    // name instead.
    struct card_id
    {
        unsigned vendor = 0, device = 0, subsys = 0, revision = 0;
        wchar_t desc[128] = {};
    };

    inline bool same_card(const card_id &a, const card_id &b)
    {
        return a.vendor == b.vendor && a.device == b.device && a.subsys == b.subsys &&
               a.revision == b.revision && std::wcscmp(a.desc, b.desc) == 0;
    }

    // Case-insensitive "needle occurs in hay".
    inline bool name_contains(const wchar_t *hay, const wchar_t *needle)
    {
        if (hay == nullptr || needle == nullptr || needle[0] == L'\0') return false;
        const std::size_t n = std::wcslen(needle);
        for (const wchar_t *p = hay; *p != L'\0'; ++p)
        {
            std::size_t i = 0;
            for (; i < n; ++i)
            {
                wchar_t a = p[i], b = needle[i];
                if (a == L'\0') return false;
                if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
                if (b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
                if (a != b) break;
            }
            if (i == n) return true;
        }
        return false;
    }

    // One hardware adapter as enumerated at add-on start.
    struct candidate
    {
        card_id id;
        bool nvidia_hw = false;   // VendorId 0x10DE and not a software adapter
    };

    // Picks the adapter to make the early device on. Refuse rather than
    // guess (the same rule T2 follows): the answer is the index of the ONE
    // matching NVIDIA hardware adapter, or -1 when none or several match.
    //   name  - EarlyNeuralAdapter= from mgpu.ini; used when non-empty
    //   saved - the card remembered from an earlier run; used otherwise
    // *matches receives the number of adapters that matched.
    inline int pick(const candidate *c, std::size_t count, const wchar_t *name,
                    const card_id *saved, int *matches)
    {
        int found = -1, hits = 0;
        const bool by_name = (name != nullptr && name[0] != L'\0');
        if (!by_name && saved == nullptr) { if (matches) *matches = 0; return -1; }
        for (std::size_t i = 0; i < count; ++i)
        {
            if (!c[i].nvidia_hw) continue;
            const bool ok = by_name ? name_contains(c[i].id.desc, name) : same_card(c[i].id, *saved);
            if (ok) { ++hits; found = (int)i; }
        }
        if (matches) *matches = hits;
        return hits == 1 ? found : -1;
    }

    // NVIDIA's interop answer for one device (LR184). NvAPI_Initialize and
    // NvAPI_D3D12_IsFatbinPTXSupported each return an NvAPI_Status (0 = OK).
    // A failure to ask is "error" and must never be read as a verdict on the
    // device order.
    //
    // LR185: NVAPI_ERROR (-1) from the query, with NvAPI_Initialize fine, IS
    // the "no": MEASURED on the RTX 5080 + RTX 4090 PC (nrcheck 2026-12-12
    // and LR184 logs 2026-12-13), the card that lost the interop answers
    // status -1, never status 0 with supported=false. LR184 read -1 as
    // "could not ask", so auto mode would never have switched on there.
    // Every other status stays "error".
    enum class interop { supported, unsupported, error };
    constexpr int kNvapiError = -1;

    inline interop classify(int init_status, int query_status, bool supported)
    {
        if (init_status != 0) return interop::error;
        if (query_status == kNvapiError) return interop::unsupported;
        if (query_status != 0) return interop::error;
        return supported ? interop::supported : interop::unsupported;
    }

    // The process-environment record that lets a reload of the add-on adopt
    // the early device (LR184): "<pid> <pointer hex> <luid hi hex> <luid lo
    // hex> <path char>". Child processes inherit the environment, so a record
    // is accepted only in the process that wrote it.
    struct env_rec
    {
        unsigned long pid = 0;
        unsigned long long ptr = 0;
        unsigned hi = 0, lo = 0;
        wchar_t path = 0;
    };

    namespace detail
    {
        inline const wchar_t *skip_blank(const wchar_t *p) { while (*p == L' ' || *p == L'\t') ++p; return p; }
        inline bool read_num(const wchar_t *&p, unsigned base, unsigned long long &v)
        {
            p = skip_blank(p);
            const wchar_t *start = p;
            v = 0;
            for (;; ++p)
            {
                unsigned d;
                if (*p >= L'0' && *p <= L'9') d = (unsigned)(*p - L'0');
                else if (base == 16 && *p >= L'a' && *p <= L'f') d = (unsigned)(*p - L'a' + 10);
                else if (base == 16 && *p >= L'A' && *p <= L'F') d = (unsigned)(*p - L'A' + 10);
                else break;
                if (p - start >= 16) return false;   // longer than any 64-bit value
                v = v * base + d;
            }
            return p != start;
        }
    }

    // True only for a well-formed record written by THIS process (my_pid) with
    // a non-null pointer and path 'R' or 'F'.
    inline bool parse_env(const wchar_t *v, unsigned long my_pid, env_rec &out)
    {
        if (v == nullptr) return false;
        const wchar_t *p = v;
        unsigned long long pid = 0, ptr = 0, hi = 0, lo = 0;
        if (!detail::read_num(p, 10, pid) || !detail::read_num(p, 16, ptr) ||
            !detail::read_num(p, 16, hi) || !detail::read_num(p, 16, lo))
            return false;
        p = detail::skip_blank(p);
        const wchar_t c = *p;
        if (c != L'R' && c != L'F') return false;
        if (*detail::skip_blank(p + 1) != L'\0') return false;
        if (pid != my_pid || ptr == 0 || hi > 0xFFFFFFFFull || lo > 0xFFFFFFFFull) return false;
        out.pid = (unsigned long)pid; out.ptr = ptr; out.hi = (unsigned)hi; out.lo = (unsigned)lo; out.path = c;
        return true;
    }

    // What to do after DLSS-NR CreateFeature returned FAIL_PlatformError on
    // the neural card. early_used: this run already made the neural device
    // first.
    enum class verdict
    {
        not_this,         // the interop is fine on the neural device: a different PlatformError
        remember,         // auto: remember the card, make its device first next launch
        early_no_help,    // the device was already first and it still failed
        unknown           // the NVAPI query failed or did not run: say so, change nothing
    };

    inline verdict after_platform_error(interop answer, bool early_used)
    {
        if (answer == interop::error) return verdict::unknown;
        if (answer == interop::supported) return verdict::not_this;
        return early_used ? verdict::early_no_help : verdict::remember;
    }
}
