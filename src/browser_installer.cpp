#define NOMINMAX
#include "browser_installer.h"
#include <windows.h>
#include <winhttp.h>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdio>
#include <cerrno>

#pragma comment(lib, "winhttp.lib")

namespace z2z {

static std::atomic<int> g_status{ (int)BrowserInstallStatus::Idle };
static std::atomic<long long> g_downloaded{ 0 };
static std::atomic<long long> g_total{ 0 };
static std::atomic<bool> g_cancel{ false };
static std::atomic<bool> g_done_edge{ false };
static std::string g_error;
static std::mutex g_error_mtx;

static void set_error(const std::string& e) {
    std::lock_guard<std::mutex> lk(g_error_mtx);
    g_error = e;
}

void browser_install_cancel() { g_cancel = true; }

BrowserInstallState browser_install_snapshot() {
    BrowserInstallState s;
    s.status = (BrowserInstallStatus)g_status.load();
    s.downloaded_bytes = g_downloaded.load();
    s.total_bytes = g_total.load();
    { std::lock_guard<std::mutex> lk(g_error_mtx); s.error = g_error; }
    return s;
}

bool browser_install_consume_done() {
    if (g_done_edge.exchange(false)) {
        g_status = (int)BrowserInstallStatus::Idle;
        return true;
    }
    return false;
}

// %LOCALAPPDATA%\z2z
static std::wstring z2z_dir() {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring b = (n > 0 && n < MAX_PATH) ? base : L"C:\\Users\\Public";
    return b + L"\\z2z";
}

struct HttpHandle {
    HINTERNET h = nullptr;
    explicit HttpHandle(HINTERNET v = nullptr) : h(v) {}
    ~HttpHandle() { if (h) WinHttpCloseHandle(h); }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
};

static HINTERNET open_http_session(const wchar_t* ua) {
    HINTERNET session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) return session;
    const DWORD auto_err = GetLastError();
    std::printf("[browser] WinHttpOpen(AUTOMATIC_PROXY) failed err=%lu; trying IE proxy config\n",
                (unsigned long)auto_err);
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        if (ie.lpszProxy) {
            std::printf("[browser] WinHttpOpen fallback: IE static proxy\n");
            session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                  ie.lpszProxy, ie.lpszProxyBypass, 0);
        }
        if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
        if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    } else {
        std::printf("[browser] WinHttpGetIEProxyConfigForCurrentUser failed err=%lu\n",
                    (unsigned long)GetLastError());
    }
    if (!session) {
        std::printf("[browser] WinHttpOpen fallback: DEFAULT_PROXY\n");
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

// WinHTTP 流式下载到 out_path（AUTOMATIC_PROXY + IE 代理回退，跟随重定向，支持取消）
static bool http_download(const std::wstring& url, const std::wstring& out_path) {
    std::printf("[browser] download start\n");
    HttpHandle session(open_http_session(L"ZToZ/0.4.4"));
    if (!session.h) {
        const std::string e = "WinHttpOpen failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    configure_http_session(session.h);

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {}, extra[1024] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;

    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        set_error("URL parse failed");
        std::printf("[browser] URL parse failed\n");
        return false;
    }
    std::wstring full_path(path);
    if (extra[0]) full_path += extra;
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle conn(WinHttpConnect(session.h, host, uc.nPort, 0));
    if (!conn.h) {
        const std::string e = "WinHttpConnect failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    HttpHandle req(WinHttpOpenRequest(conn.h, L"GET", full_path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req.h) {
        const std::string e = "WinHttpOpenRequest failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        const std::string e = "WinHttpSend/Receive failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }

    DWORD status = 0, sz = sizeof(status);
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        const std::string e = "WinHttpQueryHeaders(status) failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    std::printf("[browser] http status=%lu\n", (unsigned long)status);
    if (status != 200) {
        const std::string e = "HTTP " + std::to_string((unsigned long)status);
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    DWORD cl = 0, csz = sizeof(cl);
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &cl, &csz, WINHTTP_NO_HEADER_INDEX))
        g_total = cl;
    FILE* f = _wfopen(out_path.c_str(), L"wb");
    if (!f) {
        const std::string e = "open output failed errno=" + std::to_string(errno);
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    std::vector<char> buf(64 * 1024);
    bool ok = true;
    while (!g_cancel) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) {
            const std::string e = "WinHttpQueryDataAvailable failed err=" + std::to_string((unsigned long)GetLastError());
            set_error(e);
            std::printf("[browser] %s\n", e.c_str());
            ok = false;
            break;
        }
        if (avail == 0) break;
        DWORD to_read = avail < buf.size() ? avail : (DWORD)buf.size();
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), to_read, &read) || read == 0) {
            const std::string e = "WinHttpReadData failed err=" + std::to_string((unsigned long)GetLastError());
            set_error(e);
            std::printf("[browser] %s\n", e.c_str());
            ok = false;
            break;
        }
        if (fwrite(buf.data(), 1, read, f) != read) {
            const std::string e = "fwrite failed errno=" + std::to_string(errno);
            set_error(e);
            std::printf("[browser] %s\n", e.c_str());
            ok = false;
            break;
        }
        g_downloaded += (long long)read;
    }
    fclose(f);
    if (g_cancel) { ok = false; set_error("cancelled"); std::printf("[browser] download cancelled\n"); }
    if (ok && g_total.load() > 0 && g_downloaded.load() != g_total.load()) {
        const std::string e = "incomplete download got=" + std::to_string(g_downloaded.load()) +
                              " expected=" + std::to_string(g_total.load());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        ok = false;
    }
    if (ok) std::printf("[browser] download complete bytes=%lld\n", g_downloaded.load());
    return ok;
}

