#include "ui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "image.h"
#include "project.h"
#include "output.h"
#include "vcam_output.h"
#include "streamer.h"
#include "replay_buffer.h"
#include "window_capture.h"
#include "diagnostics.h"
#include "version.h"
#include "i18n.h"
#include "ffmpeg_installer.h"
#include "plugin_ui.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <ctime>
#include <cwchar>
#include <fstream>
#include <iterator>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace z2z {

void z2z_prepare_modal_center() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
}

void z2z_clamp_floating_window() {
    if (ImGui::IsWindowDocked()) return;
    ImGuiViewport* vp = ImGui::GetWindowViewport();
    if (!vp) vp = ImGui::GetMainViewport();
    if (!vp) return;
    const ImVec2 wp = vp->WorkPos;
    const ImVec2 ws = vp->WorkSize;
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const float vis_right = (pos.x + size.x < wp.x + ws.x) ? (pos.x + size.x) : (wp.x + ws.x);
    const float vis_left = (pos.x > wp.x) ? pos.x : wp.x;
    const float visible = vis_right - vis_left;
    const bool off_top = pos.y < wp.y;
    const bool off_h = visible < 80.0f;
    if ((!off_top && !off_h) || ImGui::IsMouseDragging(ImGuiMouseButton_Left)) return;
    float nx = pos.x;
    float ny = pos.y;
    if (off_h) {
        if (pos.x + size.x < wp.x + 80.0f) nx = wp.x;
        else if (pos.x > wp.x + ws.x - 80.0f) nx = wp.x + ws.x - size.x;
    }
    if (ny < wp.y) ny = wp.y;
    ImGui::SetWindowPos(ImVec2(nx, ny));
}

// ---- 跨面板共享全局状态（声明见 ui_internal.h）----
HWND g_hwnd = nullptr;
ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
LayerId g_drag_layer = 0;
bool g_drag_has_prev = false;
DirectX::XMFLOAT3 g_drag_prev_world{0, 0, 0};
bool g_resize_active = false;
std::wstring g_last_project_path;
bool g_cam_drag = false;
std::vector<float> g_snap_guides_x, g_snap_guides_y;

static void refresh_window_title() {
    if (!g_hwnd) return;
    std::wstring title = wide_from_utf8(app_window_title());
    if (!g_last_project_path.empty()) {
        std::wstring base = g_last_project_path;
        const size_t slash = base.find_last_of(L"\\/");
        if (slash != std::wstring::npos) base = base.substr(slash + 1);
        title += L" - " + base;
    }
    wchar_t current[512] = {};
    GetWindowTextW(g_hwnd, current, 512);
    if (title == current) return;
    SetWindowTextW(g_hwnd, title.c_str());
}

// 中文字体范围 + 箭头符号（↑ U+2191 / ↓ U+2193 在 0x2190–21FF；× U+00D7 已在 Basic Latin 内）
static const ImWchar kFontRanges[] = {
    0x0020, 0x00FF, // Basic Latin + Latin Supplement
    0x2000, 0x206F, // General Punctuation
    0x2190, 0x21FF, // Arrows
    0x3000, 0x30FF, // CJK Symbols and Punctuations, Hiragana, Katakana
    0x31F0, 0x31FF, // Katakana Phonetic Extensions
    0xFF00, 0xFFEF, // Half-width characters
    0xFFFD, 0xFFFD, // Invalid
    0x4e00, 0x9FAF, // CJK Ideograms
    0,
};

// 稳定窗口标题：<翻译标题>###<固定英文ID>。切语言只改标题、ID 不变（避免窗口散架/重叠）。
std::string win_title(const char* key, const char* id) {
    return std::string(tr(key)) + "###" + id;
}

// 判断保存的布局是否已含新版固定 ID：旧版无 ### 的 z2z_layout.ini 视为失效，需重建默认布局。
static bool saved_layout_is_current() {
    std::ifstream ifs("z2z_layout.ini", std::ios::binary);
    if (!ifs) return false;
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return content.find("PanelPreview") != std::string::npos;
}

bool ui_init(HWND hwnd, ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigDragClickToInputText = true;   // Drag/Slider 轻点不拖直接原位数字输入
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_ViewportsEnable;
    io.IniFilename = "z2z_layout.ini";   // 布局保存（程序目录，纯 ASCII）
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowRounding = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    }
    // 全局柔和圆角 + 扁平现代感（OBS 风格）
    {
        ImGuiStyle& s = ImGui::GetStyle();
        s.FrameRounding = 4.0f;
        s.ChildRounding = 6.0f;
        s.PopupRounding = 5.0f;
        s.ScrollbarRounding = 6.0f;
        s.GrabRounding = 4.0f;
        s.TabRounding = 4.0f;
        s.FrameBorderSize = 0.0f;
        s.ScrollbarSize = 10.0f;
        s.FramePadding = ImVec2(8, 5);
        s.ItemSpacing = ImVec2(8, 6);
    }
    const char* font_path = "C:\\Windows\\Fonts\\msyh.ttc";
    if (GetFileAttributesA(font_path) == INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontDefault();
    } else {
        ImFont* f = io.Fonts->AddFontFromFileTTF(font_path, 18.0f, nullptr, kFontRanges);
        if (!f) io.Fonts->AddFontDefault();
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(dev, ctx);
    g_hwnd = hwnd; g_dev = dev; g_ctx = ctx;
    return true;
}

void ui_shutdown() {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_hwnd = nullptr; g_dev = nullptr; g_ctx = nullptr;
}

void ui_new_frame() {
    plugin_ui_new_frame();   // 上一帧已 Present，帧首安全释放插件图像纹理
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

void ui_render(ID3D11DeviceContext* ctx) {
    (void)ctx;
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGuiIO& io = ImGui::GetIO();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }
}

bool ui_handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp) != 0;
}

std::string to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, 0);
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &out[0], len, nullptr, nullptr);
    return out;
}

// 确保 .z2z 后缀（修复 GetSaveFileNameW 未可靠追加默认扩展名的问题）
static std::wstring ensure_z2z_ext(const std::wstring& p) {
    if (p.size() >= 4 && p.compare(p.size() - 4, 4, L".z2z") == 0) return p;
    return p + L".z2z";
}

// 前置声明（定义在文件后部）
static void open_comp_modal(UIState& st, const SceneCollection& collection, int edit_scene);

