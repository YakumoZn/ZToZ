#include "ui_internal.h"
#include "compositor.h"
#include "media_source.h"
#include "browser_source.h"
#include "browser_installer.h"
#include "window_capture.h"
#include "game_capture.h"
#include "capture.h"
#include "camera_source.h"
#include "plugin_manager.h"
#include <cctype>
#include <cmath>

namespace z2z {

// ui_layers.cpp 每帧写入，供插件源属性编辑创建/替换 SourceRegistry 条目。
extern SourceRegistry* g_ui_source_registry;
extern std::vector<std::shared_ptr<Z2ZSource>>* g_ui_source_list;

// 属性两栏辅助：左列标签 + 右列控件（填满），解决标签被裁切问题
void prop_cell(const char* label) {
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

struct TargetWinMeta { std::string exe, cls, title; DWORD pid = 0; };
static std::vector<TargetWinMeta> s_target_cache;
static bool s_target_dirty = true;

static std::vector<TargetWinMeta> enum_target_windows() {
    std::vector<TargetWinMeta> out;
    for (auto& w : enum_visible_windows(g_hwnd, true)) {
        TargetWinMeta m; m.title = to_utf8(w.title);
        if (IsIconic(w.hwnd)) m.title += " (最小化)";
        wchar_t cls[128] = {}; GetClassNameW(w.hwnd, cls, 128); m.cls = to_utf8(cls);
        GetWindowThreadProcessId(w.hwnd, &m.pid);
        if (m.pid) {
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, m.pid);
            if (h) { wchar_t path[MAX_PATH] = {}; DWORD n = MAX_PATH;
                if (QueryFullProcessImageNameW(h, 0, path, &n)) {
                    std::wstring p(path); size_t s = p.find_last_of(L"\\/");
                    m.exe = to_utf8(s == std::wstring::npos ? p : p.substr(s + 1));
                }
                CloseHandle(h);
            }
        }
        out.push_back(std::move(m));
    }
    return out;
}

// OBS 同款目标窗口下拉选择器 + 旁置刷新按钮
static bool target_window_combo(std::string& exe, std::string& cls, std::string& title) {
    std::string preview = exe.empty() ? "" : ("[" + exe + "] " + title);
    if (preview.empty() && !title.empty()) preview = title;
    bool changed = false;
    if (ImGui::SmallButton(tr("window.refresh"))) { s_target_cache = enum_target_windows(); s_target_dirty = false; }
    ImGui::SameLine();
    if (ImGui::BeginCombo(tr("window.target"), preview.empty() ? tr("window.select_target") : preview.c_str())) {
        if (s_target_dirty) { s_target_cache = enum_target_windows(); s_target_dirty = false; }
        for (auto& w : s_target_cache) {
            std::string item = "[" + w.exe + "] " + w.title;
            if (ImGui::Selectable(item.c_str(), false)) {
                exe = w.exe; cls = w.cls; title = w.title; changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

static void build_audio_panel(UIState& st, Layer* l, Scene& scene, CompositionCommandQueue& queue,
                              AudioMixer& mixer, int canvas_w, int canvas_h) {
    // 采集类型
    const char* kinds[] = {tr("audio.loopback"), tr("audio.microphone"), tr("audio.process_loopback")};
    int kidx = (l->audio_kind == AudioCaptureKind::Microphone) ? 1 :
               (l->audio_kind == AudioCaptureKind::ProcessLoopback) ? 2 : 0;
    if (ImGui::Combo(tr("audio.kind"), &kidx, kinds, 3)) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = (kidx == 0) ? AudioCaptureKind::DesktopLoopback :
                       (kidx == 1) ? AudioCaptureKind::Microphone : AudioCaptureKind::ProcessLoopback;
        c.audio_device_id = ""; c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
        st.audio_devices_stale = true;
    }

    if (l->audio_kind == AudioCaptureKind::ProcessLoopback) {
        // 目标进程/窗口下拉（按 [exe] 标题 (PID)），允许重选
        std::string preview = l->audio_device_id;   // 存 PID 字符串
        if (ImGui::SmallButton(tr("window.refresh"))) { s_target_cache = enum_target_windows(); s_target_dirty = false; }
        ImGui::SameLine();
        if (ImGui::BeginCombo(tr("audio.process_target"), preview.c_str())) {
            if (s_target_dirty) { s_target_cache = enum_target_windows(); s_target_dirty = false; }
            for (auto& w : s_target_cache) {
                std::string item = "[" + w.exe + "] " + w.title + " (" + std::to_string(w.pid) + ")";
                std::string pidstr = std::to_string(w.pid);
                if (ImGui::Selectable(item.c_str(), l->audio_device_id == pidstr)) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                    c.audio_kind = l->audio_kind; c.audio_device_id = pidstr;
                    c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
                    c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                    queue.push(c);
                }
            }
            ImGui::EndCombo();
        }
    } else {
        // 设备选择（缓存列表，仅打开下拉时刷新；预览显示友好名称）
        bool loopback = (l->audio_kind == AudioCaptureKind::DesktopLoopback);
        std::string preview = l->audio_device_id.empty() ? tr("audio.default_device") : l->audio_device_id;
        if (!st.audio_devices_stale && st.audio_devices_kind == l->audio_kind) {
            for (auto& d : st.audio_devices)
                if (d.id == l->audio_device_id) { preview = d.name; break; }
        }
        if (ImGui::BeginCombo(tr("audio.device"), preview.c_str())) {
            if (st.audio_devices_stale || st.audio_devices_kind != l->audio_kind) {
                st.audio_devices = enum_audio_devices(loopback);
                st.audio_devices_kind = l->audio_kind;
                st.audio_devices_stale = false;
            }
            if (ImGui::Selectable(tr("audio.default_device"), l->audio_device_id.empty())) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                c.audio_kind = l->audio_kind; c.audio_device_id = "";
                c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
                c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                queue.push(c);
            }
            for (auto& d : st.audio_devices) {
                if (ImGui::Selectable(d.name.c_str(), l->audio_device_id == d.id)) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                    c.audio_kind = l->audio_kind; c.audio_device_id = d.id;
                    c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
                    c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                    queue.push(c);
                }
            }
            ImGui::EndCombo();
        }
    }

    // 音量 0%–200%
    float vol = l->audio_volume * 100.0f;
    if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
        c.audio_volume = vol / 100.0f; c.audio_muted = l->audio_muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
    }

    // 静音
    bool muted = l->audio_muted;
    if (ImGui::Checkbox(tr("audio.muted"), &muted)) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
        c.audio_volume = l->audio_volume; c.audio_muted = muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
    }

    // 实时 L/R 电平（内部平滑衰减，供电平表）
    auto lvl = mixer.get_level(l->id);
    level_meters(lvl.first, lvl.second);

    // 3D 空间音频参数
    if (l->is_3d) {
        float refd = l->audio_ref_dist, maxd = l->audio_max_dist;
        bool c1 = ImGui::DragFloat(tr("audio.ref_dist"), &refd, 0.1f, 0.1f, 100.0f);
        bool c2 = ImGui::DragFloat(tr("audio.max_dist"), &maxd, 0.1f, refd + 0.1f, 200.0f);
        if (c1 || c2) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
            c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
            c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
            c.audio_ref_dist = refd; c.audio_max_dist = maxd;
            queue.push(c);
        }
        float lg, rg;
        AudioMixer::spatial_gain(l, &scene,
            reference_z0((float)canvas_w, (float)canvas_h), &lg, &rg);
        ImGui::Text(tr("audio.gain"), lg, rg);
    }
}

