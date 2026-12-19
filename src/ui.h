#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <vector>
#include <string>
#include <memory>
#include "scene.h"
#include "command.h"
#include "settings.h"
#include "history.h"
#include "audio.h"
#include "updater.h"
#include <memory>

namespace z2z {

class Recorder;

struct UIState {
    LayerId selected = 0;          // 0 = 无选中图层
    bool camera_selected = false;
    int add_source = 0;
    bool lock_aspect = false;
    bool show_window_picker = false;
    bool show_settings = false;
    int settings_page = 0;         // 0=General, 1=Video, 2=Output
    bool show_status_bar = true;
    AppSettings settings_backup;   // Settings 取消时回退
    bool show_add_scene = false;   // 「添加场景」模态弹窗
    char add_scene_name[128] = {};
    bool add_scene_focus = false;  // 打开时自动聚焦并全选
    bool import_image_requested = false; // 「图像」菜单项延后到弹窗关闭后导入
    char status_msg[256] = {};           // 状态栏短暂提示
    double status_msg_until = 0.0;       // 到期时间（ImGui::GetTime()）
    bool show_update = false;            // 更新提示弹窗（当前是否打开）
    bool update_seen = false;            // 本会话是否已提示过更新

    // 音频设备列表缓存（仅切换类型或打开下拉时刷新）
    std::vector<AudioDeviceInfo> audio_devices;
    AudioCaptureKind audio_devices_kind = AudioCaptureKind::DesktopLoopback;
    bool audio_devices_stale = true;
};

bool ui_init(HWND hwnd, ID3D11Device* dev, ID3D11DeviceContext* ctx);
void ui_shutdown();
void ui_new_frame();

// source_list/registry/textures 非 const：Import Image / Load Project 会追加新源。
void ui_build(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
              std::vector<std::shared_ptr<Z2ZSource>>& source_list,
              SourceRegistry& registry,
              std::vector<ID3D11ShaderResourceView*>& textures,
              Recorder& recorder,
              ID3D11ShaderResourceView* scene_srv,
              ID3D11Texture2D* scene_tex,
              AppSettings& settings,
              History& history,
              AudioMixer& mixer,
              const std::shared_ptr<UpdateInfo>& update_info);

void ui_render(ID3D11DeviceContext* ctx);
bool ui_handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

} // namespace z2z