// 文件夹选择（IFileOpenDialog + FOS_PICKFOLDERS）
bool pick_folder(std::wstring& out) {
    IFileDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileDialog, (void**)&dlg))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool source_combo(const char* label, int& idx,
                  const std::vector<std::shared_ptr<Z2ZSource>>& sources) {
    const char* preview = (idx >= 0 && idx < (int)sources.size()) ? sources[idx]->name.c_str() : "none";
    bool changed = false;
    if (ImGui::BeginCombo(label, preview)) {
        for (int s = 0; s < (int)sources.size(); ++s) {
            bool sel = (s == idx);
            ImGui::PushID((int)sources[s]->id);
            if (ImGui::Selectable(sources[s]->name.c_str(), sel)) { idx = s; changed = true; }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    return changed;
}

SourceId ui_import_image_file(const std::wstring& path,
                              std::vector<std::shared_ptr<Z2ZSource>>& sources,
                              SourceRegistry& registry,
                              std::vector<ID3D11ShaderResourceView*>& textures) {
    int iw = 0, ih = 0;
    ID3D11ShaderResourceView* srv = load_image_srv(g_dev, path.c_str(), &iw, &ih);
    if (!srv) { std::printf("[ui] load image failed\n"); return 0; }

    auto s = std::make_shared<StaticSource>();
    s->texture = srv; s->width = iw; s->height = ih;
    size_t slash = path.find_last_of(L"\\/");
    std::wstring base = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    s->name = to_utf8(base); s->file_path = utf8_from_wide(path);
    registry.add(s); sources.push_back(s); textures.push_back(srv);
    std::printf("[ui] imported image: %s (%dx%d)\n", s->name.c_str(), iw, ih);
    return s->id;
}

SourceId import_image(std::vector<std::shared_ptr<Z2ZSource>>& sources,
                      SourceRegistry& registry,
                      std::vector<ID3D11ShaderResourceView*>& textures) {
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All Files\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return 0;
    return ui_import_image_file(path, sources, registry, textures);
}

void ui_switch_scene(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue, int index) {
    if (index < 0 || index >= (int)collection.scenes.size() || index == collection.active_index) return;
    st.scene_switch_pending = true;
    CompositionCommand c; c.type = CompositionCommand::Type::SwitchScene; c.index = index;
    queue.push(c);
    st.selected = 0;
    st.camera_selected = false;
}

bool ui_load_project_file(const std::wstring& path, UIState& st, SceneCollection& collection,
                          SourceRegistry& registry,
                          std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                          std::vector<ID3D11ShaderResourceView*>& textures,
                          History& history, CompositionCommandQueue& queue) {
    if (!load_project(path.c_str(), collection, registry, source_list, textures, g_dev)) return false;
    g_last_project_path = path;
    queue.clear();
    st.selected = 0;
    st.camera_selected = false;
    st.scene_switch_pending = false;
    history = History{};
    refresh_window_title();
    return true;
}

// ---- Scenes ----
void build_scenes_panel(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                        SourceRegistry& registry,
                        std::vector<std::shared_ptr<Z2ZSource>>& sources,
                        std::vector<ID3D11ShaderResourceView*>& textures) {
    ImGui::Begin(win_title("panel.scenes", "PanelScenes").c_str(), &st.show_scenes);

    for (int i = 0; i < (int)collection.scenes.size(); ++i) {
        bool active = (i == collection.active_index);
        ImGui::PushID((int)collection.scenes[i].id);
        if (ImGui::Selectable(collection.scenes[i].name.c_str(), active)) {
            ui_switch_scene(st, collection, queue, i);
        }
        // 右键上下文菜单
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem(tr("scene.comp_settings"))) {
                open_comp_modal(st, collection, i);
            }
            if (ImGui::MenuItem(tr("scene.rename"))) {
                st.rename_scene_index = i;
                snprintf(st.rename_scene_name, sizeof(st.rename_scene_name), "%s", collection.scenes[i].name.c_str());
                st.rename_scene_focus = true;
                st.show_rename_scene = true;
            }
            if (ImGui::MenuItem(tr("scene.duplicate"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::DuplicateScene; c.index = i;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            bool last = ((int)collection.scenes.size() <= 1);
            if (ImGui::MenuItem(tr("scene.delete"), nullptr, false, !last)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = i;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }

    if (ImGui::Button(tr("scene.new"), ImVec2(-1.0f, 0.0f))) {
        open_comp_modal(st, collection, -1);
    }

    // 场景集合导出/导入（.z2z 工程）
    ImGui::Separator();
    if (ImGui::Button(tr("project.save"), ImVec2(-1.0f, 0.0f))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
        ofn.lpstrDefExt = L"z2z";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
        if (GetSaveFileNameW(&ofn)) {
            std::wstring sp = ensure_z2z_ext(path);
            g_last_project_path = sp;
            if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
            else std::printf("[ui] save project failed\n");
        }
    }
    if (ImGui::Button(tr("project.load"), ImVec2(-1.0f, 0.0f))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            g_last_project_path = path;
            if (load_project(path, collection, registry, sources, textures, g_dev)) {
                queue.clear(); st.selected = 0; st.camera_selected = false;
                std::printf("[ui] loaded project\n");
            } else {
                std::printf("[ui] load project failed\n");
            }
        }
    }
    ImGui::End();
}

// ---- 全局动作封装（控制面板 / 全局热键 / 托盘菜单共用，行为 100% 一致）----
void ui_action_toggle_record(UIState& st, AppSettings& settings, Recorder& recorder, const Scene* scene) {
    if (recorder.recording()) { recorder.stop(); return; }
    if (settings.recording_backend == 1 && resolve_ffmpeg_path(settings.ffmpeg_path).empty()) {
        st.show_ffmpeg_modal = true;
        st.ffmpeg_modal_open_pending = true;
        return;
    }
    AppSettings eff = settings;
    if (settings.follow_scene_resolution && scene) {
        eff.canvas_width = scene->width; eff.canvas_height = scene->height; eff.fps = scene->fps;
    }
    std::wstring path = make_recording_path(eff);
    if (!recorder.start(path.c_str(), eff)) {
        snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("rec.err_start"));
        st.status_msg_until = ImGui::GetTime() + 4.0;
        st.rec_error_msg = recorder.last_error();
        st.show_rec_error = true;
    }
}

void ui_action_toggle_pause(Recorder& recorder) { recorder.toggle_pause(); }

void ui_action_screenshot(UIState& st, AppSettings& settings, ID3D11Texture2D* scene_tex, int canvas_w, int canvas_h) {
    std::wstring dir = recordings_dir(settings);
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    wchar_t ts[64] = {};
    swprintf(ts, 64, L"%04d-%02d-%02d_%02d-%02d-%02d",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    std::wstring path = dir + L"\\screenshot_" + ts + L".png";
    if (save_screenshot_png(g_ctx, scene_tex, (UINT)canvas_w, (UINT)canvas_h, path.c_str())) {
        snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("rec.screenshot_saved"));
        st.status_msg_until = ImGui::GetTime() + 3.0;
        std::printf("[ui] screenshot saved: %ls\n", path.c_str());
    }
}

void ui_action_toggle_stream(UIState& st, AppSettings& settings, Streamer& streamer, const Scene* scene) {
    StreamState ss = streamer.state();
    if (ss != StreamState::Idle && ss != StreamState::Error) { streamer.stop(); return; }
    if (resolve_ffmpeg_path(settings.ffmpeg_path).empty()) {
        st.show_ffmpeg_modal = true;
        st.ffmpeg_modal_open_pending = true;
        return;
    }
    if (settings.rtmp_url.empty()) {
        snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("stream.err_no_url"));
        st.status_msg_until = ImGui::GetTime() + 4.0;
        st.settings_page = 5;
        st.settings_backup = settings;
        st.show_settings = true;
        return;
    }
    if (!streamer.start(settings, scene)) {
        snprintf(st.status_msg, sizeof(st.status_msg), "%s: %s",
                 tr("stream.err_start"), streamer.last_error().c_str());
        st.status_msg_until = ImGui::GetTime() + 4.0;
    }
}

// ---- Controls ----
void build_controls_panel(Recorder& recorder, VcamOutput& vcam, Streamer& streamer, ReplayBuffer& replay,
                          AppSettings& settings, UIState& st,
                          ID3D11Texture2D* scene_tex, const Scene* scene, int canvas_w, int canvas_h) {
    ImGui::Begin(win_title("panel.controls", "PanelControls").c_str(), &st.show_controls);
    // 控制面板固定高度：压缩按钮内边距与行距，四路输出（含回放）开启时也不产生纵向滚动条。
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3.0f));

    if (!recorder.recording()) {
        if (ImGui::Button(tr("rec.start"), ImVec2(-1.0f, 0.0f))) ui_action_toggle_record(st, settings, recorder, scene);
    } else {
        if (recorder.paused()) {
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.3f, 1.0f), "%s  %.1fs",
                               tr("rec.paused"), recorder.elapsed_seconds());
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.2f, 0.2f, 1.0f), tr("rec.frames"),
                               recorder.elapsed_seconds(), (unsigned long long)recorder.frame_count());
        }
        std::wstring wp = recorder.current_path();
        size_t slash = wp.find_last_of(L"\\/");
        std::wstring base = (slash == std::wstring::npos) ? wp : wp.substr(slash + 1);
        ImGui::Text(tr("rec.file"), to_utf8(base).c_str());

        // OBS 风格：约 78% 蓝色停止 + 右侧方形暂停/恢复
        float avail = ImGui::GetContentRegionAvail().x;
        float stop_w = avail * 0.78f;
        float btn_w = avail - stop_w - ImGui::GetStyle().ItemSpacing.x;
        if (btn_w < 24.0f) btn_w = 24.0f;
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.42f, 0.90f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.52f, 1.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.32f, 0.80f, 1.0f));
        if (ImGui::Button(tr("rec.stop"), ImVec2(stop_w, 0.0f))) ui_action_toggle_record(st, settings, recorder, scene);
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button("##pause", ImVec2(btn_w, 0.0f))) ui_action_toggle_pause(recorder);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", recorder.paused() ? tr("rec.resume") : tr("rec.pause"));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pmin = ImGui::GetItemRectMin(), pmax = ImGui::GetItemRectMax();
        ImVec2 c((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
        float s = 5.0f, gap = 2.5f;
        if (recorder.paused()) {
            dl->AddTriangleFilled(ImVec2(c.x - s * 0.6f, c.y - s), ImVec2(c.x - s * 0.6f, c.y + s), ImVec2(c.x + s, c.y), IM_COL32(255, 255, 255, 255));
        } else {
            dl->AddRectFilled(ImVec2(c.x - gap - s, c.y - s), ImVec2(c.x - gap, c.y + s), IM_COL32(255, 255, 255, 255));
            dl->AddRectFilled(ImVec2(c.x + gap, c.y - s), ImVec2(c.x + gap + s, c.y + s), IM_COL32(255, 255, 255, 255));
        }
    }

    // 推流启停（独立于录制/虚拟摄像机，三者可任意并行）
    {
        StreamState ss = streamer.state();
        if (ss == StreamState::Idle || ss == StreamState::Error) {
            if (ImGui::Button(tr("stream.start"), ImVec2(-1.0f, 0.0f))) ui_action_toggle_stream(st, settings, streamer, scene);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.30f, 0.10f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.42f, 0.16f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.70f, 0.22f, 0.08f, 1.0f));
            if (ImGui::Button(tr("stream.stop"), ImVec2(-1.0f, 0.0f))) ui_action_toggle_stream(st, settings, streamer, scene);
            ImGui::PopStyleColor(3);
        }
    }

    // 虚拟摄像机启停（独立于录制）
    if (vcam.running()) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.30f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.70f, 0.40f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.45f, 0.25f, 1.0f));
        if (ImGui::Button(tr("vcam.stop"), ImVec2(-1.0f, 0.0f))) vcam.stop();
        ImGui::PopStyleColor(3);
    } else {
        if (ImGui::Button(tr("vcam.start"), ImVec2(-1.0f, 0.0f))) {
            VcamRegState rs = vcam.check_registration();
            if (rs == VcamRegState::MissingDll) {
                snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("vcam.err_missing_dll"));
                st.status_msg_until = ImGui::GetTime() + 4.0;
            } else if (rs == VcamRegState::Ready) {
                if (!vcam.start()) {
                    snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("vcam.err_start"));
                    st.status_msg_until = ImGui::GetTime() + 4.0;
                }
            } else {
                st.show_vcam_reg_modal = true;         // 未注册/旧路径 → 打开引导弹窗
                st.vcam_reg_modal_open_pending = true;
            }
        }
    }

    // 截屏
    if (ImGui::Button(tr("rec.screenshot"), ImVec2(-1.0f, 0.0f))) ui_action_screenshot(st, settings, scene_tex, canvas_w, canvas_h);

    // 回放缓冲（仅启用时显示）
    if (settings.replay_buffer_enabled) {
        if (replay.running()) {
            const bool is_saving = replay.saving();   // 缓存一次，避免 Begin/End 不平衡触发断言
            float rw = ImGui::GetContentRegionAvail().x * 0.5f - ImGui::GetStyle().ItemSpacing.x * 0.5f;
            if (ImGui::Button(tr("replay.stop"), ImVec2(rw, 0.0f))) replay.stop();
            ImGui::SameLine();
            if (is_saving) ImGui::BeginDisabled();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.30f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.70f, 0.40f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.45f, 0.25f, 1.0f));
            if (ImGui::Button(tr("replay.save"), ImVec2(rw, 0.0f))) replay.save_replay();
            ImGui::PopStyleColor(3);
            if (is_saving) ImGui::EndDisabled();
        } else {
            if (ImGui::Button(tr("replay.start"), ImVec2(-1.0f, 0.0f))) {
                AppSettings eff = settings;
                if (settings.follow_scene_resolution && scene) {
                    eff.canvas_width = scene->width;
                    eff.canvas_height = scene->height;
                    eff.fps = scene->fps;
                }
                if (!replay.start(eff)) {
                    snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("replay.err_start"));
                    st.status_msg_until = ImGui::GetTime() + 4.0;
                }
            }
        }
    }

    ImGui::Separator();

    if (ImGui::Button(tr("menu.open_recordings"), ImVec2(-1.0f, 0.0f))) {
        std::wstring dir = recordings_dir(settings);
        HINSTANCE r = ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32) std::printf("[ui] open recordings failed (%ld), path: %ls\n", (long)(INT_PTR)r, dir.c_str());
    }
    if (ImGui::Button(tr("menu.settings"), ImVec2(-1.0f, 0.0f))) {
        st.settings_backup = settings;
        st.show_settings = true;
    }
    ImGui::PopStyleVar(2);
    ImGui::End();
}

