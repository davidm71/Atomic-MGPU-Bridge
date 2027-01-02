// LR278: every key once in each settings file that ships. The reader takes the first line of a key, so a second one is
// silently dead - and with two meanings under one name (LR277) it switched an experiment on.
// g++ -std=c++17 tests/ini_duplicate_test.cpp, run from the repository's folder; or with its path.
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
static int bad = 0;
// "section/key", lower case -> line numbers. Comments: ; # //
static std::map<std::string, std::string> twice(std::istream &in)
{
    std::map<std::string, int> at; std::map<std::string, std::string> out; std::string l, sec; int n = 0;
    while (std::getline(in, l))
    {
        ++n;
        if (n == 1 && l.compare(0, 3, "\xEF\xBB\xBF") == 0) l.erase(0, 3);
        size_t a = l.find_first_not_of(" \t\r"); if (a == std::string::npos || l[a] == ';' || l[a] == '#' || l[a] == '/') continue;
        if (l[a] == '[') { sec = l.substr(a, l.find(']', a) - a); continue; }
        const size_t e = l.find('=', a); if (e == std::string::npos) continue;
        std::string k = l.substr(a, e - a); while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        for (char &c : k) c = (char)std::tolower((unsigned char)c);
        const std::string id = sec + "/" + k; const auto it = at.find(id);
        if (it != at.end()) out[id] = "lines " + std::to_string(it->second) + " and " + std::to_string(n); else at[id] = n;
    }
    return out;
}
int main(int argc, char **argv)
{
    {   // the test itself
        std::istringstream a("A=1\n; A=2\n #A=3\nB=1\n a = 4\n[X]\nA=1\n"), b("A=1\nAB=1\n");
        if (twice(a).size() != 1 || !twice(b).empty()) { ++bad; std::printf("FAILED: the check itself\n"); }
    }
    const std::string root = argc > 1 ? std::string(argv[1]) + "/" : "";
    int files = 0;
    for (const char *p : { "assets/mgpu.ini", "assets/production/mgpu.ini", "assets/ReShade2.ini", "mgpu.ini" })
    {
        std::ifstream f(root + p, std::ios::binary); if (!f) continue;   // the production zip holds only its own
        ++files;
        for (const auto &d : twice(f)) { ++bad; std::printf("FAILED: %s: %s twice, %s\n", p, d.first.c_str(), d.second.c_str()); }
    }
    if (files == 0) { ++bad; std::printf("FAILED: no settings file found\n"); }
    std::printf(bad ? "ini_duplicate: %d FAILED\n" : "ini_duplicate: %d files, every key once\n", bad ? bad : files);
    return bad != 0;
}