// 文本图层属性面板（OBS 风格核心设置，走命令队列支持撤销）
static void build_text_panel(Layer* l, CompositionCommandQueue& queue) {
    static const char* kFonts[] = {
        "Microsoft YaHei", "SimSun", "SimHei", "KaiTi", "FangSong",
        "Arial", "Times New Roman", "Consolas", "Courier New"
    };
    static const int kFontCount = 9;

    TextProps p = l->text_props;
    bool changed = false;

    // 字体（常用快捷下拉 + 自定义输入）
    int font_sel = -1;
    for (int i = 0; i < kFontCount; ++i)
        if (p.font_name == kFonts[i]) { font_sel = i; break; }
    bool font_custom = (font_sel < 0);
    if (ImGui::BeginCombo(tr("text.font"), p.font_name.c_str())) {
        if (ImGui::Selectable(tr("text.font_custom"), font_custom)) { font_custom = true; changed = true; }
        for (int i = 0; i < kFontCount; ++i) {
            if (ImGui::Selectable(kFonts[i], font_sel == i)) { p.font_name = kFonts[i]; font_custom = false; changed = true; }
        }
        ImGui::EndCombo();
    }
    if (font_custom) {
        char fbuf[128];
        memset(fbuf, 0, sizeof(fbuf));
        strncpy(fbuf, p.font_name.c_str(), sizeof(fbuf) - 1);
        if (ImGui::InputText(tr("text.font_name"), fbuf, sizeof(fbuf))) { p.font_name = fbuf; changed = true; }
    }

    if (ImGui::SliderInt(tr("text.size"), &p.font_size, 12, 256)) changed = true;
    if (ImGui::Checkbox(tr("text.bold"), &p.bold)) changed = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("text.italic"), &p.italic)) changed = true;

    // 内容：多行文本，或「从文件读取」每秒热更新
    if (ImGui::Checkbox(tr("text.read_file"), &p.read_from_file)) changed = true;
    if (p.read_from_file) {
        char fbuf[512];
        memset(fbuf, 0, sizeof(fbuf));
        strncpy(fbuf, p.file_path.c_str(), sizeof(fbuf) - 1);
        if (ImGui::InputText(tr("text.file"), fbuf, sizeof(fbuf))) { p.file_path = fbuf; changed = true; }
        ImGui::SameLine();
        if (ImGui::Button(tr("text.browse"))) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) { p.file_path = to_utf8(path); changed = true; }
        }
    } else {
        // 标签单独放上方，文本框占满整行宽度，避免右侧标签被截断
        ImGui::Text("%s", tr("text.content"));
        std::string buf = p.text;
        size_t cap = buf.size() + 64;
        if (cap < 1024) cap = 1024;
        buf.resize(cap);
        if (ImGui::InputTextMultiline("##text_body", &buf[0], buf.size(), ImVec2(-1.0f, 90.0f))) {
            p.text = buf.c_str();
            changed = true;
        }
    }

    // 自定义文本区（默认关闭：画布随文字自动撑开）
    if (ImGui::Checkbox(tr("text.custom_extents"), &p.custom_extents)) changed = true;
    if (p.custom_extents) {
        if (ImGui::DragInt(tr("text.extents_w"), &p.extents_w, 1.0f, 1, 16384)) changed = true;
        if (ImGui::DragInt(tr("text.extents_h"), &p.extents_h, 1.0f, 1, 16384)) changed = true;
        if (ImGui::Checkbox(tr("text.word_wrap"), &p.word_wrap)) changed = true;
    }

    if (ImGui::ColorEdit4(tr("text.color"), p.color)) changed = true;
    if (ImGui::Checkbox(tr("text.antialias"), &p.antialias)) changed = true;

    const char* aligns[] = {tr("text.align_left"), tr("text.align_center"), tr("text.align_right")};
    if (ImGui::Combo(tr("text.align"), &p.align, aligns, 3)) changed = true;

    if (ImGui::Checkbox(tr("text.outline"), &p.outline)) changed = true;
    if (p.outline) {
        if (ImGui::SliderInt(tr("text.outline_size"), &p.outline_size, 1, 20)) changed = true;
        if (ImGui::ColorEdit4(tr("text.outline_color"), p.outline_color)) changed = true;
    }

    if (ImGui::ColorEdit4(tr("text.background_color"), p.bg_color)) changed = true;

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetText; c.layer = l->id;
        c.text_props = p;
        queue.push(c);
    }
}

// 媒体源属性面板（OBS 风格核心设置，走命令队列支持撤销）
static void build_media_panel(Layer* l, CompositionCommandQueue& queue) {
    MediaProps p = l->media_props;
    bool changed = false;
    MediaSource* ms = dynamic_cast<MediaSource*>(l->source.get());

    char fbuf[512];
    memset(fbuf, 0, sizeof(fbuf));
    strncpy(fbuf, p.file_path.c_str(), sizeof(fbuf) - 1);
    if (ImGui::InputText(tr("media.file"), fbuf, sizeof(fbuf))) { p.file_path = fbuf; changed = true; }
    ImGui::SameLine();
    if (ImGui::Button(tr("text.browse"))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Media\0*.mp4;*.mkv;*.mov;*.avi;*.wmv;*.webm;*.mp3;*.wav;*.m4a;*.flac\0All Files\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) { p.file_path = to_utf8(path); changed = true; }
    }

    if (ImGui::Checkbox(tr("media.loop"), &p.loop)) changed = true;
    if (ImGui::Checkbox(tr("media.restart"), &p.restart_on_activate)) changed = true;
    if (ImGui::Checkbox(tr("media.hw"), &p.hardware_decode)) changed = true;
    if (ImGui::Checkbox(tr("media.clear_on_end"), &p.clear_on_end)) changed = true;
    if (ImGui::Checkbox(tr("media.close_when_inactive"), &p.close_when_inactive)) changed = true;

    float speed = p.speed * 100.0f;
    if (ImGui::SliderFloat(tr("media.speed"), &speed, 25.0f, 200.0f, "%.0f%%")) { p.speed = speed / 100.0f; changed = true; }

    if (ms) {
        if (ImGui::Button(ms->playing() ? tr("media.pause") : tr("media.play"))) ms->toggle_play();
        ImGui::SameLine();
        if (ImGui::Button(tr("media.replay"))) ms->restart();

        double dur = ms->duration();
        double pos = ms->position();
        if (dur > 0.0) {
            float seek = (float)pos;
            if (ImGui::SliderFloat(tr("media.position"), &seek, 0.0f, (float)dur, "%.1f")) {
                ms->seek((double)seek);
            }
        } else {
            ImGui::Text("%.1fs", pos);
        }
    }

    float vol = p.volume * 100.0f;
    if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) { p.volume = vol / 100.0f; changed = true; }
    if (ImGui::Checkbox(tr("audio.muted"), &p.muted)) changed = true;

    if (ms) {
        float ml = 0.0f, mr = 0.0f;
        ms->get_level(ml, mr);
        level_meters(ml, mr);
    }

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetMedia; c.layer = l->id;
        c.media_props = p;
        queue.push(c);
    }
}