// ---- Scene Transitions（OBS 式独立停靠面板）----
void build_transitions_panel(UIState& st, AppSettings& settings) {
    ImGui::SetNextWindowSize(ImVec2(240.0f, 115.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin(win_title("panel.transitions", "PanelTransitions").c_str(), &st.show_transitions);

    bool changed = false;
    const char* types[] = { tr("settings.transition_none"), tr("settings.transition_fade") };
    int type_idx = settings.scene_transition_type == 1 ? 1 : 0;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##transitions_type", &type_idx, types, 2)) {
        settings.scene_transition_type = type_idx;
        changed = true;
    }

    ImGui::TextUnformatted(tr("panel.transitions.duration"));
    const bool no_trans = (settings.scene_transition_type == 0);
    if (no_trans) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(-38.0f);
    if (ImGui::InputInt("##transitions_ms", &settings.scene_transition_ms, 50, 50)) {
        if (settings.scene_transition_ms < 50) settings.scene_transition_ms = 50;
        if (settings.scene_transition_ms > 3000) settings.scene_transition_ms = 3000;
        changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("ms");
    if (no_trans) ImGui::EndDisabled();

    if (changed) save_settings(settings, settings_path().c_str());
    ImGui::End();
}

// ---- 菜单栏 ----
static void setup_default_dock_layout(ImGuiID dockspace_id, const ImVec2& size);

static void build_menu_bar(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                           SourceRegistry& registry, std::vector<std::shared_ptr<Z2ZSource>>& sources,
                           std::vector<ID3D11ShaderResourceView*>& textures,
                           AppSettings& settings) {
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu(tr("menu.file"))) {
            if (ImGui::MenuItem(tr("menu.new_project"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::NewProject;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            if (ImGui::MenuItem(tr("menu.open_project"))) {
                wchar_t path[MAX_PATH] = {};
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) {
                    g_last_project_path = path;
                    if (load_project(path, collection, registry, sources, textures, g_dev)) {
                        queue.clear(); st.selected = 0; st.camera_selected = false;
                        std::printf("[ui] loaded project\n");
                    }
                }
            }
            if (ImGui::MenuItem(tr("menu.save_project"))) {
                wchar_t path[MAX_PATH] = {};
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
                ofn.lpstrDefExt = L"z2z";
                ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
                if (GetSaveFileNameW(&ofn)) {
                    std::wstring sp = ensure_z2z_ext(path);
                    g_last_project_path = sp;
                    if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("menu.open_recordings"))) {
                std::wstring dir = recordings_dir(settings);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::MenuItem(tr("menu.settings"))) { st.settings_backup = settings; st.show_settings = true; }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("menu.exit"))) PostQuitMessage(0);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.edit"))) {
            bool can_copy = !st.camera_selected && st.selected != 0;
            if (ImGui::MenuItem(tr("menu.copy_layer"), nullptr, false, can_copy)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DuplicateLayer; c.layer = st.selected;
                queue.push(c);
            }
            if (ImGui::MenuItem(tr("menu.fit_canvas"), "Ctrl+F", false, !st.camera_selected && st.selected != 0)) {
                CompositionCommand c; c.type = CompositionCommand::Type::FitToCanvas; c.layer = st.selected;
                queue.push(c);
            }
            if (ImGui::MenuItem(tr("menu.reset_camera"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
                c.cam_pos = DirectX::XMFLOAT3{0, 0, -5}; c.cam_tgt = DirectX::XMFLOAT3{0, 0, 0}; c.fov = 60;
                queue.push(c);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.scene"))) {
            if (ImGui::MenuItem(tr("menu.new_scene"))) {
                open_comp_modal(st, collection, -1);
            }
            if (ImGui::MenuItem(tr("menu.delete_scene"), nullptr, false, collection.scenes.size() > 1)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = collection.active_index;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.view"))) {
            ImGui::MenuItem(tr("panel.preview"), nullptr, &st.show_preview);
            ImGui::MenuItem(tr("panel.scenes"), nullptr, &st.show_scenes);
            ImGui::MenuItem(tr("panel.layers"), nullptr, &st.show_layers);
            ImGui::MenuItem(tr("panel.properties"), nullptr, &st.show_properties);
            ImGui::MenuItem(tr("panel.mixer"), nullptr, &st.show_mixer);
            ImGui::MenuItem(tr("panel.transitions"), nullptr, &st.show_transitions);
            ImGui::MenuItem(tr("panel.controls"), nullptr, &st.show_controls);
            plugin_ui_build_view_extensions_menu();
            ImGui::Separator();
            ImGui::MenuItem(tr("menu.status_bar"), nullptr, &st.show_status_bar);
            if (ImGui::MenuItem(tr("menu.snap_2d"), nullptr, &settings.snap_2d)) {
                save_settings(settings, settings_path().c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("menu.reset_layout"))) {
                setup_default_dock_layout(ImGui::GetID("MainDockSpace"),
                    ImVec2(ImGui::GetMainViewport()->WorkSize.x, ImGui::GetMainViewport()->WorkSize.y));
            }
            ImGui::EndMenu();
        }
        plugin_ui_build_tools_menu();
        if (ImGui::BeginMenu(tr("menu.help"))) {
            if (ImGui::MenuItem(tr("menu.diagnostics"))) {
                st.show_diagnostics = true;
                st.diag_notice.clear();
                st.diag_notice_ok = false;
            }
            ImGui::EndMenu();
        }
        plugin_ui_build_top_menus();
        ImGui::EndMainMenuBar();
    }
}

// ---- 状态栏 ----
static void build_status_bar(const SceneCollection& collection, const Recorder& recorder,
                             const VcamOutput& vcam, const Streamer& streamer, const ReplayBuffer& replay,
                             bool replay_enabled, UIState& st, int canvas_w, int canvas_h, int canvas_fps) {
    const float status_h = 28.0f;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGuiWindowFlags sb_flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::BeginViewportSideBar("##StatusBar", vp, ImGuiDir_Down, status_h, sb_flags)) {
        ImGui::End();
        return;
    }

    // 实时渲染帧率（平滑移动平均，避免数字狂闪）
    static double s_fps = 0.0;
    static double s_fps_last = 0.0;
    double now = ImGui::GetTime();
    if (s_fps_last > 0.0) {
        double dt = now - s_fps_last;
        if (dt > 0.0) {
            double inst = 1.0 / dt;
            s_fps = (s_fps > 0.0) ? (s_fps * 0.9 + inst * 0.1) : inst;
        }
    }
    s_fps_last = now;

    if (st.status_msg[0] != '\0' && ImGui::GetTime() < st.status_msg_until) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", st.status_msg);
    } else {
        const char* scn = collection.active() ? collection.active()->name.c_str() : "?";
        const char* rstate = recorder.paused() ? tr("status.paused")
                          : (recorder.recording() ? tr("status.rec") : tr("status.idle"));
        ImGui::Text(tr("status.fmt"), scn, canvas_w, canvas_h,
                    canvas_fps, rstate);
    }

    // 右侧：录制计时 + 虚拟摄像机 + 推流 + FPS
    float right_w = 520.0f;
    float avail = ImGui::GetContentRegionAvail().x;
    if (avail > right_w + 20.0f) {
        ImGui::SameLine(avail - right_w);
        if (recorder.recording()) {
            ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "\xE2\x97\x8F");  // 红色圆点
            ImGui::SameLine();
            int secs = (int)recorder.elapsed_seconds();
            int hh = secs / 3600, mm = (secs % 3600) / 60, ss = secs % 60;
            ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "%s %02d:%02d:%02d", tr("status.rec"), hh, mm, ss);
        } else {
            ImGui::TextDisabled("%s", tr("status.idle"));
        }
        ImGui::SameLine();
        if (vcam.running())
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "%s", tr("settings.vcam"));
        else
            ImGui::TextDisabled("%s", tr("settings.vcam"));
        ImGui::SameLine();
        if (replay_enabled) {
            if (replay.running())
                ImGui::TextColored(ImVec4(0.35f, 0.75f, 1.0f, 1.0f), "%s", tr("diag.label_replay"));
            else
                ImGui::TextDisabled("%s", tr("diag.label_replay"));
            ImGui::SameLine();
        }
        {
            StreamState ss = streamer.state();
            if (ss == StreamState::Live) {
                int secs = (int)streamer.elapsed_seconds();
                int hh = secs / 3600, mm = (secs % 3600) / 60, ss2 = secs % 60;
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.15f, 1.0f), "%s %s %02d:%02d:%02d",
                                   "\xE2\x97\x8F", tr("diag.label_streaming"), hh, mm, ss2);
                if (streamer.dropped_frames() > 0) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f),
                                       tr("stream.dropped"), (unsigned long long)streamer.dropped_frames());
                }
            } else if (ss == StreamState::Connecting) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%s...", tr("stream.connecting"));
            } else {
                ImGui::TextDisabled("%s", tr("diag.label_streaming"));
            }
        }
        ImGui::SameLine();
        ImGui::Text("%.1f %s", s_fps, tr("settings.fps"));
    }
    ImGui::End();
}

