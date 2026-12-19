#include "updater.h"
#include "version.h"
#include <windows.h>
#include <winhttp.h>
#include <nlohmann/json.hpp>
#include <thread>
#include <vector>
#include <cstdio>

#pragma comment(lib, "winhttp.lib")

namespace z2z {

using nlohmann::json;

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

// WinHTTP HTTPS GET（超时 4 秒）；非 200 / 断网 / 超时均返回 false
static bool http_get(const std::wstring& url, std::string& out_body) {
    HINTERNET session = WinHttpOpen(L"ZToZ", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;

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
                std::string ver_str(kAppVersion);
                std::wstring ua = L"ZToZ/" + std::wstring(ver_str.begin(), ver_str.end());
                WinHttpAddRequestHeaders(req, ua.c_str(), (DWORD)ua.size(), WINHTTP_ADDREQ_FLAG_ADD);
                WinHttpAddRequestHeaders(req, L"Accept: application/vnd.github+json\r\n", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);

                DWORD t = 4000;
                WinHttpSetTimeouts(req, t, t, t, t);
                if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
                    && WinHttpReceiveResponse(req, nullptr)) {
                    DWORD status = 0, sz = sizeof(status);
                    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                    if (status == 200) {
                        std::string body;
                        DWORD avail = 0;
                        while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                            std::vector<char> buf(avail);
                            DWORD read = 0;
                            if (!WinHttpReadData(req, buf.data(), avail, &read) || read == 0) break;
                            body.append(buf.data(), read);
                        }
                        out_body = body;
                        ok = true;
                    }
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
    }
    WinHttpCloseHandle(session);
    return ok;
}

void check_for_updates_async(std::shared_ptr<UpdateInfo> result,
                             const std::string& local_version,
                             const std::string& ignored_version) {
    std::thread([result, local_version, ignored_version]() {
        // 静默：任何失败/无更新都不弹错误
        std::string url = "https://api.github.com/repos/" + std::string(kGithubRepo) + "/releases/latest";
        std::wstring wurl(url.begin(), url.end());

        std::string body;
        if (!http_get(wurl, body)) {   // 404 / 断网 / 超时 / 非 200
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            return;
        }

        json j;
        try { j = json::parse(body); }
        catch (...) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            return;
        }

        if (j.value("draft", false) || j.value("prerelease", false)) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            return;
        }

        std::string tag = j.value("tag_name", "");
        if (!is_newer_version(tag, local_version)) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            return;
        }

        // 用户已跳过该版本则不再提示
        int a, b, c, d, e, f;
        if (parse_semver(tag, a, b, c) && parse_semver(ignored_version, d, e, f)
            && a == d && b == e && c == f) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            return;
        }

        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->version = tag;
            result->html_url = j.value("html_url", "");
            result->body = j.value("body", "");
            result->available = true;
            result->checked = true;
        }
    }).detach();
}

} // namespace z2z