// 摄像头源属性面板（设备下拉 + 刷新 + 模式 + 水平镜像 + 状态提示）
static void build_camera_panel(Layer* l, CompositionCommandQueue& queue) {
    CameraProps p = l->camera_props;
    bool changed = false;
    CameraSource* cs = dynamic_cast<CameraSource*>(l->source.get());

    // 设备列表（静态缓存 + 手动刷新）
    static std::vector<CameraDevice> s_devs;
    static bool s_devs_stale = true;
    if (s_devs_stale) { s_devs = CameraSource::enumerate_devices(); s_devs_stale = false; }

    if (ImGui::Button(tr("camera.refresh"))) s_devs_stale = true;
    ImGui::SameLine();
    int cur_idx = -1;
    for (int i = 0; i < (int)s_devs.size(); ++i)
        if (s_devs[i].symbolic_link == p.symbolic_link) { cur_idx = i; break; }
    std::string dev_preview = (cur_idx >= 0) ? s_devs[cur_idx].friendly_name
                              : (p.friendly_name.empty() ? "-" : p.friendly_name);
    if (ImGui::BeginCombo(tr("camera.device"), dev_preview.c_str())) {
        for (int i = 0; i < (int)s_devs.size(); ++i) {
            if (ImGui::Selectable(s_devs[i].friendly_name.c_str(), i == cur_idx)) {
                p.symbolic_link = s_devs[i].symbolic_link;
                p.friendly_name = s_devs[i].friendly_name;
                auto modes = CameraSource::enumerate_modes(p.symbolic_link);
                for (auto& m : modes)
                    if (m.height <= 1080 && m.fps >= 30) { p.width = m.width; p.height = m.height; p.fps = m.fps; break; }
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    // 模式列表（按设备缓存，切设备才重枚举）
    static std::string s_modes_link;
    static std::vector<CameraMode> s_modes;
    if (s_modes_link != p.symbolic_link) { s_modes = CameraSource::enumerate_modes(p.symbolic_link); s_modes_link = p.symbolic_link; }
    int mode_idx = -1;
    for (int i = 0; i < (int)s_modes.size(); ++i)
        if (s_modes[i].width == p.width && s_modes[i].height == p.height && s_modes[i].fps == p.fps) { mode_idx = i; break; }
    char mode_buf[64];
    snprintf(mode_buf, sizeof(mode_buf), "%dx%d @ %dfps", p.width, p.height, p.fps);
    const bool no_cam_device = s_devs.empty();   // BeginDisabled/EndDisabled 必须读取同一快照
    if (no_cam_device) ImGui::BeginDisabled();
    if (ImGui::BeginCombo(tr("camera.mode"), mode_buf)) {
        for (int i = 0; i < (int)s_modes.size(); ++i) {
            char b[64];
            snprintf(b, sizeof(b), "%dx%d @ %dfps", s_modes[i].width, s_modes[i].height, s_modes[i].fps);
            if (ImGui::Selectable(b, i == mode_idx)) {
                p.width = s_modes[i].width; p.height = s_modes[i].height; p.fps = s_modes[i].fps;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    if (no_cam_device) ImGui::EndDisabled();

    if (ImGui::Checkbox(tr("camera.mirror"), &p.mirror_x)) changed = true;

    // 状态提示 + 重连
    if (cs) {
        switch (cs->status()) {
        case CameraStatus::Connecting:  ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", tr("camera.status_connecting")); break;
        case CameraStatus::Running:     ImGui::TextColored(ImVec4(0.4f, 1, 0.5f, 1), "%s", tr("camera.status_running")); break;
        case CameraStatus::InUse:       ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", tr("camera.status_inuse")); break;
        case CameraStatus::Disconnected:ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", tr("camera.status_disconnected")); break;
        case CameraStatus::NoDevice:    ImGui::TextDisabled("%s", tr("camera.no_device")); break;
        default: break;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("camera.reconnect"))) cs->reopen();
    }

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetCameraSource; c.layer = l->id;
        c.camera_props = p;
        queue.push(c);
    }
}

static void build_browser_panel(Layer* l, CompositionCommandQueue& queue) {
    BrowserProps p = l->browser_props;
    bool changed = false;
    BrowserSource* bs = dynamic_cast<BrowserSource*>(l->source.get());

    if (bs && !bs->available()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImVec4(1, 0.9f, 0.2f, 1), "%s", tr("browser.not_installed"));
        ImGui::PopTextWrapPos();

        BrowserInstallState ist = browser_install_snapshot();
        if (ist.status == BrowserInstallStatus::Idle || ist.status == BrowserInstallStatus::Failed) {
            if (ImGui::Button(tr("browser.download"))) browser_install_start();
            ImGui::SameLine();
            if (ImGui::Button(tr("browser.manual_download"))) {
                std::wstring page(kBrowserModuleReleasePage, kBrowserModuleReleasePage + strlen(kBrowserModuleReleasePage));
                ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ist.status == BrowserInstallStatus::Failed && !ist.error.empty())
                ImGui::TextWrapped("%s %s", tr("browser.install_failed"), ist.error.c_str());
        } else if (ist.status == BrowserInstallStatus::Downloading) {
            float frac = ist.total_bytes > 0 ? (float)((double)ist.downloaded_bytes / (double)ist.total_bytes) : 0.0f;
            ImGui::ProgressBar(frac, ImVec2(-1, 0), "##dl");
            if (ist.total_bytes > 0)
                ImGui::Text("%.1f / %.1f MB", ist.downloaded_bytes / 1048576.0, ist.total_bytes / 1048576.0);
            else
                ImGui::Text("%.1f MB", ist.downloaded_bytes / 1048576.0);
            if (ImGui::Button(tr("browser.cancel"))) browser_install_cancel();
        } else if (ist.status == BrowserInstallStatus::Extracting) {
            ImGui::Text("%s", tr("browser.extracting"));
        }
    }

    if (ImGui::Checkbox(tr("browser.local_file"), &p.local_file)) changed = true;
    char buf[1024];
    if (p.local_file) {
        memset(buf, 0, sizeof(buf)); strncpy(buf, p.url.c_str(), sizeof(buf) - 1);
        if (ImGui::InputText(tr("browser.file"), buf, sizeof(buf))) { p.url = buf; changed = true; }
        ImGui::SameLine();
        if (ImGui::Button(tr("text.browse"))) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"HTML\0*.html;*.htm\0All Files\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) { p.url = to_utf8(path); changed = true; }
        }
    } else {
        memset(buf, 0, sizeof(buf)); strncpy(buf, p.url.c_str(), sizeof(buf) - 1);
        if (ImGui::InputText(tr("browser.url"), buf, sizeof(buf))) { p.url = buf; changed = true; }
    }

    if (ImGui::DragInt(tr("browser.width"), &p.width, 1.0f, 64, 4096)) changed = true;
    if (ImGui::DragInt(tr("browser.height"), &p.height, 1.0f, 64, 4096)) changed = true;

    if (ImGui::Checkbox(tr("browser.control_audio"), &p.control_audio)) changed = true;
    if (p.control_audio) {
        float vol = p.volume * 100.0f;
        if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) { p.volume = vol / 100.0f; changed = true; }
        if (ImGui::Checkbox(tr("audio.muted"), &p.muted)) changed = true;
        if (bs) { float ml = 0, mr = 0; bs->get_level(ml, mr); level_meters(ml, mr); }
    }

    if (ImGui::Checkbox(tr("browser.custom_fps"), &p.use_custom_fps)) changed = true;
    if (p.use_custom_fps) { if (ImGui::DragInt(tr("browser.fps"), &p.fps, 1.0f, 1, 60)) changed = true; }

    ImGui::Text("%s", tr("browser.custom_css"));
    std::string css = p.custom_css; size_t cap = css.size() + 64; if (cap < 2048) cap = 2048; css.resize(cap);
    if (ImGui::InputTextMultiline("##css", &css[0], css.size(), ImVec2(-1, 70))) { p.custom_css = css.c_str(); changed = true; }

    if (ImGui::Checkbox(tr("browser.shutdown_inactive"), &p.shutdown_when_inactive)) changed = true;
    if (ImGui::Checkbox(tr("browser.refresh_on_activate"), &p.refresh_on_activate)) changed = true;

    if (changed) { CompositionCommand c; c.type = CompositionCommand::Type::SetBrowser; c.layer = l->id; c.browser_props = p; queue.push(c); }
    if (bs && ImGui::Button(tr("browser.reload"))) bs->reload();
}

static void build_window_panel(Layer* l, CompositionCommandQueue& queue) {
    WindowCaptureProps p = l->window_props;
    bool changed = false;

    changed |= target_window_combo(p.exe_name, p.window_class, p.title);

    const char* methods[] = {tr("window.method_auto"), tr("window.method_wgc"), tr("window.method_gdi")};
    if (ImGui::Combo(tr("window.method"), &p.method, methods, 3)) changed = true;

    changed |= ImGui::Checkbox(tr("window.client_area"), &p.client_area);
    changed |= ImGui::Checkbox(tr("window.capture_cursor"), &p.capture_cursor);
    changed |= ImGui::Checkbox(tr("window.hide_border"), &p.hide_border);
    changed |= ImGui::Checkbox(tr("window.allow_transparency"), &p.allow_transparency);
    changed |= ImGui::Checkbox(tr("capture.audio"), &p.capture_audio);

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetWindowCapture;
        c.layer = l->id; c.window_props = p;
        queue.push(c);
    }
    if (auto* ws = dynamic_cast<WindowCaptureSource*>(l->source.get()))
        ImGui::TextDisabled("%s: %s", tr("window.status"), ws->status().c_str());
}

