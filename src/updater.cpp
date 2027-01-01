#include "updater.h"
#include "version.h"
#include "settings.h"
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace z2z {

using nlohmann::json;
namespace fs = std::filesystem;

bool parse_semver(const std::string& s, int& major, int& minor, int& patch) {
    std::string v = s;
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v = v.substr(1);
    size_t cut = v.find_first_of("-+");
    if (cut != std::string::npos) v = v.substr(0, cut);
    return sscanf_s(v.c_str(), "%d.%d.%d", &major, &minor, &patch) == 3;
}

bool is_newer_version(const std::string& remote, const std::string& local) {
    int rmaj, rmin, rpat, lmaj, lmin, lpat;
    if (!parse_semver(remote, rmaj, rmin, rpat)) return false;
    if (!parse_semver(local, lmaj, lmin, lpat)) return false;
    if (rmaj != lmaj) return rmaj > lmaj;
    if (rmin != lmin) return rmin > lmin;
    return rpat > lpat;
}

static std::string trim_ascii(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool is_valid_update_mirror(const std::string& prefix) {
    const std::string p = trim_ascii(prefix);
    if (p.empty()) return false;
    if (p.rfind("http://", 0) != 0 && p.rfind("https://", 0) != 0) return false;
    return p.size() > 7;
}

std::string normalize_update_mirror(const std::string& prefix) {
    std::string p = trim_ascii(prefix);
    if (p.empty()) return {};
    if (!is_valid_update_mirror(p)) return {};
    if (p.back() != '/') p.push_back('/');
    return p;
}

static std::wstring widen_ascii(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

static bool ends_with_ci(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    const size_t off = s.size() - suffix.size();
    return _wcsicmp(s.c_str() + off, suffix.c_str()) == 0;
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
    std::printf("[updater] WinHttpOpen(AUTOMATIC_PROXY) failed err=%lu; trying IE proxy config\n",
                (unsigned long)auto_err);
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        if (ie.lpszProxy) {
            std::printf("[updater] WinHttpOpen fallback: IE static proxy\n");
            session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                  ie.lpszProxy, ie.lpszProxyBypass, 0);
        }
        if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
        if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    }
    if (!session) {
        std::printf("[updater] WinHttpOpen fallback: DEFAULT_PROXY\n");
        session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    return session;
}

static void configure_http_session(HINTERNET session, bool no_redirect) {
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);
    DWORD redirect = no_redirect ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER
                                 : WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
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

static std::wstring user_agent_wide() {
    std::wstring ua = L"ZToZ/";
    for (const char* p = kAppVersion; *p; ++p) ua.push_back((wchar_t)(unsigned char)*p);
    return ua;
}

struct RawHttp {
    DWORD status = 0;
    std::string body;
    std::string headers;
    std::string error;
};

static RawHttp http_request_raw(const wchar_t* method, const std::wstring& url,
                                const wchar_t* accept, bool no_redirect) {
    RawHttp out;
    const std::wstring ua = user_agent_wide();
    HttpHandle session(open_http_session(ua.c_str()));
    if (!session.h) {
        out.error = "WinHttpOpen failed err=" + std::to_string((unsigned long)GetLastError());
        return out;
    }
    configure_http_session(session.h, no_redirect);

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {}, extra[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        out.error = "URL parse failed";
        return out;
    }
    std::wstring full_path(path);
    if (extra[0]) full_path += extra;
    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle conn(WinHttpConnect(session.h, host, uc.nPort, 0));
    if (!conn.h) {
        out.error = "WinHttpConnect failed err=" + std::to_string((unsigned long)GetLastError());
        return out;
    }
    HttpHandle req(WinHttpOpenRequest(conn.h, method, full_path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req.h) {
        out.error = "WinHttpOpenRequest failed err=" + std::to_string((unsigned long)GetLastError());
        return out;
    }
    if (accept && accept[0]) {
        std::wstring h = L"Accept: "; h += accept; h += L"\r\n";
        WinHttpAddRequestHeaders(req.h, h.c_str(), (DWORD)-1,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        out.error = "WinHttpSend/Receive failed err=" + std::to_string((unsigned long)GetLastError());
        return out;
    }
    DWORD status = 0, sz = sizeof(status);
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        out.error = "WinHttpQueryHeaders(status) failed err=" + std::to_string((unsigned long)GetLastError());
        return out;
    }
    out.status = status;

    DWORD header_size = 0;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        nullptr, &header_size, WINHTTP_NO_HEADER_INDEX);
    if (header_size > 0) {
        std::wstring raw(header_size / sizeof(wchar_t) + 1, L'\0');
        if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                raw.data(), &header_size, WINHTTP_NO_HEADER_INDEX)) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, raw.data(), -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                std::string h((size_t)n, '\0');
                WideCharToMultiByte(CP_UTF8, 0, raw.data(), -1, h.data(), n, nullptr, nullptr);
                if (!h.empty() && h.back() == '\0') h.pop_back();
                out.headers = std::move(h);
            }
        }
    }

    if (method && _wcsicmp(method, L"HEAD") == 0) return out;
    std::string body;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) {
            out.error = "WinHttpQueryDataAvailable failed err=" + std::to_string((unsigned long)GetLastError());
            return out;
        }
        if (avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), avail, &read) || read == 0) {
            out.error = "WinHttpReadData failed err=" + std::to_string((unsigned long)GetLastError());
            return out;
        }
        body.append(buf.data(), read);
    }
    out.body = std::move(body);
    return out;
}

