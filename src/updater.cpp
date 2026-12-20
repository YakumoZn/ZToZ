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

// WinHTTP HTTPS GET：走系统代理/PAC、超时 10s；非 200 时把状态码/原因写入 out_error
static bool http_get(const std::wstring& url, std::string& out_body, std::string& out_error) {
    HINTERNET session = WinHttpOpen(L"ZToZ", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"ZToZ", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) { out_error = "WinHttpOpen failed"; return false; }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {}, extra[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;

    bool ok = false;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        out_error = "URL parse failed";
    } else {
        // 拼合 lpszUrlPath 与 lpszExtraInfo（?per_page=20 等查询参数），避免被截断丢弃
        std::wstring full_path(path);
        if (extra[0]) full_path += extra;

        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
        if (!conn) {
            out_error = "connect failed";
        } else {
            HINTERNET req = WinHttpOpenRequest(conn, L"GET", full_path.c_str(), nullptr,
                                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (!req) {
                out_error = "open request failed";
            } else {
                std::string ver_str(kAppVersion);
                std::wstring ua = L"User-Agent: ZToZ/" + std::wstring(ver_str.begin(), ver_str.end()) + L"\r\n";
                WinHttpAddRequestHeaders(req, ua.c_str(), (DWORD)ua.size(),
                                         WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                WinHttpAddRequestHeaders(req, L"Accept: application/vnd.github+json\r\n", (DWORD)-1,
                                         WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

                DWORD t = 10000;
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
                    } else {
                        out_error = "HTTP " + std::to_string(status);
                    }
                } else {
                    out_error = "request failed (timeout/network)";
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
                             const std::string& ignored_version,
                             bool manual) {
    {
        std::lock_guard<std::mutex> lk(result->mtx);
        if (result->checking) return;   // 防并发重入
        result->checking = true;
        result->checked = false;
        result->available = false;
        result->error_msg.clear();
        result->latest_version.clear();
    }

    std::thread([result, local_version, ignored_version, manual]() {
        // 拉 Release 列表（按语义化版本选最高，自动忽略 browser-cef158 等扩展包 tag）
        std::string url = "https://api.github.com/repos/" + std::string(kGithubRepo) + "/releases?per_page=20";
        std::wstring wurl(url.begin(), url.end());

        std::string body, err;
        if (!http_get(wurl, body, err)) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            result->checking = false;
            result->error_msg = err;
            return;
        }

        json j;
        try { j = json::parse(body); }
        catch (...) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            result->checking = false;
            result->error_msg = "invalid JSON response";
            return;
        }

        if (!j.is_array()) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            result->checking = false;
            result->error_msg = "unexpected response";
            return;
        }

        // 遍历：跳过 draft / prerelease / 非语义化 tag，选出版本号最高者
        std::string best_tag, best_url, best_body;
        int bmaj = 0, bmin = 0, bpat = 0;
        bool found = false;
        for (auto& rel : j) {
            if (!rel.is_object()) continue;
            if (rel.value("draft", false)) continue;
            if (rel.value("prerelease", false)) continue;
            std::string tag = rel.value("tag_name", "");
            int ma, mi, pa;
            if (!parse_semver(tag, ma, mi, pa)) continue;
            bool higher = !found || ma > bmaj || (ma == bmaj && mi > bmin) || (ma == bmaj && mi == bmin && pa > bpat);
            if (higher) {
                best_tag = tag;
                best_url = rel.value("html_url", "");
                best_body = rel.value("body", "");
                bmaj = ma; bmin = mi; bpat = pa;
                found = true;
            }
        }

        if (!found) {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->checked = true;
            result->checking = false;
            result->error_msg = "no valid release";
            return;
        }

        bool newer = is_newer_version(best_tag, local_version);
        bool ignored = false;
        int a, b, c, d, e, f;
        if (parse_semver(best_tag, a, b, c) && parse_semver(ignored_version, d, e, f)
            && a == d && b == e && c == f) ignored = true;

        {
            std::lock_guard<std::mutex> lk(result->mtx);
            result->latest_version = best_tag;
            result->checked = true;
            result->checking = false;
            if (newer && (manual || !ignored)) {
                result->version = best_tag;
                result->html_url = best_url;
                result->body = best_body;
                result->available = true;
            }
        }
    }).detach();
}

} // namespace z2z