static void build_game_panel(Layer* l, CompositionCommandQueue& queue) {
    GameCaptureProps p = l->game_props;
    bool changed = false;

    const char* modes[] = {tr("game.mode_any"), tr("game.mode_specific"), tr("game.mode_hotkey")};
    if (ImGui::Combo(tr("game.mode"), &p.mode, modes, 3)) changed = true;

    if (p.mode == 1) {
        changed |= target_window_combo(p.target_exe, p.target_class, p.target_title);
    }
    if (p.mode == 2) {
        const char* hotkeys[] = {"F9", "F10", "F11", "F12", "Ctrl+Shift+G"};
        if (ImGui::Combo(tr("game.hotkey"), &p.hotkey, hotkeys, 5)) changed = true;
    }

    changed |= ImGui::Checkbox(tr("game.capture_cursor"), &p.capture_cursor);
    changed |= ImGui::Checkbox(tr("game.client_area"), &p.client_area);
    changed |= ImGui::Checkbox(tr("game.hide_border"), &p.hide_border);
    changed |= ImGui::Checkbox(tr("game.allow_transparency"), &p.allow_transparency);
    changed |= ImGui::Checkbox(tr("game.dxgi_fallback"), &p.dxgi_fallback);
    changed |= ImGui::Checkbox(tr("capture.audio"), &p.capture_audio);

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetGameCapture;
        c.layer = l->id; c.game_props = p;
        queue.push(c);
    }
    if (auto* gs = dynamic_cast<GameCaptureSource*>(l->source.get()))
        ImGui::TextDisabled("%s: %s", tr("game.status"), gs->status().c_str());
}

static char s_effect_search[64] = {};
static bool s_effect_focus = false;

static bool search_match(const char* keywords, const char* query) {
    if (!query || query[0] == 0) return true;
    std::string k = keywords, q = query;
    for (auto& c : k) c = (char)tolower((unsigned char)c);
    for (auto& c : q) c = (char)tolower((unsigned char)c);
    return k.find(q) != std::string::npos;
}

// 效果与图层不兼容时的原因 i18n key
static const char* incompatible_reason(const IEffectHandler* h, const Layer* l) {
    uint32_t flags = h->descriptor().target_flags;
    bool visual = (flags & TargetVisual) != 0;
    bool audio = (flags & TargetAudio) != 0;
    if (visual && !l->has_visual()) return "effect.reason_visual";
    if (audio && !l->has_audio()) {
        if (l->is_window || l->is_game) return "effect.reason_capture_audio";
        return "effect.reason_audio";
    }
    return "effect.reason_visual";
}

static float plugin_param_float(const nlohmann::json& params, const ComponentProp& p) {
    float v = p.default_float;
    if (params.is_object()) {
        auto it = params.find(p.id);
        if (it != params.end() && it->is_number()) v = it->get<float>();
    }
    if (!std::isfinite(v)) v = p.default_float;
    if (v < p.min_value) v = p.min_value;
    if (v > p.max_value) v = p.max_value;
    return v;
}

static int32_t plugin_param_int(const nlohmann::json& params, const ComponentProp& p) {
    int32_t v = p.default_int;
    if (params.is_object()) {
        auto it = params.find(p.id);
        if (it != params.end() &&
            (it->is_number_integer() || it->is_number_unsigned()))
            v = it->get<int32_t>();
    }
    if (p.type == Z2Z_PROP_BOOL) return v ? 1 : 0;
    if (p.type == Z2Z_PROP_ENUM) {
        if (v < 0) v = 0;
        if (v >= (int32_t)p.enum_items.size() && !p.enum_items.empty())
            v = (int32_t)p.enum_items.size() - 1;
        return v;
    }
    if (v < p.min_int) v = p.min_int;
    if (v > p.max_int) v = p.max_int;
    return v;
}

static bool plugin_param_bool(const nlohmann::json& params, const ComponentProp& p) {
    return plugin_param_int(params, p) != 0;
}

static void plugin_param_color(const nlohmann::json& params, const ComponentProp& p, float out[4]) {
    for (int i = 0; i < 4; ++i) out[i] = p.default_color[i];
    if (params.is_object()) {
        auto it = params.find(p.id);
        if (it != params.end() && it->is_array() && it->size() >= 4) {
            for (int i = 0; i < 4; ++i) {
                const nlohmann::json& v = (*it)[(size_t)i];
                if (v.is_number() && std::isfinite(v.get<float>())) out[i] = v.get<float>();
            }
        }
    }
}

static std::string plugin_param_string(const nlohmann::json& params, const ComponentProp& p) {
    if (params.is_object()) {
        auto it = params.find(p.id);
        if (it != params.end() && it->is_string()) return it->get<std::string>();
    }
    return p.default_string;
}

static bool component_supports_layer(const ComponentRecord& c, const Layer& layer) {
    if (c.category & Z2Z_COMPONENT_CATEGORY_BEHAVIOR) return true;
    if ((c.category & Z2Z_COMPONENT_CATEGORY_VISUAL) && layer.has_visual()) return true;
    if ((c.category & Z2Z_COMPONENT_CATEGORY_AUDIO) && layer.has_audio()) return true;
    return false;
}

