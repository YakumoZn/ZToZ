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
#include "region_selector.h"
#include <memory>

namespace z2z {

class Recorder;
class VcamOutput;
class Streamer;
class ReplayBuffer;

struct UIState {
    LayerId selected = 0;          // 0 = 无选中图层
    bool camera_selected = false;
    bool ui_gesture_active = false; // 本帧是否处于连续交互手势（传给 drain_into 决定快照）
    int add_source = 0;
    bool lock_aspect = false;
    bool show_window_picker = false;
    bool show_settings = false;
    int settings_page = 0;         // 0=General, 1=Video, 2=Output
    bool show_status_bar = true;
    bool show_preview = true;      // 面板显隐（View 菜单）
    bool show_scenes = true;
    bool show_layers = true;
    bool show_properties = true;
    bool show_mixer = true;
    bool show_transitions = false;
    bool show_controls = true;
    bool layout_initialized = false; // 首次运行是否已排布默认工作区
    std::string pending_language;    // 语言切换延迟到帧首应用（避免帧中 i18n_load 失效 tr() 指针）
    AppSettings settings_backup;   // Settings 取消时回退
    bool import_image_requested = false; // 「图像」菜单项延后到弹窗关闭后导入
    bool import_media_requested = false; // 「媒体源」菜单项延后到弹窗关闭后选择文件
    char status_msg[256] = {};           // 状态栏短暂提示
    double status_msg_until = 0.0;       // 到期时间（ImGui::GetTime()）
    bool show_update = false;            // 更新提示弹窗（当前是否打开）
    bool update_seen = false;            // 本会话是否已提示过更新
    bool show_diagnostics = false;       // 诊断信息浮动窗口
    std::string diag_notice;             // 诊断导出结果提示
    bool diag_notice_ok = false;
    bool scene_switch_pending = false;   // 场景列表/热键切场景请求（main 在 drain 前触发过渡）

    // 录制失败模态提示（展示 recorder.last_error()）
    bool show_rec_error = false;
    std::string rec_error_msg;

    // FFmpeg 缺失拦截弹窗
    bool show_ffmpeg_modal = false;
    bool ffmpeg_modal_just_started = false;   // 用于自动开始下载
    bool ffmpeg_modal_open_pending = false;   // 延迟打开标志（避免在按钮作用域内 OpenPopup）

    // 虚拟摄像机注册引导弹窗（##VcamRegModal）
    bool show_vcam_reg_modal = false;          // 弹窗打开状态
    bool vcam_reg_modal_open_pending = false;  // 延迟打开标志（避免在菜单作用域内 OpenPopup）

    // 推流码显示/隐藏（离开设置窗自动复位隐藏，防直播误开社死）
    bool stream_show_key = false;

    // 热键录入状态：-1 = 未录入，>=0 = 正在录入第 N 项
    int hk_capturing = -1;

    // 框选区域待处理（控制面板/添加菜单触发，主循环消费）
    bool region_pending = false;

    // 框选区域弹窗草稿（新建图层弹窗往返保留）
    RegionResult region_draft;
    bool region_draft_valid = false;
    bool region_confirm = false;

    // 统一新建图层弹窗（##CreateLayerModal）
    int create_layer_type = -1;          // 0=Null 1=Solid 2=Text 3=Media 4=Browser 5=Display 6=Window 7=Game 8=AudioDesktop 9=AudioMic 10=AudioProcess 11=Comp 12=Image
    bool create_modal_open_pending = false;  // 延迟打开标志（避免在 BeginPopup 内 OpenPopup）
    bool process_audio_popup_pending = false;  // 应用程序音频弹窗延迟打开标志
    std::string pending_create_name;           // 二级流程（窗口/媒体）保留的名称
    bool pending_create_visible = true;        // 二级流程保留的可见性
    char create_layer_name[128] = {};
    bool create_layer_visible = true;
    std::string create_pre_exe, create_pre_cls, create_pre_title;
    int create_pre_audio_kind = 0;
    std::string create_pre_audio_dev;
    SceneId create_pre_nested = 0;
    SourceId create_pre_source = 0;      // 复用已有图片/桌面源
    std::string create_pre_image_path;   // 新建本地图片路径

