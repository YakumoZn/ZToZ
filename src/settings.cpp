#include "settings.h"
#include "diagnostics.h"
#include "updater.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <cstdio>
#include <shlobj.h>   // SHGetKnownFolderPath / FOLDERID_Videos

using nlohmann::json;

namespace z2z {

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

std::wstring exe_dir() {
    wchar_t exe[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = L".";
    if (n > 0 && n < MAX_PATH) {
        std::wstring p(exe, n);
        size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir = p.substr(0, slash);
    }
    return dir;
}

std::wstring settings_path() {
    return exe_dir() + L"\\config.json";
}

std::string utf8_from_wide(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, 0);
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &out[0], len, nullptr, nullptr);
    return out;
}

std::wstring wide_from_utf8(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(len, 0);
    if (len > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], len);
    return out;
}

std::wstring default_recordings_dir() {
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_CREATE, nullptr, &p)) && p) {
        std::wstring dir(p);
        CoTaskMemFree(p);
        return dir;
    }
    return exe_dir() + L"\\recordings";   // 回退：无法获取系统 Videos 时用程序目录
}

bool load_settings(AppSettings& s, const wchar_t* path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    json j;
    try { ifs >> j; }
    catch (...) { return false; }

    if (j.contains("hide_from_capture")) s.hide_from_capture = j["hide_from_capture"].get<bool>();
    if (j.contains("language"))          s.language = j["language"].get<std::string>();
    if (j.contains("auto_check_updates")) s.auto_check_updates = j["auto_check_updates"].get<bool>();
    else if (j.contains("check_updates"))   s.auto_check_updates = j["check_updates"].get<bool>();   // 兼容旧 config.json
    if (j.contains("ignored_update_version")) s.ignored_update_version = j["ignored_update_version"].get<std::string>();
    if (j.contains("update_mirror_prefix")) s.update_mirror_prefix = normalize_update_mirror(j["update_mirror_prefix"].get<std::string>());
    if (j.contains("canvas_width"))       s.canvas_width = j["canvas_width"].get<int>();
    if (j.contains("canvas_height"))      s.canvas_height = j["canvas_height"].get<int>();
    if (j.contains("fps"))                s.fps = j["fps"].get<int>();
    if (j.contains("follow_scene_resolution")) s.follow_scene_resolution = j["follow_scene_resolution"].get<bool>();
    s.scene_transition_type = j.value("scene_transition_type", 1);
    if (s.scene_transition_type < 0) s.scene_transition_type = 0;
    if (s.scene_transition_type > 1) s.scene_transition_type = 1;
    s.scene_transition_ms = j.value("scene_transition_ms", 300);
    if (s.scene_transition_ms < 50) s.scene_transition_ms = 50;
    if (s.scene_transition_ms > 3000) s.scene_transition_ms = 3000;
    if (j.contains("recording_dir"))      s.recording_dir = j["recording_dir"].get<std::string>();
    if (j.contains("ffmpeg_path"))        s.ffmpeg_path = j["ffmpeg_path"].get<std::string>();
    if (j.contains("encoder"))            s.encoder = j["encoder"].get<std::string>();
    if (j.contains("rate_control"))       s.rate_control = j["rate_control"].get<std::string>();
    if (j.contains("crf"))                s.crf = j["crf"].get<int>();
    if (j.contains("bitrate_kbps"))       s.bitrate_kbps = j["bitrate_kbps"].get<int>();
    s.record_video_bitrate_kbps = j.value("record_video_bitrate_kbps", 8000);
    if (j.contains("container"))          s.container = j["container"].get<std::string>();
    s.recording_backend = j.value("recording_backend", 0);
    if (j.contains("audio_bitrate_kbps")) s.audio_bitrate_kbps = j["audio_bitrate_kbps"].get<int>();
    if (j.contains("enable_audio_recording")) s.enable_audio_recording = j["enable_audio_recording"].get<bool>();
    s.record_multitrack_audio = j.value("record_multitrack_audio", false);
    s.replay_buffer_enabled = j.value("replay_buffer_enabled", false);
    s.replay_buffer_seconds = j.value("replay_buffer_seconds", 30);
    if (s.replay_buffer_seconds < 5) s.replay_buffer_seconds = 5;
    if (s.replay_buffer_seconds > 300) s.replay_buffer_seconds = 300;
    s.mic_gate_enabled = j.value("mic_gate_enabled", false);
    s.mic_gate_threshold_db = clampf(j.value("mic_gate_threshold_db", -42.0f), -80.0f, 0.0f);
    s.audio_ducking_enabled = j.value("audio_ducking_enabled", false);
    s.ducking_threshold_db = clampf(j.value("ducking_threshold_db", -30.0f), -60.0f, 0.0f);
    s.ducking_amount_db = clampf(j.value("ducking_amount_db", -12.0f), -36.0f, 0.0f);
    s.rtmp_url = j.value("rtmp_url", std::string(""));
    s.rtmp_key = j.value("rtmp_key", std::string(""));
    s.stream_video_bitrate_kbps = j.value("stream_video_bitrate_kbps", 6000);
    s.stream_audio_bitrate_kbps = j.value("stream_audio_bitrate_kbps", 160);
    s.stream_preset_index = j.value("stream_preset_index", 0);
    s.hotkeys_enabled = j.value("hotkeys_enabled", true);
    if (j.contains("hotkey_bindings") && j["hotkey_bindings"].is_object()) {
        for (auto it = j["hotkey_bindings"].begin(); it != j["hotkey_bindings"].end(); ++it) {
            const json& bj = it.value();
            HotkeyBinding b;
            b.mods = (UINT)bj.value("mods", 0);
            b.vk = (UINT)bj.value("vk", 0);
            s.hotkey_bindings[it.key()] = b;
        }
    } else {
        // 迁移旧版 4 组字段
        s.hotkey_bindings["core.record.toggle"] = { (UINT)j.value("hk_record_mods", (int)(MOD_CONTROL | MOD_ALT)), (UINT)j.value("hk_record_vk", (int)'R') };
        s.hotkey_bindings["core.record.pause"] = { (UINT)j.value("hk_pause_mods", (int)(MOD_CONTROL | MOD_ALT)), (UINT)j.value("hk_pause_vk", (int)'P') };
        s.hotkey_bindings["core.capture.screenshot"] = { (UINT)j.value("hk_screenshot_mods", (int)(MOD_CONTROL | MOD_ALT)), (UINT)j.value("hk_screenshot_vk", (int)'S') };
        s.hotkey_bindings["core.stream.toggle"] = { (UINT)j.value("hk_stream_mods", (int)(MOD_CONTROL | MOD_ALT)), (UINT)j.value("hk_stream_vk", (int)'L') };
    }
    s.close_to_tray = j.value("close_to_tray", false);
    s.mouse_highlight_enabled = j.value("mouse_highlight_enabled", false);
    if (j.contains("disabled_plugins") && j["disabled_plugins"].is_array()) {
        s.disabled_plugins.clear();
        for (const auto& item : j["disabled_plugins"]) {
            if (!item.is_string()) continue;
            const std::string id = item.get<std::string>();
            if (!id.empty()) s.disabled_plugins.push_back(id);
        }
    }
    if (j.contains("ui_bottom_h"))        s.ui_bottom_h = j["ui_bottom_h"].get<float>();
    if (j.contains("ui_props_w"))         s.ui_props_w = j["ui_props_w"].get<float>();
    if (j.contains("ui_scenes_w"))        s.ui_scenes_w = j["ui_scenes_w"].get<float>();
    if (j.contains("ui_controls_w"))      s.ui_controls_w = j["ui_controls_w"].get<float>();
    if (j.contains("snap_2d"))            s.snap_2d = j["snap_2d"].get<bool>();
    if (j.contains("snap_distance_px")) {
        float v = j["snap_distance_px"].get<float>();
        s.snap_distance_px = (v < 0.0f) ? 0.0f : ((v > 100.0f) ? 100.0f : v);
    }
    diag_set_redact_secret(s.rtmp_key);
    return true;
}

