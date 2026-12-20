#pragma once
#include <string>

namespace z2z {

inline constexpr const char* kAppVersion = "0.3.0";
inline constexpr const char* kGithubRepo = "YakumoZn/ZToZ";

// 统一窗口标题：Z2z 0.3.0
inline std::string app_window_title() {
    return std::string("Z2z ") + kAppVersion;
}

} // namespace z2z
