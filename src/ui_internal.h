#pragma once
// UI 模块拆分内部共享头：声明跨面板的全局状态与辅助函数、各 build_*_panel 接口。
// 仅被 ui.cpp 与各 ui_*.cpp 包含，不对外暴露（对外接口仍只有 ui.h）。
#include "ui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "i18n.h"
#include <vector>
#include <string>
#include <memory>
#include <algorithm>

namespace z2z {

// ---- 跨面板共享的全局状态（定义于 ui.cpp）----
extern HWND g_hwnd;
extern ID3D11Device* g_dev;
extern ID3D11DeviceContext* g_ctx;
extern LayerId g_drag_layer;
extern bool g_drag_has_prev;
extern DirectX::XMFLOAT3 g_drag_prev_world;
extern bool g_resize_active;
extern std::wstring g_last_project_path;
extern bool g_cam_drag;
extern std::vector<float> g_snap_guides_x;
extern std::vector<float> g_snap_guides_y;

// ---- 共享辅助函数 ----
std::string win_title(const char* key, const char* id);
std::string to_utf8(const std::wstring& ws);
bool pick_folder(std::wstring& out);
bool source_combo(const char* label, int& idx,
                  const std::vector<std::shared_ptr<Z2ZSource>>& sources);
SourceId import_image(std::vector<std::shared_ptr<Z2ZSource>>& sources,
                      SourceRegistry& registry,
                      std::vector<ID3D11ShaderResourceView*>& textures);
const char* layer_type_tag(const Layer* l);
void layer_parent_combo(Scene& scene, Layer* l, CompositionCommandQueue& queue);
void camera_parent_combo(Scene& scene, CompositionCommandQueue& queue);
void prop_cell(const char* label);
bool SliderWithInputInt(const char* label, int* v, int vmin, int vmax);
bool SliderWithInputFloat(const char* label, float* v, float vmin, float vmax, const char* fmt);

// 左右电平表（唯一 ## 后缀，避免空 overlay 导致的 ID 冲突）
inline void level_meters(float left, float right, float height = 12.0f) {
    ImGui::Text("L"); ImGui::SameLine(); ImGui::ProgressBar(left, ImVec2(-1.0f, height), "##meterL");
    ImGui::Text("R"); ImGui::SameLine(); ImGui::ProgressBar(right, ImVec2(-1.0f, height), "##meterR");
}

// ---- 各面板 build 接口 ----
void build_preview_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                         ID3D11ShaderResourceView* scene_srv, int canvas_w, int canvas_h,
                         const AppSettings& settings);
void build_scenes_panel(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                        SourceRegistry& registry,
                        std::vector<std::shared_ptr<Z2ZSource>>& sources,
                        std::vector<ID3D11ShaderResourceView*>& textures);
void build_layers_panel(UIState& st, Scene& scene, SceneCollection& collection,
                        CompositionCommandQueue& queue,
                        std::vector<std::shared_ptr<Z2ZSource>>& sources,
                        SourceRegistry& registry,
                        std::vector<ID3D11ShaderResourceView*>& textures);
void build_properties_panel(UIState& st, Scene& scene, SceneCollection& collection,
                            CompositionCommandQueue& queue,
                            const std::vector<std::shared_ptr<Z2ZSource>>& sources,
                            AudioMixer& mixer, int canvas_w, int canvas_h);
void build_mixer_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue, AudioMixer& mixer);
void build_transitions_panel(UIState& st, AppSettings& settings);
void build_controls_panel(Recorder& recorder, VcamOutput& vcam, Streamer& streamer,
                          AppSettings& settings, UIState& st,
                          ID3D11Texture2D* scene_tex, const Scene* scene, int canvas_w, int canvas_h);
void build_settings_modal(UIState& st, AppSettings& settings, Recorder& recorder, VcamOutput& vcam,
                          Streamer& streamer,
                          const Scene* scene, const std::shared_ptr<UpdateInfo>& update_info);
void build_update_modal(UIState& st, AppSettings& settings, const std::shared_ptr<UpdateInfo>& update_info);

// 5A 吸管取色统一处理：悬停只更新预览色，左键确认才入命令队列，右键/Esc/失焦安全取消。
// 返回 true 表示本帧消费了鼠标操作/取消事件（用于阻止预览区点选、拖拽、右键运镜穿透）。
bool ui_process_chroma_eyedropper(UIState& st, Scene& scene, CompositionCommandQueue& queue, bool allow_confirm);

} // namespace z2z
