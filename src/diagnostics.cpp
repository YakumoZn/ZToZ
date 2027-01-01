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
#include <atomic>
#include <thread>
#include <cerrno>
#include <io.h>
#include <fcntl.h>

static_assert(sizeof(Z2zHostApi) > 0 && sizeof(Z2zPluginInfo) > 0 &&
                  sizeof(Z2zRuntimeState) > 0 && sizeof(Z2zUiApi) > 0 &&
                  sizeof(Z2zMenuItemDesc) > 0 && sizeof(Z2zPanelDesc) > 0 &&
                  sizeof(Z2zPropDesc) > 0 && sizeof(Z2zPropReader) > 0 &&
                  sizeof(Z2zLayerRuntimeTransform) > 0 && sizeof(Z2zComponentDesc) > 0 &&
                  sizeof(Z2zSourceDesc) > 0 &&
                  Z2Z_PLUGIN_API_VERSION == 1,
              "Z2z plugin ABI invalid or API version changed without updating the freeze");

namespace z2z {

namespace {

constexpr size_t kLogCapacity = 600;
constexpr size_t kMaxLogFileBytes = 2ull * 1024ull * 1024ull;
constexpr const char* kLogLimitNotice = "[diag] log file size limit reached";

std::mutex g_log_mutex;
std::deque<std::string> g_logs;
std::mutex g_secret_mutex;
std::string g_redact_secret;
std::mutex g_stdout_mutex;

// stdout tee / z2z_latest.log 状态
std::mutex g_capture_lifecycle_mutex;
std::atomic<bool> g_capture_enabled{false};
int g_pipe_read_fd = -1;
int g_original_stdout_fd = -1;
FILE* g_log_file = nullptr;
size_t g_log_file_written = 0;
bool g_log_file_limit_hit = false;
std::thread g_capture_thread;

// 连续重复行折叠（仅捕获线程/报告刷新访问，受 g_log_mutex 保护）
std::string g_last_body;
std::string g_last_timestamped;
int g_repeat_count = 0;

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

std::string current_redact_secret() {
    std::lock_guard<std::mutex> lk(g_secret_mutex);
    return g_redact_secret;
}

void write_all_fd(int fd, const std::string& data) {
    if (fd < 0) return;
    size_t off = 0;
    while (off < data.size()) {
        const int n = _write(fd, data.data() + off, (unsigned)(data.size() - off));
        if (n <= 0) break;
        off += (size_t)n;
    }
}

// 调用方必须持有 g_log_mutex。
void emit_line_locked(const std::string& line) {
    g_logs.emplace_back(line);
    while (g_logs.size() > kLogCapacity) g_logs.pop_front();

    if (g_log_file && !g_log_file_limit_hit) {
        const std::string file_line = line + "\n";
        const size_t notice_len = std::strlen(kLogLimitNotice) + 1;
        if (g_log_file_written + file_line.size() > kMaxLogFileBytes - notice_len) {
            if (g_log_file_written + notice_len <= kMaxLogFileBytes) {
                std::fwrite(kLogLimitNotice, 1, notice_len - 1, g_log_file);
                std::fputc('\n', g_log_file);
                g_log_file_written += notice_len;
                std::fflush(g_log_file);
            }
            g_log_file_limit_hit = true;
        } else {
            std::fwrite(file_line.data(), 1, file_line.size(), g_log_file);
            g_log_file_written += file_line.size();
            std::fflush(g_log_file);
        }
    }

    if (g_original_stdout_fd >= 0) {
        const std::string console_line = line + "\n";
        write_all_fd(g_original_stdout_fd, console_line);
    }
}

// 调用方必须持有 g_log_mutex。
void flush_repeats_locked() {
    if (g_repeat_count <= 0 || g_last_timestamped.empty()) return;
    std::string summary = g_last_timestamped;
    summary += " (repeated " + std::to_string(g_repeat_count) + " times)";
    emit_line_locked(summary);
    g_repeat_count = 0;
}

void process_captured_line(const std::string& raw) {
    if (raw.empty()) return;
    const std::string secret = current_redact_secret();
    const std::string safe = diag_sanitize(raw, secret);
    if (safe.empty()) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char ts[32] = {};
    std::snprintf(ts, sizeof(ts), "[%02d:%02d:%02d]", (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
    const std::string timestamped = std::string(ts) + " " + safe;

    std::lock_guard<std::mutex> lk(g_log_mutex);
    if (safe == g_last_body) {
        ++g_repeat_count;
        return;
    }
    flush_repeats_locked();
    emit_line_locked(timestamped);
    g_last_body = safe;
    g_last_timestamped = timestamped;
    g_repeat_count = 0;
}

void capture_reader_loop() {
    if (g_pipe_read_fd < 0) return;
    char buf[4096];
    std::string pending;
    for (;;) {
        const int n = _read(g_pipe_read_fd, buf, (unsigned)sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        pending.append(buf, (size_t)n);
        size_t start = 0;
        for (;;) {
            const size_t nl = pending.find('\n', start);
            if (nl == std::string::npos) break;
            std::string line = pending.substr(start, nl - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            process_captured_line(line);
            start = nl + 1;
        }
        if (start > 0) pending.erase(0, start);
    }
    if (!pending.empty()) {
        if (pending.back() == '\r') pending.pop_back();
        process_captured_line(pending);
    }
    std::lock_guard<std::mutex> lk(g_log_mutex);
    flush_repeats_locked();
}

} // namespace

void diag_init_capture(const std::wstring& exe_dir) {
    std::lock_guard<std::mutex> life(g_capture_lifecycle_mutex);
    if (g_capture_enabled.load(std::memory_order_relaxed)) return;

    const int stdout_fd = _fileno(stdout);
    if (stdout_fd < 0) return;   // 原始 stdout 无效：安全跳过，不影响程序运行
    const int saved_fd = _dup(stdout_fd);
    if (saved_fd < 0) return;

    int fds[2] = { -1, -1 };
    if (_pipe(fds, 65536, _O_BINARY) != 0) {
        _close(saved_fd);
        return;
    }
    if (_dup2(fds[1], stdout_fd) < 0) {
        _close(fds[0]);
        _close(fds[1]);
        _close(saved_fd);
        return;
    }
    _close(fds[1]);
    setvbuf(stdout, nullptr, _IONBF, 0);

    g_pipe_read_fd = fds[0];
    g_original_stdout_fd = saved_fd;

    std::wstring log_path = exe_dir;
    if (!log_path.empty() && log_path.back() != L'\\' && log_path.back() != L'/') log_path += L'\\';
    log_path += L"z2z_latest.log";
    g_log_file = _wfopen(log_path.c_str(), L"wb");   // UTF-8 无 BOM，单次运行覆写
    g_log_file_written = 0;
    g_log_file_limit_hit = false;
    g_last_body.clear();
    g_last_timestamped.clear();
    g_repeat_count = 0;

    g_capture_enabled.store(true, std::memory_order_relaxed);
    try {
        g_capture_thread = std::thread(capture_reader_loop);
    } catch (...) {
        g_capture_enabled.store(false, std::memory_order_relaxed);
        if (g_log_file) { std::fclose(g_log_file); g_log_file = nullptr; }
        if (stdout_fd >= 0) _dup2(saved_fd, stdout_fd);
        _close(g_pipe_read_fd);
        _close(saved_fd);
        g_pipe_read_fd = -1;
        g_original_stdout_fd = -1;
    }
}

void diag_shutdown_capture() {
    std::lock_guard<std::mutex> life(g_capture_lifecycle_mutex);
    if (!g_capture_enabled.load(std::memory_order_relaxed) &&
        !g_capture_thread.joinable() && g_original_stdout_fd < 0) {
        return;
    }

    g_capture_enabled.store(false, std::memory_order_relaxed);
    std::fflush(stdout);

    const int stdout_fd = _fileno(stdout);
    if (stdout_fd >= 0 && g_original_stdout_fd >= 0) {
        if (_dup2(g_original_stdout_fd, stdout_fd) != 0) {
            _close(stdout_fd);   // 极端情况下强制关闭管道写端，保证读取线程收到 EOF
        }
    }
    if (g_capture_thread.joinable()) g_capture_thread.join();

    {
        std::lock_guard<std::mutex> lk(g_log_mutex);
        flush_repeats_locked();
        if (g_log_file) {
            std::fflush(g_log_file);
            std::fclose(g_log_file);
            g_log_file = nullptr;
        }
        g_log_file_written = 0;
        g_log_file_limit_hit = false;
        g_last_body.clear();
        g_last_timestamped.clear();
        g_repeat_count = 0;
    }

    if (g_original_stdout_fd >= 0) { _close(g_original_stdout_fd); g_original_stdout_fd = -1; }
    if (g_pipe_read_fd >= 0) { _close(g_pipe_read_fd); g_pipe_read_fd = -1; }
}

void diag_set_redact_secret(const std::string& rtmp_key) {
    {
        std::lock_guard<std::mutex> lk(g_secret_mutex);
        g_redact_secret = rtmp_key;
    }
    std::lock_guard<std::mutex> lk(g_log_mutex);
    for (auto& line : g_logs) line = diag_sanitize(line, rtmp_key);
    if (!g_last_body.empty()) g_last_body = diag_sanitize(g_last_body, rtmp_key);
    if (!g_last_timestamped.empty()) g_last_timestamped = diag_sanitize(g_last_timestamped, rtmp_key);
}

void diag_log(const char* tag, const char* fmt, ...) {
    char message[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(message, sizeof(message), fmt ? fmt : "", ap);
    va_end(ap);

    const char* safe_tag = tag ? tag : "app";
    if (g_capture_enabled.load(std::memory_order_relaxed)) {
        // 捕获管线启用：只写 stdout 管道，由读取线程统一脱敏、时间戳、折叠、入环/落盘。
        char raw[1280] = {};
        std::snprintf(raw, sizeof(raw), "[%s] %s\n", safe_tag, message);
        std::lock_guard<std::mutex> lk(g_stdout_mutex);
        std::fwrite(raw, 1, std::strlen(raw), stdout);
        std::fflush(stdout);
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[1280] = {};
    std::snprintf(line, sizeof(line), "[%02d:%02d:%02d] [%s] %s",
                  (int)st.wHour, (int)st.wMinute, (int)st.wSecond,
                  safe_tag, message);
    const std::string secret = current_redact_secret();
    const std::string safe = diag_sanitize(line, secret);
    {
        std::lock_guard<std::mutex> lk(g_log_mutex);
        g_logs.emplace_back(safe);
        while (g_logs.size() > kLogCapacity) g_logs.pop_front();
    }
    {
        std::lock_guard<std::mutex> lk(g_stdout_mutex);
        std::fputs(safe.c_str(), stdout);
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
    {
        std::lock_guard<std::mutex> lk(g_log_mutex);
        flush_repeats_locked();
    }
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
