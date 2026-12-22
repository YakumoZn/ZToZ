#define NOMINMAX
#include "browser_installer.h"
#include <windows.h>
#include <winhttp.h>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdio>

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

// WinHTTP 流式下载到 out_path（跟随重定向，实时更新进度，支持取消）
static bool http_download(const std::wstring& url, const std::wstring& out_path) {
    HINTERNET session = WinHttpOpen(L"ZToZ/0.3.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { set_error("WinHttpOpen"); return false; }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;

    bool ok = false;
    if (WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
        if (conn) {
            HINTERNET req = WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (req) {
                // 跟随重定向
                DWORD pol = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
                WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &pol, sizeof(pol));
                DWORD t = 30000;
                WinHttpSetTimeouts(req, t, t, t, t);
                if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
                    && WinHttpReceiveResponse(req, nullptr)) {
                    DWORD status = 0, sz = sizeof(status);
                    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                    if (status == 200) {
                        DWORD cl = 0, csz = sizeof(cl);
                        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                                WINHTTP_HEADER_NAME_BY_INDEX, &cl, &csz, WINHTTP_NO_HEADER_INDEX))
                            g_total = cl;
                        FILE* f = _wfopen(out_path.c_str(), L"wb");
                        if (f) {
                            std::vector<char> buf(64 * 1024);
                            ok = true;
                            while (!g_cancel) {
                                DWORD avail = 0;
                                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                                DWORD read = 0;
                                if (!WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &read) || read == 0) { ok = false; break; }
                                fwrite(buf.data(), 1, read, f);
                                g_downloaded += read;
                            }
                            fclose(f);
                            if (g_cancel) { ok = false; set_error("cancelled"); }
                        } else { set_error("open file"); }
                    } else { set_error("HTTP " + std::to_string(status)); }
                } else { set_error("request"); }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
    } else { set_error("url"); }
    WinHttpCloseHandle(session);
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
        set_error("tar.exe");
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0; GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return ec == 0;
}

void browser_install_start() {
    int expect = (int)BrowserInstallStatus::Idle;
    if (!g_status.compare_exchange_strong(expect, (int)BrowserInstallStatus::Downloading)) return;
    g_cancel = false;
    g_downloaded = 0;
    g_total = 0;
    set_error("");

    std::thread([]() {
        std::wstring z2z = z2z_dir();
        CreateDirectoryW(z2z.c_str(), nullptr);
        std::wstring zip = z2z + L"\\browser_module.zip.part";
        std::wstring dir = z2z + L"\\browser";

        std::wstring url(kBrowserModuleUrl, kBrowserModuleUrl + strlen(kBrowserModuleUrl));
        if (!http_download(url, zip)) {
            g_status = (int)BrowserInstallStatus::Failed;
            return;
        }
        g_status = (int)BrowserInstallStatus::Extracting;
        if (!extract_zip(zip, dir)) {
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
            set_error("verify failed");
            g_status = (int)BrowserInstallStatus::Failed;
            return;
        }
        g_done_edge = true;
        g_status = (int)BrowserInstallStatus::Done;
    }).detach();
}

} // namespace z2z