// ---- 快捷键 ----
static void handle_shortcuts(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                             const std::vector<std::shared_ptr<Z2ZSource>>& source_list, History& history) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || st.show_settings || st.show_window_picker || st.show_comp_modal || st.show_rename_scene) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayer; c.layer = st.selected;
        queue.push(c); st.selected = 0;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::DuplicateLayer; c.layer = st.selected;
        queue.push(c);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::FitToCanvas; c.layer = st.selected;
        queue.push(c);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (g_last_project_path.empty()) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
            ofn.lpstrDefExt = L"z2z";
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            if (GetSaveFileNameW(&ofn)) {
                std::wstring sp = ensure_z2z_ext(path);
                g_last_project_path = sp;
                if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
            }
        } else {
            std::wstring sp = ensure_z2z_ext(g_last_project_path);
            if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
        }
    }
    // Ctrl+Z 撤销 / Ctrl+Y 重做
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        std::string snap;
        if (history.undo(serialize_collection(collection), snap)) {
            deserialize_collection(snap, collection, source_list, g_dev);
            st.selected = 0; st.camera_selected = false;
        }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        std::string snap;
        if (history.redo(serialize_collection(collection), snap)) {
            deserialize_collection(snap, collection, source_list, g_dev);
            st.selected = 0; st.camera_selected = false;
        }
    }
    if (io.KeyCtrl) {
        const bool prev = ImGui::IsKeyPressed(ImGuiKey_PageUp, false);
        const bool next = ImGui::IsKeyPressed(ImGuiKey_PageDown, false);
        if ((prev || next) && collection.scenes.size() > 1) {
            const int n = (int)collection.scenes.size();
            const int target = (collection.active_index + (next ? 1 : -1) + n) % n;
            ui_switch_scene(st, collection, queue, target);
        }
    }
}

