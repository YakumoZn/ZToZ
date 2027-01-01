#pragma once
#include <string>
#include <map>
#include <vector>
#include <Windows.h>

// 旧 SDK 未声明该常量（需 _WIN32_WINNT >= 0x0A00），手动补定义
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace z2z {

// 热键绑定（mods = MOD_CONTROL|MOD_ALT|...；vk = 虚拟键码，0 = 未绑定）
struct HotkeyBinding { UINT mods = 0; UINT vk = 0; };

// 全局设置，持久化到 config.json
struct AppSettings {
    // 常规
    bool hide_from_capture = false;   // 防止桌面采集套娃（WDA_EXCLUDEFROMCAPTURE）
    std::string language = "en-US";   // 语言（lang/<language>.json），默认英文
    bool auto_check_updates = true;   // 启动时自动检查更新（旧字段名 check_updates）
    std::string ignored_update_version; // 已跳过提示的版本
    std::string update_mirror_prefix; // 更新加速镜像前缀（空 = GitHub 直连；仅 http:// / https://）

    // 视频
    int canvas_width = 1280;
    int canvas_height = 720;
    int fps = 60;                     // 30 / 60
    bool follow_scene_resolution = true;  // 跟随当前合成分辨率/帧率
    int scene_transition_type = 1;    // 0 = 无，1 = 淡入淡出
    int scene_transition_ms = 300;    // 50–3000ms

    // 输出
    std::string recording_dir;        // UTF-8；空 = 默认系统“视频”(Videos) 目录
    std::string ffmpeg_path;          // 自定义 ffmpeg.exe 路径（空 = 自动查找）
    std::string encoder = "libx264";  // libx264 / h264_nvenc / h264_amf / h264_qsv
    std::string rate_control = "CRF"; // CRF / CBR
    int crf = 20;
    int bitrate_kbps = 6000;
    int record_video_bitrate_kbps = 8000;   // 原生 Media Foundation 录屏视频码率（kbps）
    std::string container = "mp4";    // mp4 / mkv
    int recording_backend = 0;        // 0 = Media Foundation（默认，fMP4 防崩丢档），1 = FFmpeg 回退

    // 音频
    int audio_bitrate_kbps = 192;     // 128 / 192 / 320
    bool enable_audio_recording = true;
    bool record_multitrack_audio = false;   // 原生 fMP4 多音轨（1 混音 / 2 桌面 / 3 麦克风）
    bool replay_buffer_enabled = false;     // 回放缓冲（默认隐藏，输出页启用）
    int replay_buffer_seconds = 30;         // 回放缓冲时长（秒，[5,300]）
    bool mic_gate_enabled = false;          // 麦克风噪声门
    float mic_gate_threshold_db = -42.0f;   // [-80, 0]
    bool audio_ducking_enabled = false;     // 侧链闪避（人声自动压低桌面）
    float ducking_threshold_db = -30.0f;    // [-60, 0]
    float ducking_amount_db = -12.0f;       // [-36, 0]

    // RTMP 推流（仅存本机 settings.json，严禁写入 .z2z 工程）
    std::string rtmp_url;             // 推流服务器地址，如 rtmp://live.twitch.tv/app/
    std::string rtmp_key;             // 推流码（敏感，日志/界面一律掩码）
    int stream_video_bitrate_kbps = 6000;
    int stream_audio_bitrate_kbps = 160;
    int stream_preset_index = 0;      // 预留：自定义 / B站 / Twitch / YouTube

    // 全局热键（仅存 config.json）
    bool hotkeys_enabled = true;
    std::map<std::string, HotkeyBinding> hotkey_bindings;   // id -> (mods, vk)，含未注册未知 ID（向后兼容保留）
    std::vector<std::string> disabled_plugins;             // 被用户禁用的插件 ID（重启后生效）

    // 系统托盘
    bool close_to_tray = false;       // 关闭窗口缩到托盘（默认关，保持直接退出）

    // 鼠标点击高亮（无钩子，默认关）
    bool mouse_highlight_enabled = false;

    // UI 布局（像素，拖拽分割条持久化）
    float ui_bottom_h = 220.0f;       // 底部工作区高度
    float ui_props_w = 320.0f;        // 属性栏宽度（右列）
    float ui_scenes_w = 240.0f;       // 场景栏宽度（左列）
    float ui_controls_w = 270.0f;     // 控制栏宽度（右列，固定左右、图层面板弹性居中）

    // 交互
    bool snap_2d = true;              // 2D 拖动吸附
    float snap_distance_px = 4.0f;    // 2D 吸附阈值（像素，与 ui_preview.cpp 原硬编码一致）
};

bool load_settings(AppSettings& s, const wchar_t* path);
bool save_settings(const AppSettings& s, const wchar_t* path);

// <exe_dir>/config.json
std::wstring settings_path();

// 默认录制目录：当前用户系统“视频”(Videos) 文件夹；失败则回退 <exe_dir>/recordings
std::wstring default_recordings_dir();

// 可执行文件所在目录
std::wstring exe_dir();

// UTF-8 ↔ UTF-16 转换
std::string utf8_from_wide(const std::wstring& ws);
std::wstring wide_from_utf8(const std::string& s);

} // namespace z2z