// 系统自带 tar.exe 解压 zip
static bool extract_zip(const std::wstring& zip, const std::wstring& dir) {
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring cmd = L"tar.exe -xf \"" + zip + L"\" -C \"" + dir + L"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        const std::string e = "extract start failed err=" + std::to_string((unsigned long)GetLastError());
        set_error(e);
        std::printf("[browser] %s\n", e.c_str());
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0; GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    std::printf("[browser] extract tar exit=%lu\n", (unsigned long)ec);
    if (ec != 0) {
        set_error("extract failed tar exit=" + std::to_string((unsigned long)ec));
        return false;
    }
    return true;
}

void browser_install_start() {
    int expect = (int)BrowserInstallStatus::Idle;
    if (!g_status.compare_exchange_strong(expect, (int)BrowserInstallStatus::Downloading)) return;
    g_cancel = false;
    g_downloaded = 0;
    g_total = 0;
    set_error("");

    std::printf("[browser] install start\n");
    std::thread([]() {
        std::wstring z2z = z2z_dir();
        CreateDirectoryW(z2z.c_str(), nullptr);
        std::wstring zip = z2z + L"\\browser_module.zip.part";
        std::wstring dir = z2z + L"\\browser";

        std::wstring url(kBrowserModuleUrl, kBrowserModuleUrl + strlen(kBrowserModuleUrl));
        if (!http_download(url, zip)) {
            std::printf("[browser] download failed\n");
            DeleteFileW(zip.c_str());
            g_status = (int)BrowserInstallStatus::Failed;
            return;
        }
        g_status = (int)BrowserInstallStatus::Extracting;
        std::printf("[browser] extract start\n");
        if (!extract_zip(zip, dir)) {
            std::printf("[browser] extract failed\n");
            g_status = (int)BrowserInstallStatus::Failed;
            DeleteFileW(zip.c_str());
            return;
        }
        DeleteFileW(zip.c_str());

        // 校验关键文件
        std::wstring exe = dir + L"\\z2z_browser.exe";
        std::wstring dll = dir + L"\\libcef.dll";
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
            set_error("verify failed: z2z_browser.exe or libcef.dll missing");
            std::printf("[browser] verify failed: z2z_browser.exe or libcef.dll missing\n");
            g_status = (int)BrowserInstallStatus::Failed;
            return;
        }
        g_done_edge = true;
        g_status = (int)BrowserInstallStatus::Done;
        std::printf("[browser] install complete\n");
    }).detach();
}

} // namespace z2z
