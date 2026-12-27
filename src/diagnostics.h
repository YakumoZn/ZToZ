#pragma once
// Z2z v0.4.4 —— 脱敏诊断：线程安全环形日志与纯文本状态报告。
#include <Windows.h>
#include <d3d11.h>
#include <string>
#include <vector>

namespace z2z {

struct DiagInfo {
    std::string gpu;
    int canvas_w = 0, canvas_h = 0, canvas_fps = 0;
    int scene_count = 0, layer_count = 0;
    std::string active_scene;
    std::string recording;
    std::string replay;
    std::string streaming;
    std::string vcam;
};

// 同时输出 stdout 并入 600 条环形缓存的诊断日志
void diag_log(const char* tag, const char* fmt, ...);

// stdout 分流 tee：初始化后捕获全仓 printf/stdout 到诊断面板与 z2z_latest.log
void diag_init_capture(const std::wstring& exe_dir);
void diag_shutdown_capture();
void diag_set_redact_secret(const std::string& rtmp_key);

// 强制脱敏：替换推流码，并掩码 rtmp/rtmps URL 的末段路径
std::string diag_sanitize(const std::string& text, const std::string& rtmp_key);

// 当前 D3D11 设备对应的 GPU 适配器名与 Windows 版本
std::string diag_gpu_name(ID3D11Device* dev);
std::string diag_windows_version();

// 纯文本诊断摘要 / 完整报告（含最近日志）
std::string diag_build_summary(const DiagInfo& info, const std::string& rtmp_key);
std::string diag_build_report(const DiagInfo& info, const std::string& rtmp_key);

// 复制最近日志（时间顺序，最多 600 条）
std::vector<std::string> diag_logs_snapshot();

} // namespace z2z
