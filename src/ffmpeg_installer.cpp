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

// WinHTTP 下载到 out_path（AUTOMATIC_PROXY 兼容系统代理/PAC），返回字节数或 -1
static long long http_download(const std::wstring& url, const std::wstring& out_path) {
    HINTERNET session = WinHttpOpen(L"ZToZ/0.3.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return -1;
    wchar_t host[256] = {}, path[1024] = {};
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { WinHttpCloseHandle(session); return -1; }
    HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : nullptr;
    if (!req) { if (conn) WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return -1; }
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return -1;
    }
    // 总字节
    long long total = -1;
    DWORD sz = sizeof(total);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &total, &sz, WINHTTP_NO_HEADER_INDEX);

    HANDLE f = CreateFileW(out_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return -1;
    }
    long long got = 0;
    char buf[64 * 1024];
    while (!g_cancel) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) break;
        if (avail == 0) break;
        DWORD to_read = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
        DWORD read = 0;
        if (!WinHttpReadData(req, buf, to_read, &read) || read == 0) break;
        DWORD written = 0;
        WriteFile(f, buf, read, &written, nullptr);
        got += written;
        set_state(1, got, total, "");
    }
    CloseHandle(f);
    WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
    if (g_cancel) { DeleteFileW(out_path.c_str()); set_state(5, got, total, ""); return -1; }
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

    set_state(1, 0, -1, "");
    long long got = http_download(kFfmpegUrl, zip);
    if (g_cancel) { g_running = false; return; }
    if (got < 0) { set_state(4, 0, -1, "download failed"); g_running = false; return; }

    set_state(2, got, got, "");
    // tar.exe -xf 解压
    std::wstring cmd = L"tar.exe -xf \"" + zip + L"\" -C \"" + tmp + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    }
    std::wstring found = find_ffmpeg_exe_recursive(tmp);
    if (!found.empty()) {
        std::wstring dest = dir + L"\\ffmpeg.exe";
        MoveFileExW(found.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING);
        set_state(3, got, got, "");
    } else {
        set_state(4, got, got, "ffmpeg.exe not found in archive");
    }
    // 清理
    DeleteFileW(zip.c_str());
    // 删 tmp 树（简单递归）
    std::wstring rd = L"cmd.exe /c rmdir /s /q \"" + tmp + L"\"";
    STARTUPINFOW si2{}; si2.cb = sizeof(si2);
    PROCESS_INFORMATION pi2{};
    if (CreateProcessW(nullptr, &rd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si2, &pi2)) {
        WaitForSingleObject(pi2.hProcess, INFINITE);
        CloseHandle(pi2.hProcess); CloseHandle(pi2.hThread);
    }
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