// ---- 「添加场景」模态弹窗 ----
static void open_comp_modal(UIState& st, const SceneCollection& collection, int edit_scene) {
    st.comp_edit_scene = edit_scene;
    st.comp_focus = true;
    int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
    if (edit_scene < 0) {
        int n = (int)collection.scenes.size() + 1;
        snprintf(st.comp_name, sizeof(st.comp_name), "%s %d", tr("scene.default_name"), n);
        st.comp_width = (mw > 0) ? mw : 1920;
        st.comp_height = (mh > 0) ? mh : 1080;
        st.comp_fps = 60;
        st.comp_preset = 0;
        st.comp_bg[0] = 0.10f; st.comp_bg[1] = 0.10f; st.comp_bg[2] = 0.12f; st.comp_bg[3] = 1.0f;
    } else if (edit_scene < (int)collection.scenes.size()) {
        const Scene& s = collection.scenes[edit_scene];
        snprintf(st.comp_name, sizeof(st.comp_name), "%s", s.name.c_str());
        st.comp_width = s.width; st.comp_height = s.height; st.comp_fps = s.fps;
        for (int i = 0; i < 4; ++i) st.comp_bg[i] = s.bg_color[i];
        st.comp_preset = 5;
    }
    st.show_comp_modal = true;
}

static void build_comp_modal(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                             const Recorder& recorder) {
    if (!st.show_comp_modal) return;
    const char* title = (st.comp_edit_scene < 0) ? tr("scene.new_comp") : tr("scene.comp_settings");
    z2z_prepare_modal_center();
    ImGui::OpenPopup(title);
    bool open = true;
    if (ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        bool recording = recorder.recording();
        ImGui::SetNextItemWidth(240.0f);
        if (st.comp_focus) { ImGui::SetKeyboardFocusHere(-1); st.comp_focus = false; }
        ImGui::InputText(tr("scene.name"), st.comp_name, sizeof(st.comp_name));

        if (recording)
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "%s", tr("comp.locked_recording"));

        if (recording) ImGui::BeginDisabled();
        const char* presets[] = {tr("comp.preset_monitor"), "1920x1080", "2560x1440", "1280x720", "1080x1920", tr("comp.preset_custom")};
        if (ImGui::Combo(tr("comp.preset"), &st.comp_preset, presets, 6)) {
            int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
            switch (st.comp_preset) {
                case 0: st.comp_width = (mw > 0) ? mw : 1920; st.comp_height = (mh > 0) ? mh : 1080; break;
                case 1: st.comp_width = 1920; st.comp_height = 1080; break;
                case 2: st.comp_width = 2560; st.comp_height = 1440; break;
                case 3: st.comp_width = 1280; st.comp_height = 720; break;
                case 4: st.comp_width = 1080; st.comp_height = 1920; break;
                default: break;
            }
        }
        if (st.comp_preset == 5) {
            ImGui::InputInt(tr("comp.width"), &st.comp_width);
            ImGui::InputInt(tr("comp.height"), &st.comp_height);
        } else {
            ImGui::TextDisabled("%s: %d x %d", tr("comp.resolution"), st.comp_width, st.comp_height);
        }

        const char* fpsv[] = {"30", "60", tr("comp.preset_custom")};
        int fidx = (st.comp_fps == 30) ? 0 : (st.comp_fps == 60 ? 1 : 2);
        if (ImGui::Combo(tr("comp.fps"), &fidx, fpsv, 3)) {
            if (fidx == 0) st.comp_fps = 30; else if (fidx == 1) st.comp_fps = 60;
        }
        if (fidx == 2) ImGui::InputInt("##comp_fps_custom", &st.comp_fps);
        if (recording) ImGui::EndDisabled();

        ImGui::ColorEdit3(tr("comp.bg"), st.comp_bg);

        bool name_empty = (st.comp_name[0] == '\0');
        bool confirm = false;
        if (name_empty) ImGui::BeginDisabled();
        if (ImGui::Button(tr("scene.add_ok"))) confirm = true;
        if (name_empty) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("scene.add_cancel"))) st.show_comp_modal = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) st.show_comp_modal = false;
        if (confirm && !name_empty) {
            CompositionCommand c;
            if (st.comp_edit_scene < 0) {
                c.type = CompositionCommand::Type::NewScene;
                c.name = st.comp_name;
            } else {
                c.type = CompositionCommand::Type::SetComp;
                c.index = st.comp_edit_scene;
                if (collection.scenes[st.comp_edit_scene].name != st.comp_name) {
                    CompositionCommand rn; rn.type = CompositionCommand::Type::RenameScene;
                    rn.index = st.comp_edit_scene; rn.name = st.comp_name;
                    queue.push(rn);
                }
            }
            c.comp_width = st.comp_width; c.comp_height = st.comp_height; c.comp_fps = st.comp_fps;
            for (int i = 0; i < 4; ++i) c.comp_bg[i] = st.comp_bg[i];
            queue.push(c);
            st.show_comp_modal = false;
            st.selected = 0; st.camera_selected = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_comp_modal = false;
}