// 按 Z2zPropDesc 生成单滑条控件；滑条自身复用 0.4.5 的点击/双击原位输入。
static bool draw_prop_controls(const std::vector<ComponentProp>& props,
                               const nlohmann::json& params, nlohmann::json& updated) {
    if (!ImGui::BeginTable("##plugin_props_tbl", 2, ImGuiTableFlags_SizingStretchProp))
        return false;
    bool changed = false;
    for (const ComponentProp& p : props) {
        const char* label = p.label.empty() ? p.id.c_str() : p.label.c_str();
        ImGui::PushID(p.id.c_str());
        switch (p.type) {
        case Z2Z_PROP_FLOAT: {
            float v = plugin_param_float(params, p);
            prop_cell(label);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##pfloat", &v, p.min_value, p.max_value,
                                   p.fmt.empty() ? "%.3f" : p.fmt.c_str())) {
                updated[p.id] = v;
                changed = true;
            }
            break;
        }
        case Z2Z_PROP_INT: {
            int v = plugin_param_int(params, p);
            prop_cell(label);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##pint", &v, p.min_int, p.max_int)) {
                updated[p.id] = v;
                changed = true;
            }
            break;
        }
        case Z2Z_PROP_BOOL: {
            prop_cell(label);
            bool v = plugin_param_bool(params, p);
            if (ImGui::Checkbox("##pbool", &v)) {
                updated[p.id] = v ? 1 : 0;
                changed = true;
            }
            break;
        }
        case Z2Z_PROP_COLOR4: {
            prop_cell(label);
            float c[4];
            plugin_param_color(params, p, c);
            if (ImGui::ColorEdit4("##pcolor", c)) {
                updated[p.id] = {c[0], c[1], c[2], c[3]};
                changed = true;
            }
            break;
        }
        case Z2Z_PROP_STRING: {
            prop_cell(label);
            char buf[1024] = {};
            const std::string cur = plugin_param_string(params, p);
            std::snprintf(buf, sizeof(buf), "%s", cur.c_str());
            if (ImGui::InputText("##pstr", buf, sizeof(buf))) {
                updated[p.id] = std::string(buf);
                changed = true;
            }
            break;
        }
        case Z2Z_PROP_ENUM: {
            prop_cell(label);
            int v = plugin_param_int(params, p);
            std::vector<const char*> items;
            items.reserve(p.enum_items.size());
            for (const auto& s : p.enum_items) items.push_back(s.c_str());
            if (!items.empty() && ImGui::Combo("##penum", &v, items.data(), (int)items.size())) {
                updated[p.id] = v;
                changed = true;
            }
            break;
        }
        default:
            break;
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    return changed;
}

// 插件组件属性：编辑统一走 UpdateLayerEffect（天然进入撤销/重做）。
static void draw_plugin_component_props(EffectUiContext& ctx, const ComponentRecord& comp,
                                        const LayerEffect& fx) {
    nlohmann::json updated = fx.plugin_params;
    if (draw_prop_controls(comp.props, fx.plugin_params, updated)) {
        LayerEffect nf = fx;
        nf.plugin_params = std::move(updated);
        ctx.commit(nf);
    }
}

// 插件源属性：以新参数创建轻量 PluginSource 句柄，再用现有 SetSource 命令替换（撤销链）。
static void draw_plugin_source_props(Layer* l, const SourceRecord& rec, const PluginSource& src,
                                     SceneCollection& collection, CompositionCommandQueue& queue) {
    if (!g_ui_source_registry || !g_ui_source_list) return;
    nlohmann::json updated = src.params();
    ImGui::PushID("plugin_source_props");
    const bool changed = draw_prop_controls(rec.props, src.params(), updated);
    ImGui::PopID();
    if (!changed) return;
    auto ns = plugin_manager_instance().create_plugin_source(
        src.plugin_id(), src.source_id(), updated, g_dev);
    if (!ns) return;
    const SourceId nid = g_ui_source_registry->add(ns);
    g_ui_source_list->push_back(ns);
    CompositionCommand c;
    c.type = CompositionCommand::Type::SetSource;
    c.layer = l->id;
    c.source = nid;
    queue.push(c);

    bool used_elsewhere = false;
    for (auto& sc : collection.scenes) {
        for (auto& lay : sc.layers()) {
            if (lay.get() != l && lay->source.get() == &src) {
                used_elsewhere = true;
                break;
            }
        }
        if (used_elsewhere) break;
    }
    if (!used_elsewhere && src.id != 0) {
        g_ui_source_registry->remove(src.id);
        for (auto it = g_ui_source_list->begin(); it != g_ui_source_list->end(); ++it) {
            if (it->get() == &src) {
                g_ui_source_list->erase(it);
                break;
            }
        }
    }
}