bool save_settings(const AppSettings& s, const wchar_t* path) {
    diag_set_redact_secret(s.rtmp_key);
    json j;
    j["hide_from_capture"] = s.hide_from_capture;
    j["language"] = s.language;
    j["auto_check_updates"] = s.auto_check_updates;
    j["ignored_update_version"] = s.ignored_update_version;
    j["update_mirror_prefix"] = normalize_update_mirror(s.update_mirror_prefix);
    j["canvas_width"] = s.canvas_width;
    j["canvas_height"] = s.canvas_height;
    j["fps"] = s.fps;
    j["follow_scene_resolution"] = s.follow_scene_resolution;
    j["scene_transition_type"] = s.scene_transition_type;
    j["scene_transition_ms"] = s.scene_transition_ms;
    j["recording_dir"] = s.recording_dir;
    j["ffmpeg_path"] = s.ffmpeg_path;
    j["encoder"] = s.encoder;
    j["rate_control"] = s.rate_control;
    j["crf"] = s.crf;
    j["bitrate_kbps"] = s.bitrate_kbps;
    j["record_video_bitrate_kbps"] = s.record_video_bitrate_kbps;
    j["container"] = s.container;
    j["recording_backend"] = s.recording_backend;
    j["audio_bitrate_kbps"] = s.audio_bitrate_kbps;
    j["enable_audio_recording"] = s.enable_audio_recording;
    j["record_multitrack_audio"] = s.record_multitrack_audio;
    j["replay_buffer_enabled"] = s.replay_buffer_enabled;
    j["replay_buffer_seconds"] = s.replay_buffer_seconds;
    j["mic_gate_enabled"] = s.mic_gate_enabled;
    j["mic_gate_threshold_db"] = s.mic_gate_threshold_db;
    j["audio_ducking_enabled"] = s.audio_ducking_enabled;
    j["ducking_threshold_db"] = s.ducking_threshold_db;
    j["ducking_amount_db"] = s.ducking_amount_db;
    j["rtmp_url"] = s.rtmp_url;
    j["rtmp_key"] = s.rtmp_key;
    j["stream_video_bitrate_kbps"] = s.stream_video_bitrate_kbps;
    j["stream_audio_bitrate_kbps"] = s.stream_audio_bitrate_kbps;
    j["stream_preset_index"] = s.stream_preset_index;
    j["hotkeys_enabled"] = s.hotkeys_enabled;
    json hb = json::object();
    for (const auto& kv : s.hotkey_bindings)
        hb[kv.first] = { {"mods", (int)kv.second.mods}, {"vk", (int)kv.second.vk} };
    j["hotkey_bindings"] = hb;
    j["close_to_tray"] = s.close_to_tray;
    j["mouse_highlight_enabled"] = s.mouse_highlight_enabled;
    json disabled = json::array();
    for (const auto& id : s.disabled_plugins) disabled.push_back(id);
    j["disabled_plugins"] = disabled;
    j["ui_bottom_h"] = s.ui_bottom_h;
    j["ui_props_w"] = s.ui_props_w;
    j["ui_scenes_w"] = s.ui_scenes_w;
    j["ui_controls_w"] = s.ui_controls_w;
    j["snap_2d"] = s.snap_2d;
    j["snap_distance_px"] = s.snap_distance_px;

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs << j.dump(2);
    return true;
}

} // namespace z2z
