// Z2z v0.4.4 —— 脱敏诊断：线程安全环形日志与纯文本状态报告。
#include "diagnostics.h"
#include "version.h"
#include "i18n.h"
#include "plugin_api.h"
#include <dxgi.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <sstream>

static_assert(sizeof(Z2zHostApi) > 0 && Z2Z_PLUGIN_API_VERSION == 1,
              "Z2zHostApi ABI invalid or API version changed without updating the freeze");

namespace z2z {

namespace {

constexpr size_t kLogCapacity = 300;
std::mutex g_log_mutex;
std::deque<std::string> g_logs;

std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !ws[0]) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out((size_t)len - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], len - 1, nullptr, nullptr);
    return out;
}

size_t find_ci(const std::string& s, const char* needle, size_t start) {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0 || start >= s.size()) return std::string::npos;
    for (size_t i = start; i + nlen <= s.size(); ++i) {
        bool same = true;
        for (size_t j = 0; j < nlen; ++j) {
            const unsigned char a = (unsigned char)s[i + j];
            const unsigned char b = (unsigned char)needle[j];
            const unsigned char al = (a >= 'A' && a <= 'Z') ? (unsigned char)(a - 'A' + 'a') : a;
            const unsigned char bl = (b >= 'A' && b <= 'Z') ? (unsigned char)(b - 'A' + 'a') : b;
            if (al != bl) { same = false; break; }
        }
        if (same) return i;
    }
    return std::string::npos;
}

std::string sanitize_rtmp_urls(const std::string& s) {
    std::string out;
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t p1 = find_ci(s, "rtmps://", pos);
        const size_t p2 = find_ci(s, "rtmp://", pos);
        size_t start = std::string::npos;
        size_t scheme_len = 0;
        if (p1 != std::string::npos && (p2 == std::string::npos || p1 < p2)) { start = p1; scheme_len = 8; }
        else if (p2 != std::string::npos) { start = p2; scheme_len = 7; }
        if (start == std::string::npos) {
            out.append(s, pos, std::string::npos);
            break;
        }
        out.append(s, pos, start - pos);
        size_t end = start + scheme_len;
        while (end < s.size()) {
            const unsigned char c = (unsigned char)s[end];
            if (c <= ' ' || c == '"' || c == '\'' || c == '<' || c == '>' || c == ')' || c == ']' || c == ',') break;
            ++end;
        }
        if (end == start + scheme_len) {
            out.append(s, start, end - start);
            pos = end;
            continue;
        }
        const size_t auth_end = s.find('/', start + scheme_len);
        if (auth_end == std::string::npos || auth_end >= end) {
            out.append(s, start, end - start);
            pos = end;
            continue;
        }
        size_t last_slash = s.rfind('/', end - 1);
        if (last_slash == std::string::npos || last_slash < auth_end) last_slash = auth_end;
        if (last_slash + 1 < end) {
            out.append(s, start, last_slash + 1 - start);
            out += "***";
        } else {
            out.append(s, start, end - start);
        }
        pos = end;
    }
    return out;
}

} // namespace

void diag_log(const char* tag, const char* fmt, ...) {
    char message[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(message, sizeof(message), fmt ? fmt : "", ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[1280] = {};
    std::snprintf(line, sizeof(line), "[%02d:%02d:%02d] [%s] %s",
                  (int)st.wHour, (int)st.wMinute, (int)st.wSecond,
                  tag ? tag : "app", message);

    {
        std::lock_guard<std::mutex> lk(g_log_mutex);
        g_logs.emplace_back(line);
        while (g_logs.size() > kLogCapacity) g_logs.pop_front();
        std::fputs(line, stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    }
}

std::vector<std::string> diag_logs_snapshot() {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    return std::vector<std::string>(g_logs.begin(), g_logs.end());
}

std::string diag_sanitize(const std::string& text, const std::string& rtmp_key) {
    std::string out = text;
    if (!rtmp_key.empty()) {
        size_t pos = 0;
        while ((pos = out.find(rtmp_key, pos)) != std::string::npos) {
            out.replace(pos, rtmp_key.size(), "***");
            pos += 3;
        }
    }
    out = sanitize_rtmp_urls(out);
    if (!rtmp_key.empty()) {
        size_t pos = 0;
        while ((pos = out.find(rtmp_key, pos)) != std::string::npos) {
            out.replace(pos, rtmp_key.size(), "***");
            pos += 3;
        }
    }
    return out;
}

std::string diag_gpu_name(ID3D11Device* dev) {
    if (!dev) return "Unknown";
    IDXGIDevice* dxgi_device = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi_device)) || !dxgi_device)
        return "Unknown";
    IDXGIAdapter* adapter = nullptr;
    if (FAILED(dxgi_device->GetAdapter(&adapter)) || !adapter) {
        dxgi_device->Release();
        return "Unknown";
    }
    DXGI_ADAPTER_DESC desc{};
    std::string name = "Unknown";
    if (SUCCEEDED(adapter->GetDesc(&desc))) {
        std::string utf8 = wide_to_utf8(desc.Description);
        if (!utf8.empty()) name = utf8;
    }
    adapter->Release();
    dxgi_device->Release();
    return name;
}

std::string diag_windows_version() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto fn = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn && fn(&vi) == 0) {
        char buf[96] = {};
        std::snprintf(buf, sizeof(buf), "%lu.%lu.%lu",
                      (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion,
                      (unsigned long)vi.dwBuildNumber);
        return buf;
    }
    return "Windows";
}

std::string diag_build_summary(const DiagInfo& info, const std::string& rtmp_key) {
    std::ostringstream os;
    os << tr("diag.label_version") << ": " << kAppVersion << "\n";
    os << tr("diag.label_windows") << ": " << diag_windows_version() << "\n";
    os << tr("diag.label_gpu") << ": " << info.gpu << "\n";
    os << tr("diag.label_canvas") << ": " << info.canvas_w << "x" << info.canvas_h
       << " @ " << info.canvas_fps << " fps\n";
    os << tr("diag.label_scenes") << ": " << info.scene_count << "\n";
    os << tr("diag.label_active_scene") << ": " << info.active_scene << "\n";
    os << tr("diag.label_layers") << ": " << info.layer_count << "\n";
    os << tr("diag.label_recording") << ": " << info.recording << "\n";
    os << tr("diag.label_replay") << ": " << info.replay << "\n";
    os << tr("diag.label_streaming") << ": " << info.streaming << "\n";
    os << tr("diag.label_vcam") << ": " << info.vcam << "\n";
    return diag_sanitize(os.str(), rtmp_key);
}

std::string diag_build_report(const DiagInfo& info, const std::string& rtmp_key) {
    std::string out = diag_build_summary(info, rtmp_key);
    out += "\n";
    out += tr("diag.recent_logs");
    out += ":\n";
    const std::vector<std::string> logs = diag_logs_snapshot();
    if (logs.empty()) {
        out += "-\n";
    } else {
        for (const auto& line : logs) {
            out += line;
            out += "\n";
        }
    }
    return diag_sanitize(out, rtmp_key);
}

} // namespace z2z
