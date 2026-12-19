#pragma once
#include <atomic>
#include <string>

namespace z2z {

// 浏览器模块（可选扩展包）下载地址
inline constexpr const char* kBrowserModuleUrl =
    "https://github.com/YakumoZn/ZToZ/releases/download/browser-cef158/z2z-browser-win64.zip";
inline constexpr const char* kBrowserModuleReleasePage =
    "https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158";

enum class BrowserInstallStatus : int { Idle = 0, Downloading = 1, Extracting = 2, Done = 3, Failed = 4 };

struct BrowserInstallState {
    BrowserInstallStatus status = BrowserInstallStatus::Idle;
    long long downloaded_bytes = 0;
    long long total_bytes = 0;
    std::string error;
};

// 后台线程下载 + 解压；已在进行中则忽略
void browser_install_start();
void browser_install_cancel();
BrowserInstallState browser_install_snapshot();
// 边缘触发：Done 后第一次调用返回 true（供免重启热生效），随后复位为 Idle
bool browser_install_consume_done();

} // namespace z2z