static std::string header_value(const std::string& raw, const char* name) {
    const std::string needle = std::string(name) + ":";
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find("\r\n", pos);
        if (end == std::string::npos) end = raw.size();
        std::string line = raw.substr(pos, end - pos);
        if (line.size() >= needle.size()) {
            bool match = true;
            for (size_t i = 0; i < needle.size(); ++i) {
                const unsigned char a = (unsigned char)line[i];
                const unsigned char b = (unsigned char)needle[i];
                if (std::tolower(a) != std::tolower(b)) { match = false; break; }
            }
            if (match) return trim_ascii(line.substr(needle.size()));
        }
        if (end == raw.size()) break;
        pos = end + 2;
    }
    return {};
}

static std::string extract_tag_from_location(const std::string& location) {
    const std::string key = "/releases/tag/";
    const size_t p = location.find(key);
    if (p == std::string::npos) return {};
    std::string tag = location.substr(p + key.size());
    const size_t cut = tag.find_first_of("/?#");
    if (cut != std::string::npos) tag.resize(cut);
    return trim_ascii(tag);
}

static std::string asset_url(const json& release, const std::string& tag, bool sha) {
    std::string exact, other, sha_url;
    if (release.contains("assets") && release["assets"].is_array()) {
        for (const auto& a : release["assets"]) {
            if (!a.is_object()) continue;
            const std::string name = a.value("name", "");
            const std::string url = a.value("browser_download_url", "");
            if (name == "SHA256SUMS.txt") sha_url = url;
            if (name == "ZToZ-" + tag + "-win64.zip") exact = url;
            else if (name.size() > 4 && name.substr(name.size() - 4) == ".zip" &&
                     name.find("win64") != std::string::npos &&
                     name.find("browser") == std::string::npos &&
                     name.find("vcam") == std::string::npos) other = url;
        }
    }
    if (sha) return sha_url;
    return !exact.empty() ? exact : other;
}

static std::string fallback_base_url(const std::string& tag) {
    return "https://github.com/" + std::string(kGithubRepo) + "/releases/download/" + tag + "/";
}

