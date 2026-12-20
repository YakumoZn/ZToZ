#pragma once
#include <string>
#include <memory>
#include <mutex>

namespace z2z {

struct UpdateInfo {
    mutable std::mutex mtx;
    bool checking = false;       // 正在检查（防并发重入）
    bool checked = false;        // 是否已检查完成
    bool available = false;      // 是否有可用更新
    std::string version;         // 可用更新的 tag（可能含前导 v）
    std::string latest_version;  // 远端最高版本（即使已是最新也记录）
    std::string html_url;
    std::string body;
    std::string error_msg;       // 失败简明原因（网络/HTTP 状态码/JSON 解析等）

    // 线程安全快照（一次性拷贝，供 UI 读取）
    struct State {
        bool checking = false;
        bool checked = false;
        bool available = false;
        std::string version;
        std::string latest_version;
        std::string html_url;
        std::string body;
        std::string error_msg;
    };
    State snapshot() const {
        std::lock_guard<std::mutex> lk(mtx);
        State s;
        s.checking = checking; s.checked = checked; s.available = available;
        s.version = version; s.latest_version = latest_version;
        s.html_url = html_url; s.body = body; s.error_msg = error_msg;
        return s;
    }
};

// 解析 SemVer：剥离前导 v/V 与 -/+ 后缀 → (major, minor, patch)；失败返回 false
bool parse_semver(const std::string& s, int& major, int& minor, int& patch);

// 严格比较：仅 remote > local 时返回 true
bool is_newer_version(const std::string& remote, const std::string& local);

// 异步检查更新（后台线程 detach，结果写入 result）
// manual == false：自动启动检查，静默容错，遵守 ignored_version；
// manual == true ：手动检查，无视 ignored_version，成功/失败均写入 UpdateInfo 供 UI 展示。
void check_for_updates_async(std::shared_ptr<UpdateInfo> result,
                             const std::string& local_version,
                             const std::string& ignored_version,
                             bool manual = false);

} // namespace z2z
