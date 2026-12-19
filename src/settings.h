#pragma once
#include <string>
#include <Windows.h>

// 旧 SDK 未声明该常量（需 _WIN32_WINNT >= 0x0A00），手动补定义
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace z2z {

// 全局设置，持久化到 config.json
struct AppSettings {
    // 常规
    bool hide_from_capture = false;   // 防止桌面采集套娃（WDA_EXCLUDEFROMCAPTURE）
    std::string language = "zh-CN";   // 语言（lang/<language>.json）
    bool check_updates = true;        // 启动时检查更新
    std::string ignored_update_version; // 已跳过提示的版本

    // 视频
    int canvas_width = 1280;
    int canvas_height = 720;
    int fps = 60;                     // 30 / 60
    bool follow_scene_resolution = true;  // 跟随当前合成分辨率/帧率

    // 输出
    std::string recording_dir;        // UTF-8；空 = 默认 <exe_dir>/recordings
    std::string encoder = "libx264";  // libx264 / h264_nvenc / h264_amf / h264_qsv
    std::string rate_control = "CRF"; // CRF / CBR
    int crf = 20;
    int bitrate_kbps = 6000;
    std::string container = "mp4";    // mp4 / mkv

    // 音频
    int audio_bitrate_kbps = 192;     // 128 / 192 / 320
    bool enable_audio_recording = true;

    // UI 布局（像素，拖拽分割条持久化）
    float ui_bottom_h = 220.0f;       // 底部工作区高度
    float ui_props_w = 320.0f;        // 属性栏宽度（右列）
    float ui_scenes_w = 240.0f;       // 场景栏宽度（左列）
    float ui_controls_w = 270.0f;     // 控制栏宽度（右列，固定左右、图层面板弹性居中）

    // 交互
    bool snap_2d = true;              // 2D 拖动吸附
};

bool load_settings(AppSettings& s, const wchar_t* path);
bool save_settings(const AppSettings& s, const wchar_t* path);

// <exe_dir>/config.json
std::wstring settings_path();

// 可执行文件所在目录
std::wstring exe_dir();

// UTF-8 ↔ UTF-16 转换
std::string utf8_from_wide(const std::wstring& ws);
std::wstring wide_from_utf8(const std::string& s);

} // namespace z2z
