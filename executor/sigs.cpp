#include "sigs.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>

#include "obf.h"

namespace sigs {
namespace {

std::mutex g_mutex;
std::map<std::string, std::string> g_table;  // lower-case key -> pattern
std::vector<std::string> g_sources;
std::string g_build;
HMODULE g_self = nullptr;

std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string StripComment(const std::string& s) {
    // `;` and `#` only start a comment at the beginning of the value side, so a
    // pattern is never cut in half by an accidental character.
    size_t p = s.find_first_of(";#");
    return p == std::string::npos ? s : s.substr(0, p);
}

std::string LocalAppDataDir();

std::string DllDir() {
    char buf[MAX_PATH * 2]{};
    HMODULE self = g_self;
    if (!self) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&DllDir), &self);
    }
    if (!self) return {};
    DWORD n = GetModuleFileNameA(self, buf, sizeof(buf));
    if (!n) {
        // Manually mapped images have no LDR entry, so GetModuleFileName fails.
        // The injector leaves the DLL directory in an XOR-encoded local file.
        const std::string local = LocalAppDataDir();
        if (local.empty()) return {};
        std::ifstream cfg(local + "\\z.cfg", std::ios::binary);
        if (!cfg) return {};
        std::string encoded((std::istreambuf_iterator<char>(cfg)),
                            std::istreambuf_iterator<char>());
        for (char& c : encoded) c = static_cast<char>(c ^ 0x5A);
        return encoded;
    }
    std::string path(buf, n);
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string LocalAppDataDir() {
    char buf[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", buf, sizeof(buf));
    if (!n || n >= sizeof(buf)) return {};
    return std::string(buf) + OB("\\Zaka");
}

std::vector<std::string> ListIni(const std::string& dir) {
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA((dir + "\\*.ini").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        out.push_back(dir + "\\" + fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

void Note(std::string* report, const std::string& line) {
    if (report) {
        if (!report->empty()) *report += "\n";
        *report += line;
    }
}

}  // namespace

size_t LoadFromString(const std::string& text, const std::string& origin,
                      std::string* report) {
    std::istringstream in(text);
    std::string line, section;
    size_t taken = 0;

    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty()) continue;
        if (line[0] == ';' || line[0] == '#') continue;

        if (line[0] == '[') {
            size_t close = line.find(']');
            section = Trim(line.substr(1, close == std::string::npos ? std::string::npos
                                                                     : close - 1));
            continue;
        }

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = Lower(Trim(line.substr(0, eq)));
        std::string value = Trim(StripComment(line.substr(eq + 1)));
        if (key.empty() || value.empty()) continue;

        std::lock_guard<std::mutex> lock(g_mutex);
        g_table[key] = value;
        if (!section.empty()) g_build = section;
        ++taken;
    }

    if (taken) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_sources.push_back(origin);
        Note(report, "  loaded " + std::to_string(taken) + " entries from " + origin);
    }
    return taken;
}

bool LoadFile(const std::string& path, std::string* report) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    LoadFromString(ss.str(), path, report);
    return true;
}

size_t LoadAuto(std::string* report) {
    size_t total = 0;
    std::vector<std::string> dirs;
    const std::string dllDir = DllDir();
    if (!dllDir.empty()) dirs.push_back(dllDir);
    const std::string appDir = LocalAppDataDir();
    if (!appDir.empty() && appDir != dllDir) dirs.push_back(appDir);

    for (const std::string& dir : dirs) {
        for (const std::string& file : ListIni(dir + "\\sigs")) {
            total += LoadFile(file, report) ? 1 : 0;
        }
        total += LoadFile(dir + "\\sigs.ini", report) ? 1 : 0;
    }
    if (!total) Note(report, OB("  no sigs.ini found next to the DLL or in %LOCALAPPDATA%\\Zaka"));
    return total;
}

void Clear() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_table.clear();
    g_sources.clear();
    g_build.clear();
}

std::string Lookup(const char* key) {
    if (!key) return {};
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_table.find(Lower(key));
    return it == g_table.end() ? std::string() : it->second;
}

std::vector<std::string> Keys() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<std::string> out;
    out.reserve(g_table.size());
    for (const auto& kv : g_table) out.push_back(kv.first);
    return out;
}

const std::vector<std::string>& Sources() { return g_sources; }

const std::string& Build() { return g_build; }

size_t Count() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_table.size();
}

void SetSelfModule(void* module) { g_self = static_cast<HMODULE>(module); }

std::string SelfDir() { return DllDir(); }

}  // namespace sigs
