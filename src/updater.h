#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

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
    std::string download_url;
    std::string sha256_url;

    // 下载/安装状态
    bool downloading = false;
    bool download_done = false;
    bool download_failed = false;
    bool update_ready = false;
    bool restart_requested = false;
    bool cancel_requested = false;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    std::string download_status;
    std::string download_error;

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
        std::string download_url;
        std::string sha256_url;
        bool downloading = false;
        bool download_done = false;
        bool download_failed = false;
        bool update_ready = false;
        bool cancel_requested = false;
        uint64_t downloaded = 0;
        uint64_t total = 0;
        std::string download_status;
        std::string download_error;
    };
    State snapshot() const {
        std::lock_guard<std::mutex> lk(mtx);
        State s;
        s.checking = checking; s.checked = checked; s.available = available;
        s.version = version; s.latest_version = latest_version;
        s.html_url = html_url; s.body = body; s.error_msg = error_msg;
        s.download_url = download_url; s.sha256_url = sha256_url;
        s.downloading = downloading; s.download_done = download_done;
        s.download_failed = download_failed; s.update_ready = update_ready;
        s.cancel_requested = cancel_requested;
        s.downloaded = downloaded; s.total = total;
        s.download_status = download_status; s.download_error = download_error;
        return s;
    }

    // 主线程消费“下载并交接完成，可以优雅退出”。
    bool take_restart_request() {
        std::lock_guard<std::mutex> lk(mtx);
        const bool r = restart_requested;
        restart_requested = false;
        return r;
    }
};

// 解析 SemVer：剥离前导 v/V 与 -/+ 后缀 → (major, minor, patch)；失败返回 false
bool parse_semver(const std::string& s, int& major, int& minor, int& patch);

// 严格比较：仅 remote > local 时返回 true
bool is_newer_version(const std::string& remote, const std::string& local);

// 更新加速镜像前缀校验/规范化（只允许 http:// 或 https://）。
bool is_valid_update_mirror(const std::string& prefix);
std::string normalize_update_mirror(const std::string& prefix);

// 异步检查更新（后台线程，结果写入 result）
// manual == false：自动启动检查，静默容错，遵守 ignored_version；
// manual == true ：手动检查，无视 ignored_version，成功/失败均写入 UpdateInfo 供 UI 展示。
void check_for_updates_async(std::shared_ptr<UpdateInfo> result,
                             const std::string& local_version,
                             const std::string& ignored_version,
                             bool manual = false);

// 异步下载 + SHA256 校验 + 原生 tar 解压 + 自复制热更交接。
// 输出正在运行（录制/回放/推流/vcam）时直接失败并写入 download_error。
void start_update_download(std::shared_ptr<UpdateInfo> result,
                           const std::string& mirror_prefix,
                           bool outputs_active);
void cancel_update_download(const std::shared_ptr<UpdateInfo>& result);

// 极早命令行模式：由 main() 在 D3D/ImGui/插件初始化之前调用。
int run_update_apply_cli(int argc, wchar_t** argv);
void run_update_cleanup_cli();

} // namespace z2z