static void build_effect_stack(UIState& st, Layer* l, CompositionCommandQueue& queue, SceneId scene_id) {
    EffectUiContext ctx;
    ctx.prop_cell = [](const char* label) { prop_cell(label); };
    ctx.commit = [&](const LayerEffect& fx) {
        CompositionCommand c; c.type = CompositionCommand::Type::UpdateLayerEffect;
        c.layer = l->id; c.effect_instance = fx.instance_id;
        c.effect_data = fx;   // 完整快照（含 blur/shape_mask/drop_shadow 及未来效果）
        queue.push(c);
    };
    ctx.start_eyedropper = [&](const LayerEffect& fx) {
        // 5A：取色状态统一在 allowed 面板中处理。
        st.chroma_pick_active = true;
        st.chroma_pick_layer = l->id;
        st.chroma_pick_effect = fx.instance_id;
        st.chroma_pick_scene = scene_id;
        st.chroma_pick_orig[0] = fx.chroma_key.key_color[0];
        st.chroma_pick_orig[1] = fx.chroma_key.key_color[1];
        st.chroma_pick_orig[2] = fx.chroma_key.key_color[2];
        st.chroma_pick_cur[0] = fx.chroma_key.key_color[0];
        st.chroma_pick_cur[1] = fx.chroma_key.key_color[1];
        st.chroma_pick_cur[2] = fx.chroma_key.key_color[2];
        st.chroma_pick_skip_click = true;
        g_drag_layer = 0; g_drag_has_prev = false; g_resize_active = false; g_cam_drag = false;
        compositor_set_chroma_bypass(l->id, fx.instance_id);
    };

    for (size_t i = 0; i < l->effects.size(); ++i) {
        LayerEffect& fx = l->effects[i];
        // 把 AddLayerEffect 临时令牌归一化为 PluginComponent；缺插件时保留原始 params。
        plugin_manager_instance().normalize_effect(fx);
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (!h) continue;
        const bool plugin_component = (fx.type == EffectType::PluginComponent);
        const ComponentRecord* comp = plugin_component
            ? plugin_manager_instance().find_component(fx.plugin_id, fx.component_id) : nullptr;
        const bool comp_missing = plugin_component &&
            (fx.plugin_missing || !comp ||
             !plugin_manager_instance().plugin_loaded(comp->plugin_index));
        if (plugin_component) fx.plugin_missing = comp_missing;
        std::string title;
        if (plugin_component) {
            title = (comp_missing || !comp) ? tr("effect.plugin_component") : comp->display_name;
        } else {
            title = tr(h->descriptor().name_key);
        }
        ImGui::PushID((int)(uint32_t)fx.instance_id);

        // 50% 半透明融合：复选框底色 / 勾选标记 / 按钮底色（禁用态更淡）
        float fga = fx.enabled ? 0.50f : 0.32f, fha = fx.enabled ? 0.70f : 0.50f;
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.10f, 0.10f, 0.12f, fga));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.18f, 0.18f, 0.20f, fha));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.18f, 0.20f, fha));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.10f, 0.12f, fga));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.18f, 0.20f, fha));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.18f, 0.20f, fha));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(1.0f, 1.0f, 1.0f, 0.90f));

        // 局部紧凑样式
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 3.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));

        // 尺寸计算（严禁倒推越界）
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float row_w = avail_w > 1.0f ? avail_w : 1.0f;
        const float pad_x = 6.0f, pad_y = 4.0f, gap = 4.0f;
        const float btn_sz = ImGui::GetFrameHeight();
        const float left_w = comp_missing ? 0.0f : (btn_sz + gap + btn_sz); // [折叠] + [复选框]
        const float right_w = btn_sz * 3.0f + gap * 2.0f;      // [↑][↓][×]
        const bool wrap_two_rows = (row_w < pad_x * 2.0f + left_w + gap + right_w + 8.0f);
        const float bar_h = wrap_two_rows ? (btn_sz * 2.0f + gap + pad_y * 2.0f) : (btn_sz + pad_y * 2.0f);

        // 折叠状态（默认展开，按 instance_id 持久）
        static std::unordered_map<uint64_t, bool> s_fx_open;
        auto fit = s_fx_open.find(fx.instance_id);
        if (fit == s_fx_open.end()) { s_fx_open[fx.instance_id] = true; fit = s_fx_open.find(fx.instance_id); }
        bool open = fit->second;
        if (comp_missing) open = false;

        // 橙色条 / 缺失组件的灰色条：真 BeginChild 容器（硬裁剪，绝不飞出）
        if (comp_missing) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.22f, 0.22f, 0.24f, 0.90f));
        else if (fx.enabled) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.58f, 0.30f, 0.08f, 0.90f));
        else ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.34f, 0.24f, 0.18f, 0.80f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x, pad_y));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
        ImGui::BeginChild("##fx_hdr", ImVec2(row_w, bar_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const float inner_max_x = row_w - pad_x;

        // 第 1 行：显式锚定 [折叠箭头] -> [启用复选框] -> [效果名称] 的 x 坐标。
        // 不能依赖 SameLine()/GetCursorPosX()：ImGui 在该自定义 BeginChild 中上一项结束后
        // 当前 cursor 已回到下一行起点，标题会与左侧折叠/复选框叠在同一个 x。
        const float x_fold = pad_x;
        const float x_check = x_fold + btn_sz + gap;
        const float x_title = x_check + btn_sz + gap;
        const float x_title_start = comp_missing ? pad_x : x_title;
        if (!comp_missing) {
            ImGui::SetCursorPos(ImVec2(x_fold, pad_y));
            if (ImGui::Button(open ? "v" : ">", ImVec2(btn_sz, btn_sz))) open = !open;
            ImGui::SetCursorPos(ImVec2(x_check, pad_y));
            bool enabled = fx.enabled;
            if (ImGui::Checkbox("##en", &enabled)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetLayerEffectEnabled;
                c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_enabled = enabled; queue.push(c);
            }
        }

        auto draw_title = [&](float x0, float max_w) {
            if (max_w <= 12.0f) return;
            std::string t = title;
            if (ImGui::CalcTextSize(t.c_str()).x > max_w) {
                std::string trunc; float acc = 0.0f;
                const float dot_w = ImGui::CalcTextSize("...").x;
                for (size_t j = 0; j < t.size(); ) {
                    int clen = 1;
                    if (((unsigned char)t[j] & 0xE0) == 0xC0) clen = 2;
                    else if (((unsigned char)t[j] & 0xF0) == 0xE0) clen = 3;
                    else if (((unsigned char)t[j] & 0xF8) == 0xF0) clen = 4;
                    if (j + clen > t.size()) break;
                    const std::string ch = t.substr(j, clen);
                    const float cw = ImGui::CalcTextSize(ch.c_str()).x;
                    if (acc + cw + dot_w > max_w) break;
                    trunc += ch; acc += cw; j += clen;
                }
                t = trunc + "...";
            }
            ImGui::SetCursorPos(ImVec2(x0, pad_y));
            if (comp_missing) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.68f, 1.0f));
            else ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::TextUnformatted(t.c_str());
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", title.c_str());
        };

        if (!wrap_two_rows) {
            // 单行：右侧 × ↓ ↑，标题在中间
            const float x_del = inner_max_x - btn_sz;
            const float x_dn = x_del - gap - btn_sz;
            const float x_up = x_dn - gap - btn_sz;
            draw_title(x_title_start, x_up - 6.0f - x_title_start);
            auto btn = [&](float x, const char* label, bool disabled) {
                ImGui::SetCursorPos(ImVec2(x, pad_y));
                if (disabled) ImGui::BeginDisabled();
                const bool c = ImGui::Button(label, ImVec2(btn_sz, btn_sz));
                if (disabled) ImGui::EndDisabled();
                return c;
            };
            if (btn(x_del, tr("effect.delete"), false)) { CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; queue.push(c); }
            if (btn(x_dn, tr("effect.down"), (i == l->effects.size() - 1))) { CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = 1; queue.push(c); }
            if (btn(x_up, tr("effect.up"), (i == 0))) { CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = -1; queue.push(c); }
        } else {
            // 双行：第 1 行折叠+复选框+标题；第 2 行 ↑ ↓ ×（靠 BeginChild 边界硬裁）
            draw_title(x_title_start, inner_max_x - x_title_start);
            const float y2 = pad_y + btn_sz + gap;
            const float rb = inner_max_x - right_w;
            const float bx = rb > pad_x ? rb : pad_x;
            auto btn2 = [&](float x, const char* label, bool disabled) {
                ImGui::SetCursorPos(ImVec2(x, y2));
                if (disabled) ImGui::BeginDisabled();
                const bool c = ImGui::Button(label, ImVec2(btn_sz, btn_sz));
                if (disabled) ImGui::EndDisabled();
                return c;
            };
            if (btn2(bx, tr("effect.up"), (i == 0))) { CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = -1; queue.push(c); }
            if (btn2(bx + btn_sz + gap, tr("effect.down"), (i == l->effects.size() - 1))) { CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = 1; queue.push(c); }
            if (btn2(bx + (btn_sz + gap) * 2.0f, tr("effect.delete"), false)) { CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayerEffect; c.layer = l->id; c.effect_instance = fx.instance_id; queue.push(c); }
        }

        ImGui::EndChild();   // BeginChild 返回 false（裁剪）时也必须无条件配对 EndChild
        ImGui::PopStyleVar(3);    // ChildRounding, WindowPadding, ChildBorderSize
        ImGui::PopStyleColor(1);  // ChildBg
        ImGui::PopStyleVar(2);    // FramePadding, ItemSpacing
        ImGui::PopStyleColor(7);  // frame/button/checkmark 七色

        s_fx_open[fx.instance_id] = open;

        if (comp_missing) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.68f, 1.0f));
            ImGui::TextWrapped(tr("effect.plugin_component_missing"), fx.plugin_id.c_str(),
                               fx.component_id.c_str());
            ImGui::PopStyleColor();
            ImGui::PopID();
            continue;
        }

        if (open) {
            if (plugin_component) draw_plugin_component_props(ctx, *comp, fx);
            else h->draw_ui(ctx, *l, fx);
            if (ImGui::Button(tr("effect.reset"))) {
                LayerEffect rf = fx; h->reset_params(rf); ctx.commit(rf);
            }
        }
        ImGui::PopID();
    }

    // + 添加效果（可搜索弹窗，经 all_effect_handlers）
    if (ImGui::Button(tr("effect.add"), ImVec2(-1.0f, 0.0f))) { ImGui::OpenPopup("AddEffectPopup"); s_effect_focus = true; }
    if (ImGui::BeginPopup("AddEffectPopup")) {
        if (s_effect_focus) { ImGui::SetKeyboardFocusHere(); s_effect_focus = false; }
        ImGui::InputText("##search", s_effect_search, sizeof(s_effect_search));
        for (const IEffectHandler* h : all_effect_handlers()) {
            const EffectDescriptor& d = h->descriptor();
            if (d.type == EffectType::PluginComponent) continue;   // 插件组件在下方按注册表动态列出
            if (!search_match(d.search_keywords, s_effect_search)) continue;
            bool searching = (s_effect_search[0] != 0);
            if (!h->supports_layer(*l)) {
                if (!searching) continue;   // 默认浏览：隐藏不兼容效果
                // 搜索命中不兼容效果：置灰 + 明确原因
                ImGui::BeginDisabled();
                ImGui::MenuItem(tr(d.name_key), nullptr, false, false);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(incompatible_reason(h, l)));
                continue;
            }
            std::string reason;
            if (!h->can_attach(*l, &reason)) {
                ImGui::BeginDisabled();
                ImGui::MenuItem(tr(d.name_key), nullptr, false, false);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(reason.empty() ? "effect.added" : reason.c_str()));
            } else if (ImGui::MenuItem(tr(d.name_key))) {
                CompositionCommand c; c.type = CompositionCommand::Type::AddLayerEffect;
                c.layer = l->id; c.effect_type = (int)d.type; c.effect_enabled = true;
                queue.push(c);
                ImGui::CloseCurrentPopup();
            }
        }

        // 已注册的插件组件：按加载顺序列出，挂载命令使用临时组件令牌，
        // 下一帧由插件管理器归一化为 PluginComponent 并填充 plugin_id/component_id。
        bool plugin_section_started = false;
        for (const ComponentRecord& c : plugin_manager_instance().components()) {
            if (!plugin_manager_instance().plugin_loaded(c.plugin_index)) continue;
            const PluginManager::PluginRecord& pr = plugin_manager_instance().plugin(c.plugin_index);
            std::string searchable = c.display_name + " " + c.component_id + " " + c.plugin_id + " " + pr.name;
            if (!search_match(searchable.c_str(), s_effect_search)) continue;
            if (!component_supports_layer(c, *l)) continue;
            if (!plugin_section_started) {
                ImGui::Separator();
                ImGui::TextDisabled("%s", tr("effect.plugin_components"));
                plugin_section_started = true;
            }
            std::string label = c.display_name;
            label += "  [";
            label += pr.name;
            label += "]";
            label += "##plugin_component_add_";
            label += c.plugin_id;
            label += "_";
            label += c.component_id;
            if (ImGui::MenuItem(label.c_str())) {
                CompositionCommand cmd; cmd.type = CompositionCommand::Type::AddLayerEffect;
                cmd.layer = l->id;
                cmd.effect_type = c.add_effect_type;
                cmd.effect_enabled = true;
                queue.push(cmd);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s / %s", c.plugin_id.c_str(), c.component_id.c_str());
            }
        }
        ImGui::EndPopup();
    }
}