void check_for_updates_async(std::shared_ptr<UpdateInfo> result,
                             const std::string& local_version,
                             const std::string& ignored_version,
                             bool manual) {
    if (!result) return;
    {
        std::lock_guard<std::mutex> lk(result->mtx);
        if (result->checking) return;
        result->checking = true;
        result->checked = false;
        result->available = false;
        result->error_msg.clear();
        result->latest_version.clear();
        result->version.clear();
        result->download_url.clear();
        result->sha256_url.clear();
        result->download_failed = false;
        result->download_error.clear();
    }

    std::thread([result, local_version, ignored_version, manual]() {
        const std::string api_url =
            "https://api.github.com/repos/" + std::string(kGithubRepo) + "/releases/latest";
        RawHttp api = http_request_raw(L"GET", widen_ascii(api_url),
                                       L"application/vnd.github+json", false);
        std::printf("[updater] API HTTP %lu\n", (unsigned long)api.status);

        std::string tag, body, html, download, sha;
        bool api_ok = api.status == 200 && api.error.empty();
        if (api_ok) {
            try {
                const json j = json::parse(api.body);
                if (j.is_object()) {
                    tag = j.value("tag_name", "");
                    body = j.value("body", "");
                    html = j.value("html_url", "");
                    download = asset_url(j, tag, false);
                    sha = asset_url(j, tag, true);
                } else {
                    api_ok = false;
                }
            } catch (...) {
                api_ok = false;
            }
        }

        if (!api_ok) {
            const std::string latest_url =
                "https://github.com/" + std::string(kGithubRepo) + "/releases/latest";
            std::printf("[updater] API HTTP %lu, fallback redirect -> %s\n",
                        (unsigned long)api.status, latest_url.c_str());
            RawHttp head = http_request_raw(L"HEAD", widen_ascii(latest_url), L"*/*", true);
            if (head.status == 405 || head.status == 400 || head.status == 404 || head.status == 403) {
                head = http_request_raw(L"GET", widen_ascii(latest_url), L"*/*", true);
            }
            const std::string location = header_value(head.headers, "Location");
            tag = extract_tag_from_location(location);
            if (tag.empty()) {
                std::lock_guard<std::mutex> lk(result->mtx);
                result->checked = true;
                result->checking = false;
                result->error_msg = api.error.empty() ? ("HTTP " + std::to_string((unsigned long)api.status))
                                                      : api.error;
                return;
            }
            html = "https://github.com/" + std::string(kGithubRepo) + "/releases/tag/" + tag;
        }

        if (tag.empty()) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            result->checking = false;
            result->error_msg = "no valid release";
            return;
        }
        if (download.empty()) download = fallback_base_url(tag) + "ZToZ-" + tag + "-win64.zip";
        if (sha.empty()) sha = fallback_base_url(tag) + "SHA256SUMS.txt";
        if (html.empty()) html = "https://github.com/" + std::string(kGithubRepo) + "/releases/tag/" + tag;

        const bool newer = is_newer_version(tag, local_version);
        bool ignored = false;
        int a, b, c, d, e, f;
        if (parse_semver(tag, a, b, c) && parse_semver(ignored_version, d, e, f) &&
            a == d && b == e && c == f) ignored = true;

        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->latest_version = tag;
            result->checked = true;
            result->checking = false;
            if (newer && (manual || !ignored)) {
                result->version = tag;
                result->html_url = html;
                result->body = body;
                result->download_url = download;
                result->sha256_url = sha;
                result->available = true;
            }
        }
    }).detach();
}

static std::string sha256_file(const fs::path& path) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    DWORD hash_len = 0, cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_len, sizeof(hash_len), &cb, 0) < 0 ||
        hash_len == 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }
    std::vector<unsigned char> buf(64 * 1024);
    while (f) {
        f.read((char*)buf.data(), (std::streamsize)buf.size());
        const std::streamsize n = f.gcount();
        if (n > 0 && BCryptHashData(hash, (PUCHAR)buf.data(), (ULONG)n, 0) < 0) {
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(alg, 0);
            return {};
        }
    }
    std::vector<unsigned char> digest(hash_len);
    const bool ok = BCryptFinishHash(hash, digest.data(), hash_len, 0) >= 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};
    static const char* hex = "0123456789abcdef";
    std::string result;
    result.reserve(hash_len * 2);
    for (unsigned char c : digest) {
        result.push_back(hex[(c >> 4) & 0x0F]);
        result.push_back(hex[c & 0x0F]);
    }
    return result;
}

