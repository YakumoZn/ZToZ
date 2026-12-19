#pragma once
#include <string>
#include <memory>
#include <mutex>

namespace z2z {

struct UpdateInfo {
    mutable std::mutex mtx;
    bool available = false;   // 是否有可用更新
    bool checked = false;     // 是否已检查完成
    std::string version;      // tag_name（可能含前导 v）
    std::string html_url;
    std::string body;

    // 线程安全快照读取
    void snapshot(bool& avail, bool& chk, std::string& ver, std::string& url, std::string& b) const {
        std::lock_guard<std::mutex> lk(mtx);
        avail = available; chk = checked; ver = version; url = html_url; b = body;
    }
};

// 解析 SemVer：剥离前导 v/V 与 -/+ 后缀 → (major, minor, patch)；失败返回 false
bool parse_semver(const std::string& s, int& major, int& minor, int& patch);

// 严格比较：仅 remote > local 时返回 true
bool is_newer_version(const std::string& remote, const std::string& local);

// 异步检查更新（后台线程 detach，结果写入 result；全程静默容错）
void check_for_updates_async(std::shared_ptr<UpdateInfo> result,
                             const std::string& local_version,
                             const std::string& ignored_version);

} // namespace z2z
