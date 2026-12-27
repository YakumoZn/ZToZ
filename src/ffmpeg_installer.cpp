#include "ffmpeg_installer.h"
#include "settings.h"
#include <winhttp.h>
#include <shlobj.h>
#include <windows.h>
#include <cstdio>
#include <mutex>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")

namespace z2z {

namespace {
const wchar_t* kFfmpegUrl = L"https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip";

std::mutex g_state_mutex;
FfmpegInstallState g_state;
std::atomic<bool> g_cancel{false};
std::atomic<bool> g_running{false};
std::thread g_thread;
} // namespace

std::wstring ffmpeg_install_dir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path)))
        return std::wstring(path) + L"\\z2z\\ffmpeg";
    return L"";
}
std::wstring ffmpeg_install_exe() { return ffmpeg_install_dir() + L"\\ffmpeg.exe"; }

FfmpegInstallState ffmpeg_install_state() {
    std::lock_guard<std::mutex> lk(g_state_mutex);
    return g_state;
}

void cancel_ffmpeg_install() { g_cancel = true; }

static void set_state(int status, long long dl, long long tot, const std::string& err) {
    std::lock_guard<std::mutex> lk(g_state_mutex);
    g_state.status = status; g_state.downloaded = dl; g_state.total = tot; g_state.error = err;
}

struct HttpHandle {
    HINTERNET h = nullptr;
    explicit HttpHandle(HINTERNET v = nullptr) : h(v) {}
    ~HttpHandle() { if (h) WinHttpCloseHandle(h); }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
};
struct WinFileHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    void close() { if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = INVALID_HANDLE_VALUE; } }
    ~WinFileHandle() { close(); }
};

static HINTERNET open_http_session(const wchar_t* ua) {
    HINTERNET session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) return session;
    DWORD auto_err = GetLastError();
    std::printf("[ffmpeg] WinHttpOpen(AUTOMATIC_PROXY) failed err=%lu; trying IE proxy config\n",
                (unsigned long)auto_err);

    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        if (ie.lpszProxy) {
            std::printf("[ffmpeg] WinHttpOpen fallback: IE static proxy\n");
            session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                  ie.lpszProxy, ie.lpszProxyBypass, 0);
        }
        if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
        if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    } else {
        std::printf("[ffmpeg] WinHttpGetIEProxyConfigForCurrentUser failed err=%lu\n",
                    (unsigned long)GetLastError());
    }
    if (!session) {
        std::printf("[ffmpeg] WinHttpOpen fallback: DEFAULT_PROXY\n");
        session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    return session;
}

static void configure_http_session(HINTERNET session) {
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
        DWORD tls12 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls12, sizeof(tls12));
    }
}

// WinHTTP 下载到 out_path（AUTOMATIC_PROXY + IE 代理回退，返回字节数或 -1）
static long long http_download(const std::wstring& url, const std::wstring& out_path, std::string& out_error) {
    const std::string url_u8 = utf8_from_wide(url);
    std::printf("[ffmpeg] download start url=%s\n", url_u8.c_str());
    HttpHandle session(open_http_session(L"ZToZ/0.4.4"));
    if (!session.h) {
        out_error = "WinHttpOpen failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    configure_http_session(session.h);

    wchar_t host[256] = {}, path[1024] = {}, extra[1024] = {};
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 1024;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        out_error = "URL parse failed";
        std::printf("[ffmpeg] %s url=%s\n", out_error.c_str(), url_u8.c_str());
        return -1;
    }
    std::wstring full_path(path);
    if (extra[0]) full_path += extra;
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle conn(WinHttpConnect(session.h, host, uc.nPort, 0));
    if (!conn.h) {
        out_error = "WinHttpConnect failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    HttpHandle req(WinHttpOpenRequest(conn.h, L"GET", full_path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req.h) {
        out_error = "WinHttpOpenRequest failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        out_error = "WinHttpSend/Receive failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }

    DWORD status = 0, status_sz = sizeof(status);
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX)) {
        out_error = "WinHttpQueryHeaders(status) failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    std::printf("[ffmpeg] http status=%lu redirect=always\n", (unsigned long)status);
    if (status != 200) {
        out_error = "HTTP " + std::to_string((unsigned long)status);
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }

    DWORD total = 0, total_sz = sizeof(total);
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &total, &total_sz, WINHTTP_NO_HEADER_INDEX)) {
        set_state(1, 0, (long long)total, "");
    }

    WinFileHandle file;
    file.h = CreateFileW(out_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.h == INVALID_HANDLE_VALUE) {
        out_error = "open output failed err=" + std::to_string((unsigned long)GetLastError());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    long long got = 0;
    char buf[64 * 1024];
    bool failed = false;
    while (!g_cancel) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) {
            out_error = "WinHttpQueryDataAvailable failed err=" + std::to_string((unsigned long)GetLastError());
            failed = true;
            break;
        }
        if (avail == 0) break;
        DWORD to_read = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf, to_read, &read) || read == 0) {
            out_error = "WinHttpReadData failed err=" + std::to_string((unsigned long)GetLastError());
            failed = true;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file.h, buf, read, &written, nullptr) || written != read) {
            out_error = "WriteFile failed err=" + std::to_string((unsigned long)GetLastError());
            failed = true;
            break;
        }
        got += (long long)written;
        set_state(1, got, (long long)total, "");
    }
    file.close();
    if (g_cancel) {
        DeleteFileW(out_path.c_str());
        set_state(5, got, (long long)total, "");
        std::printf("[ffmpeg] download cancelled\n");
        return -1;
    }
    if (!failed && total > 0 && got != (long long)total) {
        out_error = "incomplete download got=" + std::to_string(got) +
                    " expected=" + std::to_string((unsigned long)total);
        failed = true;
    }
    if (failed) {
        DeleteFileW(out_path.c_str());
        std::printf("[ffmpeg] %s\n", out_error.c_str());
        return -1;
    }
    std::printf("[ffmpeg] download complete bytes=%lld\n", got);
    return got;
}