static bool fetch_expected_sha(const std::string& sha_url, const std::string& filename,
                               std::string& out_hash) {
    if (sha_url.empty() || filename.empty()) return false;
    RawHttp r = http_request_raw(L"GET", widen_ascii(sha_url), L"*/*", false);
    if (r.status != 200 || !r.error.empty()) return false;
    std::istringstream iss(r.body);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.find(filename) == std::string::npos) continue;
        std::string t = trim_ascii(line);
        if (t.size() < 64) continue;
        std::string h = t.substr(0, 64);
        bool hex = true;
        for (char c : h) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                hex = false; break;
            }
        }
        if (!hex) continue;
        for (char& c : h) if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
        out_hash = h;
        return true;
    }
    return false;
}

static void set_download_error(const std::shared_ptr<UpdateInfo>& info, const std::string& msg) {
    std::lock_guard<std::mutex> lk(info->mtx);
    info->downloading = false;
    info->download_failed = true;
    info->download_done = false;
    info->download_error = msg;
    info->download_status = msg;
}

static bool download_file(const std::string& url, const fs::path& path,
                          const std::shared_ptr<UpdateInfo>& info, std::string& error) {
    const std::wstring wuri = wide_from_utf8(url);
    const std::wstring ua = user_agent_wide();
    HttpHandle session(open_http_session(ua.c_str()));
    if (!session.h) { error = "WinHttpOpen failed"; return false; }
    configure_http_session(session.h, false);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, wpath[2048] = {}, extra[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = wpath; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wuri.c_str(), 0, 0, &uc)) { error = "URL parse failed"; return false; }
    std::wstring full_path(wpath);
    if (extra[0]) full_path += extra;
    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle conn(WinHttpConnect(session.h, host, uc.nPort, 0));
    if (!conn.h) { error = "WinHttpConnect failed"; return false; }
    HttpHandle req(WinHttpOpenRequest(conn.h, L"GET", full_path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req.h) { error = "WinHttpOpenRequest failed"; return false; }
    WinHttpAddRequestHeaders(req.h, L"Accept: */*\r\n", (DWORD)-1,
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        error = "WinHttpSend/Receive failed"; return false;
    }
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) { error = "HTTP " + std::to_string((unsigned long)status); return false; }
    DWORD total32 = 0, total_sz = sizeof(total32);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &total32, &total_sz, WINHTTP_NO_HEADER_INDEX);
    const uint64_t total = (uint64_t)total32;
    {
        std::lock_guard<std::mutex> lk(info->mtx);
        info->total = total;
        info->downloaded = 0;
        info->download_status = "正在下载更新...";
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) { error = "无法写入 _update_staging/update.zip"; return false; }
    uint64_t downloaded = 0;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(info->mtx);
            if (info->cancel_requested) { error = "cancelled"; return false; }
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) { error = "WinHttpQueryDataAvailable failed"; return false; }
        if (avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), avail, &read) || read == 0) {
            error = "WinHttpReadData failed"; return false;
        }
        out.write(buf.data(), (std::streamsize)read);
        downloaded += read;
        {
            std::lock_guard<std::mutex> lk(info->mtx);
            info->downloaded = downloaded;
            if (total > 0) {
                char pct[64];
                std::snprintf(pct, sizeof(pct), "正在下载更新... %.1f%%",
                              (double)downloaded * 100.0 / (double)total);
                info->download_status = pct;
            }
        }
    }
    out.flush();
    if (!out.good()) { error = "写入 update.zip 失败"; return false; }
    return true;
}