static void build_rename_scene_modal(UIState& st, CompositionCommandQueue& queue) {
    if (!st.show_rename_scene) return;
    z2z_prepare_modal_center();
    ImGui::OpenPopup(tr("scene.rename_title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("scene.rename_title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        ImGui::SetNextItemWidth(240.0f);
        if (st.rename_scene_focus) { ImGui::SetKeyboardFocusHere(-1); st.rename_scene_focus = false; }
        bool enter = ImGui::InputText("##rename", st.rename_scene_name, sizeof(st.rename_scene_name), ImGuiInputTextFlags_EnterReturnsTrue);
        bool name_empty = (st.rename_scene_name[0] == '\0');
        bool confirm = false;
        if (name_empty) ImGui::BeginDisabled();
        if (ImGui::Button(tr("scene.add_ok"))) confirm = true;
        if (name_empty) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("scene.add_cancel"))) st.show_rename_scene = false;
        if (enter && !name_empty) confirm = true;
        if (confirm && !name_empty) {
            CompositionCommand c; c.type = CompositionCommand::Type::RenameScene;
            c.index = st.rename_scene_index; c.name = st.rename_scene_name;
            queue.push(c);
            st.show_rename_scene = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_rename_scene = false;
}

// ---- 录制失败模态提示 ----
static void build_rec_error_modal(UIState& st) {
    if (!st.show_rec_error) return;
    z2z_prepare_modal_center();
    ImGui::OpenPopup(tr("rec.error_title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("rec.error_title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        ImGui::TextWrapped("%s", st.rec_error_msg.c_str());
        ImGui::Separator();
        if (ImGui::Button(tr("rec.error_ok"), ImVec2(120.0f, 0.0f))) st.show_rec_error = false;
        ImGui::EndPopup();
    }
    if (!open) st.show_rec_error = false;
}

// ---- FFmpeg 缺失拦截弹窗 ----
static void build_ffmpeg_missing_modal(UIState& st, AppSettings& settings) {
    if (!st.show_ffmpeg_modal) return;
    if (st.ffmpeg_modal_open_pending) {
        z2z_prepare_modal_center();
        ImGui::OpenPopup("##FfmpegMissingModal");
        st.ffmpeg_modal_open_pending = false;
    }
    bool open = true;
    if (ImGui::BeginPopupModal("##FfmpegMissingModal", &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", tr("ffmpeg.not_found"));
        ImGui::Separator();

        FfmpegInstallState fs = ffmpeg_install_state();
        if (fs.status == 1 || fs.status == 2) {
            float frac = (fs.total > 0) ? (float)fs.downloaded / (float)fs.total : 0.0f;
            ImGui::Text("%s", (fs.status == 1) ? tr("ffmpeg.downloading") : tr("ffmpeg.extracting"));
            ImGui::ProgressBar(frac, ImVec2(-1, 0));
            if (fs.total > 0) ImGui::Text("%.1f / %.1f MB", fs.downloaded / 1048576.0f, fs.total / 1048576.0f);
            if (ImGui::Button(tr("ffmpeg.cancel"), ImVec2(120, 0))) cancel_ffmpeg_install();
        } else if (fs.status == 3) {
            ImGui::Text("%s", tr("ffmpeg.done"));
        } else if (fs.status == 4) {
            ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s", tr("ffmpeg.failed"));
            if (!fs.error.empty()) ImGui::TextWrapped("%s", fs.error.c_str());
            if (ImGui::Button(tr("ffmpeg.download"), ImVec2(160, 0))) start_ffmpeg_install();
            ImGui::SameLine();
            if (ImGui::Button(tr("ffmpeg.browse"), ImVec2(160, 0))) {
                wchar_t buf[MAX_PATH] = {};
                OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"ffmpeg.exe\0ffmpeg.exe\0\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) {
                    settings.ffmpeg_path = utf8_from_wide(buf);
                    save_settings(settings, settings_path().c_str());
                }
            }
        } else {
            if (ImGui::Button(tr("ffmpeg.download"), ImVec2(200, 0))) start_ffmpeg_install();
            ImGui::SameLine();
            if (ImGui::Button(tr("ffmpeg.open_page"), ImVec2(180, 0)))
                ShellExecuteW(nullptr, L"open", L"https://www.gyan.dev/ffmpeg/builds/", nullptr, nullptr, SW_SHOW);
            ImGui::SameLine();
            if (ImGui::Button(tr("ffmpeg.browse"), ImVec2(180, 0))) {
                wchar_t buf[MAX_PATH] = {};
                OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"ffmpeg.exe\0ffmpeg.exe\0\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) { settings.ffmpeg_path = utf8_from_wide(buf); save_settings(settings, settings_path().c_str()); }
            }
        }
        ImGui::Separator();
        if (ImGui::Button(tr("rec.error_ok"), ImVec2(120, 0))) st.show_ffmpeg_modal = false;
        ImGui::EndPopup();
    }
    if (!open) st.show_ffmpeg_modal = false;
}

// ---- 虚拟摄像机注册引导弹窗（单次 UAC 双位宽注册后直接启动）----
static void build_vcam_reg_modal(UIState& st, VcamOutput& vcam) {
    if (!st.show_vcam_reg_modal) return;
    const std::string title = std::string(tr("vcam.reg_modal_title")) + "###VcamRegModal";
    if (st.vcam_reg_modal_open_pending) {
        z2z_prepare_modal_center();
        ImGui::OpenPopup(title.c_str());
        st.vcam_reg_modal_open_pending = false;
    }
    bool open = true;
    if (ImGui::BeginPopupModal(title.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        ImGui::TextWrapped("%s", tr("vcam.reg_prompt"));
        ImGui::Separator();
        if (ImGui::Button(tr("vcam.reg_and_start"), ImVec2(200.0f, 0.0f))) {
            const bool ok = vcam.register_drivers();  // 单次 UAC（阻塞，等待提权进程结束）
            if (ok) vcam.start();
            st.show_vcam_reg_modal = false;
            if (!ok) {
                snprintf(st.status_msg, sizeof(st.status_msg), "%s: %s",
                         tr("vcam.err_register"), vcam.last_error().c_str());
                st.status_msg_until = ImGui::GetTime() + 4.0;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("btn.cancel"))) st.show_vcam_reg_modal = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) st.show_vcam_reg_modal = false;
        ImGui::EndPopup();
    }
    if (!open) st.show_vcam_reg_modal = false;
}

// ---- 默认工作区布局（DockBuilder）----
static void setup_default_dock_layout(ImGuiID dockspace_id, const ImVec2& size) {
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, size);

    ImGuiID main_id = dockspace_id;
    ImGuiID right_id = ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Right, 0.225f, nullptr, &main_id);   // 属性 22.5% | 预览 77.5%
    ImGuiID bottom_id = ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Down, 0.32f, nullptr, &main_id);     // 底部 32% | 顶部 68%
    // 底部四栏：场景 17.5% | 图层 41.25% | 混音器 20.6% | 控制 20.6%
    // 混音器与控制使用等宽分配：控制 = 剩余宽度 * 0.25，混音器 = 剩余宽度 * (1/3)。
    ImGuiID scenes_id = ImGui::DockBuilderSplitNode(bottom_id, ImGuiDir_Left, 0.175f, nullptr, &bottom_id);
    ImGuiID controls_id = ImGui::DockBuilderSplitNode(bottom_id, ImGuiDir_Right, 0.25f, nullptr, &bottom_id);
    ImGuiID mixer_id = ImGui::DockBuilderSplitNode(bottom_id, ImGuiDir_Right, (1.0f / 3.0f), nullptr, &bottom_id);
    ImGuiID layers_id = bottom_id;

    ImGui::DockBuilderDockWindow(win_title("panel.preview", "PanelPreview").c_str(), main_id);
    ImGui::DockBuilderDockWindow(win_title("panel.properties", "PanelProperties").c_str(), right_id);
    ImGui::DockBuilderDockWindow(win_title("panel.scenes", "PanelScenes").c_str(), scenes_id);
    ImGui::DockBuilderDockWindow(win_title("panel.layers", "PanelLayers").c_str(), layers_id);
    ImGui::DockBuilderDockWindow(win_title("panel.mixer", "PanelMixer").c_str(), mixer_id);
    ImGui::DockBuilderDockWindow(win_title("panel.controls", "PanelControls").c_str(), controls_id);
    ImGui::DockBuilderFinish(dockspace_id);
}