    // 合成设置 / 新建场景弹窗（统一）
    bool show_comp_modal = false;
    int comp_edit_scene = -1;            // -1 = 新建；>=0 = 编辑该下标
    char comp_name[128] = {};
    int comp_preset = 0;                 // 0 匹配显示器 / 1 1920x1080 / 2 2560x1440 / 3 1280x720 / 4 1080x1920 / 5 自定义
    int comp_width = 1920, comp_height = 1080, comp_fps = 60;
    float comp_bg[4] = {0.10f, 0.10f, 0.12f, 1.0f};
    bool comp_focus = false;

    // 重命名场景弹窗
    bool show_rename_scene = false;
    int rename_scene_index = -1;
    char rename_scene_name[128] = {};
    bool rename_scene_focus = false;

    // 音频设备列表缓存（仅切换类型或打开下拉时刷新）
    std::vector<AudioDeviceInfo> audio_devices;
    AudioCaptureKind audio_devices_kind = AudioCaptureKind::DesktopLoopback;
    bool audio_devices_stale = true;

    // 5A 色度键吸管：悬停仅预览；左键确认才提交，取色期间由合成器临时旁路目标抠像。
    bool chroma_pick_active = false;
    LayerId chroma_pick_layer = 0;
    uint64_t chroma_pick_effect = 0;
    SceneId chroma_pick_scene = 0;
    float chroma_pick_orig[3] = {0.0f, 1.0f, 0.0f};
    float chroma_pick_cur[3] = {0.0f, 1.0f, 0.0f};
    bool chroma_pick_skip_click = false;
};

bool ui_init(HWND hwnd, ID3D11Device* dev, ID3D11DeviceContext* ctx);
void ui_shutdown();
void ui_new_frame();

// source_list/registry/textures 非 const：Import Image / Load Project 会追加新源。
// canvas_w/canvas_h/canvas_fps：有效画布尺寸与帧率（与离屏画布一致，供预览/选框/状态栏/空间音频）。
void ui_build(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
              std::vector<std::shared_ptr<Z2ZSource>>& source_list,
              SourceRegistry& registry,
              std::vector<ID3D11ShaderResourceView*>& textures,
              Recorder& recorder,
              VcamOutput& vcam,
              Streamer& streamer,
              ReplayBuffer& replay,
              ID3D11ShaderResourceView* scene_srv,
              ID3D11Texture2D* scene_tex,
              int canvas_w, int canvas_h, int canvas_fps,
              AppSettings& settings,
              History& history,
              AudioMixer& mixer,
              const std::shared_ptr<UpdateInfo>& update_info);

void ui_render(ID3D11DeviceContext* ctx);
bool ui_handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

// 场景切换统一入口（场景列表 / 场景热键共用）；main 在 drain 前根据 pending 触发过渡
void ui_switch_scene(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue, int index);

// 拖入文件导入与工程加载复用入口
SourceId ui_import_image_file(const std::wstring& path,
                              std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                              SourceRegistry& registry,
                              std::vector<ID3D11ShaderResourceView*>& textures);
// 设置页视频锁：由 ui_build 每帧同步回放缓冲运行态（设置弹窗签名不含 ReplayBuffer）。
void ui_settings_set_replay_running(bool running);
void ui_settings_set_outputs_active(bool active);

bool ui_load_project_file(const std::wstring& path, UIState& st, SceneCollection& collection,
                          SourceRegistry& registry,
                          std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                          std::vector<ID3D11ShaderResourceView*>& textures,
                          History& history, CompositionCommandQueue& queue);

// 全局动作封装（控制面板 / 全局热键 / 托盘菜单共用，保证 FFmpeg 弹窗/分辨率跟随/空 URL 校验一致）
void ui_action_toggle_record(UIState& st, AppSettings& settings, Recorder& recorder, const Scene* scene);
void ui_action_toggle_pause(Recorder& recorder);
void ui_action_screenshot(UIState& st, AppSettings& settings, ID3D11Texture2D* scene_tex, int canvas_w, int canvas_h);
void ui_action_toggle_stream(UIState& st, AppSettings& settings, Streamer& streamer, const Scene* scene);

} // namespace z2z