static bool run_tar_extract(const fs::path& staging, std::string& error) {
    const std::wstring payload = (staging / L"payload").wstring();
    CreateDirectoryW(payload.c_str(), nullptr);
    std::wstring cmd = L"tar.exe -xf update.zip -C payload";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, staging.c_str(), &si, &pi)) {
        error = "启动系统 tar.exe 失败";
        return false;
    }
    const DWORD wait = WaitForSingleObject(pi.hProcess, 300000);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        error = "tar.exe 解压超时";
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (wait == WAIT_TIMEOUT) return false;
    if (exit_code != 0) { error = "tar.exe 解压失败，exit=" + std::to_string((unsigned long)exit_code); return false; }
    return true;
}

static fs::path locate_payload_root(const fs::path& payload, std::string& error) {
    if (fs::exists(payload / L"z2z_render.exe")) return payload;
    fs::path found;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(payload, ec)) {
        if (!e.is_directory()) continue;
        if (fs::exists(e.path() / L"z2z_render.exe")) {
            if (!found.empty()) { error = "payload 中存在多个可能的根目录"; return {}; }
            found = e.path();
        }
    }
    if (found.empty()) error = "update.zip 中找不到 z2z_render.exe";
    return found;
}

static bool is_protected_rel(const fs::path& rel) {
    const std::wstring name = rel.filename().wstring();
    const std::wstring ext = rel.extension().wstring();
    if (rel.parent_path().empty()) {
        if (_wcsicmp(name.c_str(), L"config.json") == 0 ||
            _wcsicmp(name.c_str(), L"imgui.ini") == 0 ||
            _wcsicmp(name.c_str(), L"z2z_latest.log") == 0) return true;
        if (_wcsicmp(ext.c_str(), L".z2z") == 0 || _wcsicmp(ext.c_str(), L".bak") == 0) return true;
    }
    for (const auto& part : rel) {
        if (_wcsicmp(part.wstring().c_str(), L"plugins") == 0) {
            if (_wcsicmp(name.c_str(), L"auth.dat") == 0 ||
                _wcsicmp(name.c_str(), L"config.json") == 0) return true;
        }
    }
    return false;
}

struct ApplyOp {
    fs::path dst;
    fs::path backup;
    bool had_old = false;
    bool installed = false;
};

static void rollback_apply(std::vector<ApplyOp>& ops) {
    for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
        std::error_code ec;
        if (it->installed) fs::remove(it->dst, ec);
        if (it->had_old) {
            ec.clear();
            fs::rename(it->backup, it->dst, ec);
        }
    }
}

static bool apply_payload(const fs::path& src_root, const fs::path& dst_root, std::string& error) {
    std::vector<ApplyOp> ops;
    try {
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(
                 src_root, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_regular_file()) continue;
            const fs::path rel = fs::relative(entry.path(), src_root, ec);
            if (ec || rel.empty()) continue;
            if (is_protected_rel(rel)) continue;
            const fs::path dst = dst_root / rel;
            fs::create_directories(dst.parent_path(), ec);
            if (ec) { error = "创建目录失败: " + dst.parent_path().string(); rollback_apply(ops); return false; }

            ApplyOp op;
            op.dst = dst;
            op.backup = dst;
            op.backup += L".z2z_old";
            op.had_old = fs::exists(dst, ec);
            if (op.had_old) {
                if (fs::exists(op.backup, ec)) fs::remove(op.backup, ec);
                ec.clear();
                fs::rename(dst, op.backup, ec);
                if (ec) { error = "备份旧文件失败: " + dst.string(); rollback_apply(ops); return false; }
            }
            ec.clear();
            fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                error = "替换文件失败: " + dst.string();
                if (op.had_old) {
                    std::error_code ce;
                    fs::remove(dst, ce);
                    fs::rename(op.backup, dst, ce);
                }
                rollback_apply(ops);
                return false;
            }
            op.installed = true;
            ops.push_back(std::move(op));
        }
    } catch (const std::exception& e) {
        error = e.what();
        rollback_apply(ops);
        return false;
    }
    return true;
}