static std::string diag_server_host(const std::string& url) {
    const size_t scheme = url.find("://");
    const size_t start = (scheme == std::string::npos) ? 0 : scheme + 3;
    size_t end = url.find('/', start);
    if (end == std::string::npos) end = url.size();
    std::string host = url.substr(start, end - start);
    const size_t at = host.rfind('@');
    if (at != std::string::npos) host = host.substr(at + 1);
    return host;
}

static std::string diag_stream_state_name(StreamState s) {
    switch (s) {
    case StreamState::Connecting: return "connecting";
    case StreamState::Live: return "live";
    case StreamState::Error: return "error";
    default: return "idle";
    }
}

static void build_diagnostics_window(UIState& st, const SceneCollection& collection,
                                     Recorder& recorder, VcamOutput& vcam, Streamer& streamer,
                                     ReplayBuffer& replay, AppSettings& settings,
                                     int canvas_w, int canvas_h, int canvas_fps) {
    if (!st.show_diagnostics) return;
    ImGui::SetNextWindowSize(ImVec2(720.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(win_title("diag.title", "DiagWindow").c_str(), &st.show_diagnostics,
                      ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    z2z_clamp_floating_window();

    static std::string s_gpu;
    if (s_gpu.empty()) s_gpu = diag_gpu_name(g_dev);

    DiagInfo info;
    info.gpu = s_gpu;
    info.canvas_w = canvas_w;
    info.canvas_h = canvas_h;
    info.canvas_fps = canvas_fps;
    info.scene_count = (int)collection.scenes.size();
    const Scene* scene = collection.active();
    info.active_scene = scene ? scene->name : "-";
    info.layer_count = scene ? (int)scene->layers().size() : 0;

    std::string rec = recorder.recording() ? (recorder.paused() ? "recording (paused)" : "recording") : "idle";
    rec += "; backend=";
    rec += settings.recording_backend == 0 ? "Media Foundation" : "FFmpeg";
    rec += "; encoder=";
    if (settings.recording_backend == 0) {
        rec += "MF H.264 (hardware-first, software fallback)";
    } else {
        const std::string enc = settings.encoder.empty() ? "libx264" : settings.encoder;
        const bool hw = enc.find("nvenc") != std::string::npos ||
                        enc.find("amf") != std::string::npos ||
                        enc.find("qsv") != std::string::npos;
        rec += enc;
        rec += hw ? " (hardware)" : " (software)";
    }
    if (settings.enable_audio_recording) {
        rec += "; audio=on";
        if (settings.record_multitrack_audio) {
            if (settings.recording_backend == 0)
                rec += "; multitrack=on (regular MP4, not fMP4)";
            else
                rec += "; multitrack=on (FFmpeg backend uses single audio)";
        } else {
            rec += "; multitrack=off";
        }
    } else {
        rec += "; audio=off; multitrack=off";
    }
    info.recording = rec;

    info.replay = replay.running() ? "running" : (settings.replay_buffer_enabled ? "armed" : "disabled");
    if (settings.replay_buffer_enabled)
        info.replay += " (" + std::to_string(settings.replay_buffer_seconds) + "s)";

    info.streaming = diag_stream_state_name(streamer.state());
    const std::string host = diag_server_host(settings.rtmp_url);
    info.streaming += "; server=";
    info.streaming += host.empty() ? "not configured" : host;

    info.vcam = vcam.running() ? "running" : "stopped";

    const std::string summary = diag_build_summary(info, settings.rtmp_key);

    ImGui::BeginChild("##diag_summary", ImVec2(0.0f, 210.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::TextUnformatted(summary.c_str());
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::TextUnformatted(tr("diag.recent_logs"));
    const float footer_h = ImGui::GetFrameHeightWithSpacing() + 8.0f;
    ImGui::BeginChild("##diag_logs", ImVec2(0.0f, -footer_h), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    // 上一帧位于底部（含首次打开）时，本次追加后自动跟随最新日志；用户上翻后不抢滚动。
    const bool follow_latest = (ImGui::GetScrollMaxY() - ImGui::GetScrollY()) <= 2.0f;
    const std::vector<std::string> logs = diag_logs_snapshot();
    if (logs.empty()) {
        ImGui::TextDisabled("-");
    } else {
        for (const auto& line : logs) {
            const std::string safe = diag_sanitize(line, settings.rtmp_key);
            ImGui::TextUnformatted(safe.c_str());
        }
        if (follow_latest) ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();

    if (ImGui::Button(tr("diag.copy"))) {
        // 复制时才生成完整报告；diag_build_report 会先补记未落的重复行摘要。
        const std::string report = diag_build_report(info, settings.rtmp_key);
        ImGui::SetClipboardText(report.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("diag.export"))) {
        const std::string report = diag_build_report(info, settings.rtmp_key);
        SYSTEMTIME lt{};
        GetLocalTime(&lt);
        wchar_t fn[64] = {};
        swprintf(fn, 64, L"z2z_diag_%04d%02d%02d_%02d%02d%02d.txt",
                 (int)lt.wYear, (int)lt.wMonth, (int)lt.wDay,
                 (int)lt.wHour, (int)lt.wMinute, (int)lt.wSecond);
        const std::wstring full = exe_dir() + L"\\" + fn;
        std::ofstream ofs(full, std::ios::binary);
        bool ok = false;
        if (ofs) {
            ofs.write(report.data(), (std::streamsize)report.size());
            ok = ofs.good();
        }
        if (ok) {
            const std::string fn_utf8 = to_utf8(fn);
            char msg[512] = {};
            snprintf(msg, sizeof(msg), tr("diag.exported"), fn_utf8.c_str());
            st.diag_notice = msg;
            st.diag_notice_ok = true;
            diag_log("diag", "report exported: %s", fn_utf8.c_str());
        } else {
            st.diag_notice = tr("diag.export_failed");
            st.diag_notice_ok = false;
        }
    }
    if (!st.diag_notice.empty()) {
        ImGui::SameLine();
        const ImVec4 col = st.diag_notice_ok ? ImVec4(0.4f, 1.0f, 0.5f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
        ImGui::TextColored(col, "%s", st.diag_notice.c_str());
    }
    ImGui::End();
}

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
              const std::shared_ptr<UpdateInfo>& update_info) {
    st.ui_gesture_active = false;
    extern SourceRegistry* g_ui_source_registry;
    extern std::vector<std::shared_ptr<Z2ZSource>>* g_ui_source_list;
    g_ui_source_registry = &registry;
    g_ui_source_list = &source_list;

    // 语言切换延迟到帧首应用：避免帧中 i18n_load() 清空 g_strings 使已返回的 tr() 指针失效（切中文崩溃根因）
    if (!st.pending_language.empty()) {
        i18n_load(st.pending_language);
        st.pending_language.clear();
    }
    refresh_window_title();

    build_menu_bar(st, collection, queue, registry, source_list, textures, settings);
    handle_shortcuts(st, collection, queue, source_list, history);

    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    float cw = (float)(rc.right - rc.left), ch = (float)(rc.bottom - rc.top);
    if (cw < 400.0f || ch < 300.0f) return;

    Scene* scene = collection.active();
    if (!scene) return;

    // ---- 主 DockSpace：覆盖主视口，顶部菜单栏/底部状态栏由 ViewportSideBar 自动避让 ----
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
    if (!st.layout_initialized) {
        if (!saved_layout_is_current())
            setup_default_dock_layout(dockspace_id, vp->WorkSize);
        st.layout_initialized = true;
    }
    ImGui::DockSpaceOverViewport(dockspace_id, vp, ImGuiDockNodeFlags_None);

    // ---- 6 个可停靠面板 ----
    if (st.show_preview) build_preview_panel(st, *scene, queue, scene_srv, canvas_w, canvas_h, settings);
    else g_cam_drag = false;
    if (st.show_scenes) build_scenes_panel(st, collection, queue, registry, source_list, textures);
    if (st.show_layers) build_layers_panel(st, *scene, collection, queue, source_list, registry, textures);
    if (st.show_properties) build_properties_panel(st, *scene, collection, queue, source_list, mixer, canvas_w, canvas_h);
    if (st.show_mixer) build_mixer_panel(st, *scene, queue, mixer);
    if (st.show_transitions) build_transitions_panel(st, settings);
    if (st.show_controls) build_controls_panel(recorder, vcam, streamer, replay, settings, st, scene_tex, scene, canvas_w, canvas_h);
    plugin_ui_render_panels();

    // ---- 底部状态栏（ViewportSideBar：固定于主视口底边）----
    if (st.show_status_bar) {
        if (replay.take_saved_notice()) {
            snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("replay.saved"));
            st.status_msg_until = ImGui::GetTime() + 3.0;
        }
        build_status_bar(collection, recorder, vcam, streamer, replay, settings.replay_buffer_enabled, st, canvas_w, canvas_h, canvas_fps);
    }

    if (st.show_window_picker) {
        ImGui::Begin(win_title("add.select_window", "WindowPicker").c_str(), &st.show_window_picker);
        auto wins = enum_visible_windows(g_hwnd);
        for (auto& w : wins) {
            std::string t = to_utf8(w.title);
            if (ImGui::Selectable(t.c_str())) {
                auto src = std::make_shared<WindowCaptureSource>();
                src->name = t;
                if (src->init(g_dev, g_ctx, w.hwnd)) {
                    registry.add(src);
                    source_list.push_back(src);
                    CompositionCommand c; c.type = CompositionCommand::Type::AddWindowCapture;
                    c.source = src->id; c.window_props = src->window_props();
                    c.name = st.pending_create_name.empty() ? t : st.pending_create_name;
                    c.visible = st.pending_create_visible;
                    queue.push(c);
                }
                st.show_window_picker = false;
            }
        }
        if (wins.empty()) ImGui::Text("%s", tr("no_windows"));
        ImGui::End();
    }

    ui_settings_set_replay_running(replay.running());
    ui_settings_set_outputs_active(recorder.recording() || vcam.running() || streamer.streaming() || replay.running());
    build_settings_modal(st, settings, recorder, vcam, streamer, scene, update_info);
    build_comp_modal(st, collection, queue, recorder);
    build_rename_scene_modal(st, queue);
    build_update_modal(st, settings, update_info);
    build_rec_error_modal(st);
    build_ffmpeg_missing_modal(st, settings);
    build_vcam_reg_modal(st, vcam);
    build_diagnostics_window(st, collection, recorder, vcam, streamer, replay, settings,
                             canvas_w, canvas_h, canvas_fps);

    // 插件确认弹窗必须挂在稳定的窗口 ID 作用域内；否则多视口下会落到浮动面板/
    // FallbackWindow 的 ID 栈，出现“只有灰罩、看不到弹窗”。
    {
        ImGuiViewport* main_vp = ImGui::GetMainViewport();
        if (main_vp) {
            ImGui::SetNextWindowViewport(main_vp->ID);
            ImGui::SetNextWindowPos(main_vp->GetCenter(), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(1.0f, 1.0f), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
            ImGui::Begin("##z2z_plugin_confirm_host", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
            plugin_ui_render_confirm_dialogs();
            ImGui::End();
            ImGui::PopStyleVar(2);
        } else {
            plugin_ui_render_confirm_dialogs();
        }
    }

    // 显式手势状态：任一 ImGui 控件激活、视口左键拖拽、或右键拖摄像机
    st.ui_gesture_active = ImGui::IsAnyItemActive() || g_drag_layer != 0 || g_cam_drag || g_resize_active;
}

} // namespace z2z