void build_properties_panel(UIState& st, Scene& scene, SceneCollection& collection,
                            CompositionCommandQueue& queue,
                            const std::vector<std::shared_ptr<Z2ZSource>>& sources,
                            AudioMixer& mixer, int canvas_w, int canvas_h) {
    ImGui::Begin(win_title("panel.properties", "PanelProperties").c_str(), &st.show_properties);
    // 插件属性控件都在两列表格里；横向滚动会把左列（标签/滑条）和效果标题首字母裁掉。
    ImGui::SetScrollX(0.0f);
    // 预览可见时由预览面板先处理；这里仅在预览隐藏时接管，且只允许在非 UI 区域确认取色。
    ui_process_chroma_eyedropper(st, scene, queue, ImGui::GetCurrentContext()->HoveredWindow == nullptr);

    // 浏览器模块安装完成 → 免重启热生效：重新初始化所有 !available() 的 BrowserSource
    if (browser_install_consume_done()) {
        for (auto& s : collection.scenes)
            for (auto& lay : s.layers())
                if (lay->is_browser && lay->source) {
                    auto* bs = static_cast<BrowserSource*>(lay->source.get());
                    if (!bs->available()) bs->init(g_dev, lay->browser_props);
                }
    }

    if (st.camera_selected) {
        DirectX::XMFLOAT3 pos = scene.camera.position;
        DirectX::XMFLOAT3 tgt = scene.camera.target;
        float fov = scene.camera.fov_deg;
        bool changed = false;

        // 父级：与 Layers 列表双向同步（摄像机世界位姿随父级联动）
        ImGui::Text("%s", tr("prop.parent"));
        ImGui::SameLine();
        camera_parent_combo(scene, queue);

        changed |= ImGui::DragFloat3(tr("prop.position"), &pos.x, 0.05f);
        changed |= ImGui::DragFloat3("Target", &tgt.x, 0.05f);
        changed |= ImGui::DragFloat("FOV", &fov, 1.0f, 10.0f, 120.0f);
        if (changed) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
            c.cam_pos = pos; c.cam_tgt = tgt; c.fov = fov;
            queue.push(c);
        }
        if (ImGui::Button(tr("menu.reset_camera"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
            c.cam_pos = DirectX::XMFLOAT3{0, 0, -5}; c.cam_tgt = DirectX::XMFLOAT3{0, 0, 0}; c.fov = 60;
            queue.push(c);
        }
        ImGui::End();
        return;
    }

    auto l = scene.layer(st.selected);
    if (!l) { ImGui::Text("%s", tr("prop.no_selection")); ImGui::End(); return; }

    // ---- 基础 ----
    if (ImGui::CollapsingHeader(tr("prop.group_general"), ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginTable("##props_general", 2, ImGuiTableFlags_SizingStretchProp)) {
            prop_cell(tr("prop.name"));
            char buf[128];
            memset(buf, 0, sizeof(buf));
            strncpy(buf, l->name.c_str(), sizeof(buf) - 1);
            if (ImGui::InputText("##name", buf, sizeof(buf))) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetName; c.layer = l->id; c.name = buf;
                queue.push(c);
            }

            prop_cell(tr("layer.vis"));
            bool vis = l->visible;
            if (ImGui::Checkbox("##vis", &vis)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetVisible; c.layer = l->id; c.flag = vis;
                queue.push(c);
            }

            prop_cell(tr("layer.lock"));
            bool lk = l->locked;
            if (ImGui::Checkbox("##lock", &lk)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetLocked; c.layer = l->id; c.flag = lk;
                queue.push(c);
            }

            prop_cell(tr("prop.opacity"));
            float op = l->opacity * 100.0f;
            if (ImGui::SliderFloat("##opacity", &op, 0.0f, 100.0f, "%.0f%%")) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetOpacity; c.layer = l->id; c.opacity = op / 100.0f;
                queue.push(c);
            }
            ImGui::EndTable();
        }
    }

    // ---- 源设置 ----
    if (ImGui::CollapsingHeader(tr("prop.group_source"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const PluginSource* ps = l->source ? dynamic_cast<PluginSource*>(l->source.get()) : nullptr;
        if (l->is_plugin_source || ps) {
            const SourceRecord* rec = ps ? plugin_manager_instance().find_source(ps->plugin_id(),
                                                                                  ps->source_id())
                                         : nullptr;
            const bool available = ps && rec && plugin_manager_instance().source_available(
                ps->plugin_id(), ps->source_id());
            if (!available) {
                const char* pid = ps ? ps->plugin_id().c_str() : l->plugin_source_plugin_id.c_str();
                const char* sid = ps ? ps->source_id().c_str() : l->plugin_source_id.c_str();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.68f, 1.0f));
                ImGui::TextWrapped(tr("source.plugin_source_missing"), pid, sid);
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("%s", rec->display_name.c_str());
                draw_plugin_source_props(l.get(), *rec, *ps, collection, queue);
                if (ps->source_has_audio()) {
                    float vol = l->audio_volume * 100.0f;
                    if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) {
                        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
                        c.audio_volume = vol / 100.0f; c.audio_muted = l->audio_muted;
                        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                        queue.push(c);
                    }
                    bool muted = l->audio_muted;
                    if (ImGui::Checkbox(tr("audio.muted"), &muted)) {
                        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
                        c.audio_volume = l->audio_volume; c.audio_muted = muted;
                        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                        queue.push(c);
                    }
                    if (l->is_3d) {
                        float refd = l->audio_ref_dist, maxd = l->audio_max_dist;
                        bool c1 = ImGui::DragFloat(tr("audio.ref_dist"), &refd, 0.1f, 0.1f, 100.0f);
                        bool c2 = ImGui::DragFloat(tr("audio.max_dist"), &maxd, 0.1f, refd + 0.1f, 200.0f);
                        if (c1 || c2) {
                            CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                            c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
                            c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
                            c.audio_ref_dist = refd; c.audio_max_dist = maxd;
                            queue.push(c);
                        }
                        float lg = 0.0f, rg = 0.0f;
                        AudioMixer::spatial_gain(l.get(), &scene,
                            reference_z0((float)canvas_w, (float)canvas_h), &lg, &rg);
                        ImGui::Text(tr("audio.gain"), lg, rg);
                    }
                }
            }
        } else if (l->is_null) {
            ImGui::TextDisabled("%s", tr("prop.null"));
        } else if (l->is_audio) {
            build_audio_panel(st, l.get(), scene, queue, mixer, canvas_w, canvas_h);
        } else if (l->is_solid) {
            float col[4] = {l->solid_color[0], l->solid_color[1], l->solid_color[2], l->solid_color[3]};
            if (ImGui::ColorEdit4(tr("solid.color"), col)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetSolidColor; c.layer = l->id;
                for (int i = 0; i < 4; ++i) c.solid_color[i] = col[i];
                queue.push(c);
            }
        } else if (l->is_comp) {
            std::string label = tr("prop.comp_none");
            Scene* target = collection.find_scene(l->nested_scene_id);
            if (target) label = target->name;
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo(tr("prop.comp_target"), label.c_str())) {
                if (ImGui::Selectable(tr("prop.comp_none"), l->nested_scene_id == 0)) {
                    if (l->nested_scene_id != 0) {
                        CompositionCommand c; c.type = CompositionCommand::Type::SetCompTarget; c.layer = l->id;
                        c.nested_scene = 0;
                        queue.push(c);
                    }
                }
                for (auto& s : collection.scenes) {
                    if (s.id == scene.id) continue;
                    if (collection.would_create_scene_cycle(scene.id, s.id)) continue;
                    if (ImGui::Selectable(s.name.c_str(), l->nested_scene_id == s.id)) {
                        if (l->nested_scene_id != s.id) {
                            CompositionCommand c; c.type = CompositionCommand::Type::SetCompTarget; c.layer = l->id;
                            c.nested_scene = s.id;
                            queue.push(c);
                        }
                    }
                }
                ImGui::EndCombo();
            }
        } else if (l->is_text) {
            build_text_panel(l.get(), queue);
        } else if (l->is_media) {
            build_media_panel(l.get(), queue);
        } else if (l->is_browser) {
            build_browser_panel(l.get(), queue);
        } else if (l->is_window) {
            build_window_panel(l.get(), queue);
        } else if (l->is_game) {
            build_game_panel(l.get(), queue);
        } else if (l->is_camera) {
            build_camera_panel(l.get(), queue);
        } else {
            int src_idx = -1;
            for (int s = 0; s < (int)sources.size(); ++s) if (sources[s] == l->source) { src_idx = s; break; }
            std::string src_label = std::string(tr("source")) + "##src";   // 稳定 ## 后缀，杜绝与 "Source" 折叠栏 ID 撞车
            if (source_combo(src_label.c_str(), src_idx, sources)) {
                if (src_idx >= 0 && src_idx < (int)sources.size()) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetSource; c.layer = l->id; c.source = sources[src_idx]->id;
                    queue.push(c);
                }
            }
        }
        if (auto* capture = dynamic_cast<DxgiCaptureSource*>(l->source.get())) {
            if (capture->is_hdr())
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%s", tr("capture.hdr_warning"));
        }
    }

    // ---- 空间与变换 ----
    if (ImGui::CollapsingHeader(tr("prop.group_transform"), ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginTable("##props_transform", 2, ImGuiTableFlags_SizingStretchProp)) {
            prop_cell(tr("prop.is_3d"));
            bool is3d = l->is_3d;
            if (ImGui::Checkbox("##is3d", &is3d)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetIs3D; c.layer = l->id; c.flag = is3d;
                queue.push(c);
            }

            prop_cell(tr("prop.parent"));
            layer_parent_combo(scene, l.get(), queue);

            if (l->is_3d) {
                DirectX::XMFLOAT3 pos = l->position, rot = l->rotation_deg, scl = l->scale, anc = l->anchor_point;
                bool changed = false;
                prop_cell(tr("prop.position"));
                changed |= ImGui::DragFloat3("##pos", &pos.x, 0.05f);
                prop_cell(tr("prop.rotation"));
                changed |= ImGui::DragFloat3("##rot", &rot.x, 1.0f);
                prop_cell(tr("prop.scale"));
                changed |= ImGui::DragFloat3("##scl", &scl.x, 0.05f, 0.01f, 100.0f);
                prop_cell(tr("prop.uniform_scale"));
                float uni = scl.x;
                if (ImGui::DragFloat("##uni", &uni, 0.05f, 0.01f, 100.0f)) {
                    float f = scl.x > 0.0001f ? uni / scl.x : 1.0f;
                    scl.x *= f; scl.y *= f; scl.z *= f;
                    changed = true;
                }
                prop_cell(tr("prop.anchor"));
                changed |= ImGui::DragFloat3("##anc", &anc.x, 0.01f);
                if (changed) {
                    CompositionCommand c; c.type = CompositionCommand::Type::Set3D; c.layer = l->id;
                    c.pos = pos; c.rot3 = rot; c.scl = scl; c.anchor3 = anc;
                    queue.push(c);
                }
            } else if (!l->is_audio) {
                prop_cell(tr("prop.lock_aspect"));
                ImGui::Checkbox("##lock_aspect", &st.lock_aspect);

                float x = l->x, y = l->y, w = l->w, h = l->h, rot = l->rot_deg;
                bool anchor = l->anchor_to_world;
                bool changed = false;
                prop_cell(tr("prop.x"));
                changed |= ImGui::DragFloat("##x", &x, 1.0f);
                prop_cell(tr("prop.y"));
                changed |= ImGui::DragFloat("##y", &y, 1.0f);
                float bw = w, bh = h;
                prop_cell(tr("prop.w"));
                if (ImGui::DragFloat("##w", &w, 1.0f, 1.0f, 10000.0f)) {
                    changed = true;
                    if (st.lock_aspect && bh > 0.0f) h = w * (bh / bw);
                }
                prop_cell(tr("prop.h"));
                if (ImGui::DragFloat("##h", &h, 1.0f, 1.0f, 10000.0f)) {
                    changed = true;
                    if (st.lock_aspect && bw > 0.0f) w = h * (bw / bh);
                }
                prop_cell(tr("prop.rot"));
                changed |= ImGui::DragFloat("##rot2d", &rot, 1.0f, -180.0f, 180.0f);
                prop_cell(tr("prop.anchor_to_world"));
                changed |= ImGui::Checkbox("##anchor_world", &anchor);
                if (changed) {
                    CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = l->id;
                    c.x = x; c.y = y; c.w = w; c.h = h; c.rot = rot;
                    queue.push(c);
                    if (anchor != l->anchor_to_world) {
                        CompositionCommand ca; ca.type = CompositionCommand::Type::SetAnchor; ca.layer = l->id; ca.flag = anchor;
                        queue.push(ca);
                    }
                }
            }
            ImGui::EndTable();
        }
    }

    // ---- 可扩展效果栈（视觉/音频图层开放；仅 Null 图层不显示）----
    if (l->has_visual() || l->has_audio()) build_effect_stack(st, l.get(), queue, scene.id);

    ImGui::End();
}

} // namespace z2z