static bool launch_program(const fs::path& exe, const std::wstring& args, const fs::path& cwd) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    if (!args.empty()) { cmd += L" "; cmd += args; }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, cwd.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int run_update_apply_cli(int argc, wchar_t** argv) {
    int pid = 0;
    std::wstring src, dst;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--pid") == 0 && i + 1 < argc) pid = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--src") == 0 && i + 1 < argc) src = argv[++i];
        else if (wcscmp(argv[i], L"--dst") == 0 && i + 1 < argc) dst = argv[++i];
    }
    if (src.empty() || dst.empty()) {
        MessageBoxW(nullptr, L"更新参数不完整。", L"ZToZ 更新", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (pid > 0) {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        if (h) {
            const DWORD w = WaitForSingleObject(h, 15000);
            CloseHandle(h);
            if (w == WAIT_TIMEOUT) {
                MessageBoxW(nullptr, L"等待旧版 ZToZ 退出超时，更新已安全中止。", L"ZToZ 更新",
                            MB_OK | MB_ICONERROR);
                return 1;
            }
        }
    }
    std::string error;
    if (!apply_payload(fs::path(src), fs::path(dst), error)) {
        std::wstring msg = L"更新替换失败，已回滚：\n";
        msg += wide_from_utf8(error);
        MessageBoxW(nullptr, msg.c_str(), L"ZToZ 更新", MB_OK | MB_ICONERROR);
        const fs::path old_exe = fs::path(dst) / L"z2z_render.exe";
        if (fs::exists(old_exe)) launch_program(old_exe, L"", fs::path(dst));
        return 1;
    }
    const fs::path new_exe = fs::path(dst) / L"z2z_render.exe";
    launch_program(new_exe, L"--cleanup-update", fs::path(dst));
    return 0;
}

void run_update_cleanup_cli() {
    const fs::path base = fs::path(exe_dir());
    for (int attempt = 0; attempt < 12; ++attempt) {
        std::error_code ec;
        fs::remove_all(base / L"_update_staging", ec);
        if (!ec || !fs::exists(base / L"_update_staging")) break;
        Sleep(250);
    }
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(
             base, fs::directory_options::skip_permission_denied, ec)) {
        if (!entry.is_regular_file()) continue;
        if (!ends_with_ci(entry.path().filename().wstring(), L".z2z_old")) continue;
        std::error_code re;
        fs::remove(entry.path(), re);
    }
}