static std::wstring find_ffmpeg_exe_recursive(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    do {
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        std::wstring full = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring r = find_ffmpeg_exe_recursive(full);
            if (!r.empty()) { FindClose(h); return r; }
        } else if (!_wcsicmp(name.c_str(), L"ffmpeg.exe")) {
            FindClose(h); return full;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return L"";
}

static void install_loop() {
    std::wstring dir = ffmpeg_install_dir();
    std::wstring zip = dir + L"\\ffmpeg.zip";
    std::wstring tmp = dir + L"\\tmp";
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW(tmp.c_str(), nullptr);

    auto cleanup = [&]() {
        DeleteFileW(zip.c_str());
        std::wstring rd = L"cmd.exe /c rmdir /s /q \"" + tmp + L"\"";
        STARTUPINFOW si2{}; si2.cb = sizeof(si2);
        PROCESS_INFORMATION pi2{};
        if (CreateProcessW(nullptr, &rd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si2, &pi2)) {
            WaitForSingleObject(pi2.hProcess, INFINITE);
            CloseHandle(pi2.hProcess); CloseHandle(pi2.hThread);
        }
    };

    set_state(1, 0, -1, "");
    std::string err;
    long long got = http_download(kFfmpegUrl, zip, err);
    if (g_cancel) { g_running = false; return; }
    if (got < 0) {
        const std::string detail = err.empty() ? "download failed" : err;
        set_state(4, 0, -1, detail);
        std::printf("[ffmpeg] download failed: %s\n", detail.c_str());
        cleanup();
        g_running = false;
        return;
    }

    set_state(2, got, got, "");
    // tar.exe -xf 解压
    std::printf("[ffmpeg] extract start\n");
    std::wstring cmd = L"tar.exe -xf \"" + zip + L"\" -C \"" + tmp + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        const std::string detail = "extract start failed err=" + std::to_string((unsigned long)GetLastError());
        set_state(4, got, got, detail);
        std::printf("[ffmpeg] %s\n", detail.c_str());
        cleanup();
        g_running = false;
        return;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    std::printf("[ffmpeg] extract tar exit=%lu\n", (unsigned long)ec);
    if (ec != 0) {
        const std::string detail = "extract failed tar exit=" + std::to_string((unsigned long)ec);
        set_state(4, got, got, detail);
        std::printf("[ffmpeg] %s\n", detail.c_str());
        cleanup();
        g_running = false;
        return;
    }

    std::wstring found = find_ffmpeg_exe_recursive(tmp);
    if (!found.empty()) {
        std::wstring dest = dir + L"\\ffmpeg.exe";
        if (MoveFileExW(found.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            set_state(3, got, got, "");
            std::printf("[ffmpeg] install complete\n");
        } else {
            const std::string detail = "move ffmpeg.exe failed err=" + std::to_string((unsigned long)GetLastError());
            set_state(4, got, got, detail);
            std::printf("[ffmpeg] %s\n", detail.c_str());
        }
    } else {
        set_state(4, got, got, "ffmpeg.exe not found in archive");
        std::printf("[ffmpeg] ffmpeg.exe not found in archive\n");
    }
    cleanup();
    g_running = false;
}

void start_ffmpeg_install() {
    if (g_running) return;
    g_cancel = false;
    g_running = true;
    set_state(0, 0, -1, "");
    if (g_thread.joinable()) g_thread.join();
    g_thread = std::thread(install_loop);
}

// 5 级查找顺序
std::wstring resolve_ffmpeg_path(const std::string& custom_path) {
    auto exists = [](const std::wstring& p) {
        return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    // 1. 用户自定义
    if (!custom_path.empty()) {
        std::wstring w(custom_path.begin(), custom_path.end());
        if (exists(w)) return w;
    }
    // 2. 自动安装目录
    if (exists(ffmpeg_install_exe())) return ffmpeg_install_exe();
    // 3. 主程序同级
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t slash = p.find_last_of(L"\\/");
    std::wstring dir = (slash == std::wstring::npos) ? L"" : p.substr(0, slash + 1);
    if (exists(dir + L"ffmpeg.exe")) return dir + L"ffmpeg.exe";
    // 4. 系统 PATH
    wchar_t out[MAX_PATH] = {};
    if (SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, out, nullptr)) return out;
    // 5. C:\ffmpeg\bin\ffmpeg.exe
    if (exists(L"C:\\ffmpeg\\bin\\ffmpeg.exe")) return L"C:\\ffmpeg\\bin\\ffmpeg.exe";
    return L"";
}

} // namespace z2z
