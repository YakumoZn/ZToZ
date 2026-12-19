#include "i18n.h"
#include "settings.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <unordered_map>
#include <Windows.h>

namespace z2z {

static std::unordered_map<std::string, std::string> g_strings;

static std::wstring exe_dir() {
    wchar_t exe[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = L".";
    if (n > 0 && n < MAX_PATH) {
        std::wstring p(exe, n);
        size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir = p.substr(0, slash);
    }
    return dir;
}

bool i18n_load(const std::string& language) {
    std::wstring wpath = exe_dir() + L"\\lang\\" + wide_from_utf8(language) + L".json";
    std::ifstream ifs(wpath, std::ios::binary);
    if (!ifs) return false;

    nlohmann::json j;
    try { ifs >> j; }
    catch (...) { return false; }

    g_strings.clear();
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.value().is_string()) g_strings[it.key()] = it.value().get<std::string>();
    }
    return true;
}

const char* tr(const char* key) {
    auto it = g_strings.find(key);
    return it != g_strings.end() ? it->second.c_str() : key;
}

} // namespace z2z