void start_update_download(std::shared_ptr<UpdateInfo> result,
                           const std::string& mirror_prefix,
                           bool outputs_active) {
    if (!result) return;
    std::string download_url, sha_url;
    {
        std::lock_guard<std::mutex> lk(result->mtx);
        if (result->downloading || result->update_ready) return;
        if (outputs_active) {
            result->downloading = false;
            result->download_failed = true;
            result->download_done = false;
            result->download_error = "录制/回放/推流/虚拟摄像机正在运行，请先停止输出再更新";
            result->download_status = result->download_error;
            return;
        }
        download_url = result->download_url;
        sha_url = result->sha256_url;
        if (download_url.empty()) {
            result->download_failed = true;
            result->download_error = "缺少更新下载地址，请重新检查更新";
            result->download_status = result->download_error;
            return;
        }
        result->downloading = true;
        result->download_done = false;
        result->download_failed = false;
        result->update_ready = false;
        result->restart_requested = false;
        result->cancel_requested = false;
        result->downloaded = 0;
        result->total = 0;
        result->download_error.clear();
        result->download_status = "准备下载更新...";
    }

    const std::string mirror = normalize_update_mirror(mirror_prefix);
    std::thread([result, download_url, sha_url, mirror]() {
        const fs::path base = fs::path(exe_dir());
        const fs::path staging = base / L"_update_staging";
        std::error_code ec;
        fs::remove_all(staging, ec);
        fs::create_directories(staging, ec);
        if (ec) { set_download_error(result, "无法创建 _update_staging 目录"); return; }

        const fs::path probe = staging / L"write_test.tmp";
        {
            std::ofstream f(probe, std::ios::binary | std::ios::trunc);
            if (!f) {
                set_download_error(result, "当前目录无写入权限，请使用手动下载或以管理员身份运行");
                return;
            }
        }
        fs::remove(probe, ec);

        std::vector<std::string> urls;
        if (!mirror.empty()) urls.push_back(mirror + download_url);
        urls.push_back(download_url);
        const fs::path zip = staging / L"update.zip";
        std::string download_error;
        bool downloaded = false;
        for (const auto& url : urls) {
            std::printf("[updater] download try: %s\n", url.c_str());
            if (download_file(url, zip, result, download_error)) {
                downloaded = true;
                break;
            }
            fs::remove(zip, ec);
            {
                std::lock_guard<std::mutex> lk(result->mtx);
                if (result->cancel_requested) break;
            }
        }
        if (!downloaded) {
            bool cancelled = false;
            { std::lock_guard<std::mutex> lk(result->mtx); cancelled = result->cancel_requested; }
            fs::remove(zip, ec);
            if (cancelled) {
                std::lock_guard<std::mutex> lk(result->mtx);
                result->downloading = false;
                result->download_failed = false;
                result->download_done = false;
                result->cancel_requested = false;
                result->download_status = "已取消更新";
                return;
            }
            set_download_error(result, download_error.empty() ? "下载失败" : download_error);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->download_status = "正在校验 SHA256...";
        }
        const size_t slash = download_url.find_last_of('/');
        const std::string filename = slash == std::string::npos ? download_url : download_url.substr(slash + 1);
        std::string expected_sha;
        const bool has_sha = fetch_expected_sha(sha_url, filename, expected_sha);
        if (has_sha) {
            const std::string actual = sha256_file(zip);
            if (actual.empty() || actual != expected_sha) {
                fs::remove(zip, ec);
                set_download_error(result, "SHA256 校验失败，已删除更新包");
                return;
            }
            std::printf("[updater] SHA256 OK %s\n", actual.c_str());
        } else {
            std::ifstream f(zip, std::ios::binary);
            char sig[4] = {};
            f.read(sig, 4);
            if (f.gcount() != 4 || sig[0] != 'P' || sig[1] != 'K' || sig[2] != 3 || sig[3] != 4) {
                fs::remove(zip, ec);
                set_download_error(result, "更新包不是有效 ZIP，已拒绝");
                return;
            }
            std::printf("[updater] SHA256SUMS.txt unavailable; zip header check passed\n");
        }

        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->download_status = "正在解压更新包...";
        }
        std::string extract_error;
        if (!run_tar_extract(staging, extract_error)) {
            set_download_error(result, extract_error);
            return;
        }
        const fs::path payload = staging / L"payload";
        std::string locate_error;
        const fs::path src = locate_payload_root(payload, locate_error);
        if (src.empty()) { set_download_error(result, locate_error); return; }

        const fs::path updater = staging / L"z2z_updater.exe";
        wchar_t self[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        fs::remove(updater, ec);
        if (!CopyFileW(self, updater.c_str(), FALSE)) {
            set_download_error(result, "复制自更新程序失败");
            return;
        }
        const std::wstring args =
            L"--apply-update --pid " + std::to_wstring((unsigned long)GetCurrentProcessId()) +
            L" --src \"" + src.wstring() + L"\" --dst \"" + base.wstring() + L"\"";
        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->download_status = "正在交接自动更新...";
        }
        if (!launch_program(updater, args, base)) {
            set_download_error(result, "启动自更新程序失败");
            return;
        }
        std::lock_guard<std::mutex> lk(result->mtx);
        result->downloading = false;
        result->download_done = true;
        result->update_ready = true;
        result->restart_requested = true;
        result->download_status = "更新已就绪，正在重启...";
    }).detach();
}

void cancel_update_download(const std::shared_ptr<UpdateInfo>& result) {
    if (!result) return;
    std::lock_guard<std::mutex> lk(result->mtx);
    if (result->downloading) result->cancel_requested = true;
}

} // namespace z2z
