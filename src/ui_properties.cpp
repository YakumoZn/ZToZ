#include "ui_internal.h"
#include "media_source.h"
#include "browser_source.h"
#include "browser_installer.h"
#include "window_capture.h"
#include "game_capture.h"
#include <cctype>

namespace z2z {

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

static void build_effect_stack(UIState& st, Layer* l, CompositionCommandQueue& queue) {
    EffectUiContext ctx;
    ctx.prop_cell = [](const char* label) { prop_cell(label); };
    ctx.commit = [&](const LayerEffect& fx) {
        CompositionCommand c; c.type = CompositionCommand::Type::UpdateLayerEffect;
        c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_enabled = fx.enabled;
        c.crop_params = fx.crop; c.chroma_key_params = fx.chroma_key;
        c.gain_params = fx.gain; c.gate_params = fx.gate; c.compressor_params = fx.compressor;
        c.color_correction_params = fx.color_correction; c.rounded_rect_params = fx.rounded_rect;
        queue.push(c);
    };
    ctx.start_eyedropper = [&](const LayerEffect& fx) {
        st.eyedropper_active = true; st.eyedropper_layer = l->id; st.eyedropper_effect = fx.instance_id;
        st.eyedropper_orig[0] = fx.chroma_key.key_color[0]; st.eyedropper_orig[1] = fx.chroma_key.key_color[1]; st.eyedropper_orig[2] = fx.chroma_key.key_color[2];
        st.eyedropper_cur[0] = fx.chroma_key.key_color[0]; st.eyedropper_cur[1] = fx.chroma_key.key_color[1]; st.eyedropper_cur[2] = fx.chroma_key.key_color[2];
        st.eyedropper_skip_click = true;
    };

    for (size_t i = 0; i < l->effects.size(); ++i) {
        LayerEffect& fx = l->effects[i];
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (!h) continue;
        const char* name = tr(h->descriptor().name_key);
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

        // 橙色折叠条（空标签，仅左侧折叠箭头，不塞文字）
        if (fx.enabled) {
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.58f, 0.30f, 0.08f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.70f, 0.38f, 0.12f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.78f, 0.44f, 0.16f, 1.00f));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.34f, 0.24f, 0.18f, 0.80f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.34f, 0.24f, 0.18f, 0.80f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.34f, 0.24f, 0.18f, 0.80f));
        }
        bool open = ImGui::TreeNodeEx("##fx", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed |
                                       ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_FramePadding);
        ImGui::PopStyleColor(3);   // header 三色

        // 箭头之后：启用复选框 → 白色标题
        ImGui::SameLine();
        bool enabled = fx.enabled;
        if (ImGui::Checkbox("##en", &enabled)) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetLayerEffectEnabled;
            c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_enabled = enabled; queue.push(c);
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        ImGui::TextUnformatted(name);
        ImGui::PopStyleColor();

        // [↑][↓][×] 严格右对齐（不随标题长短漂移）
        float bw = ImGui::GetFrameHeight() * 3.0f + 24.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - bw);
        if (ImGui::SmallButton(tr("effect.up"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect;
            c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = -1; queue.push(c);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("effect.down"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerEffect;
            c.layer = l->id; c.effect_instance = fx.instance_id; c.effect_dir = 1; queue.push(c);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("effect.delete"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayerEffect;
            c.layer = l->id; c.effect_instance = fx.instance_id; queue.push(c);
        }

        ImGui::PopStyleColor(7);   // frame/button/checkmark 七色

        if (open) {
            h->draw_ui(ctx, *l, fx);
            if (ImGui::Button(tr("effect.reset"))) {
                LayerEffect rf = fx; h->reset_params(rf); ctx.commit(rf);
            }
            ImGui::TreePop();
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
        ImGui::EndPopup();
    }
}

void build_properties_panel(UIState& st, Scene& scene, SceneCollection& collection,
                            CompositionCommandQueue& queue,
                            const std::vector<std::shared_ptr<Z2ZSource>>& sources,
                            AudioMixer& mixer, int canvas_w, int canvas_h) {
    ImGui::Begin(win_title("panel.properties", "PanelProperties").c_str(), &st.show_properties);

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
        if (l->is_null) {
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
        } else {
            int src_idx = -1;
            for (int s = 0; s < (int)sources.size(); ++s) if (sources[s] == l->source) { src_idx = s; break; }
            if (source_combo(tr("source"), src_idx, sources)) {
                if (src_idx >= 0 && src_idx < (int)sources.size()) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetSource; c.layer = l->id; c.source = sources[src_idx]->id;
                    queue.push(c);
                }
            }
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
    if (l->has_visual() || l->has_audio()) build_effect_stack(st, l.get(), queue);

    ImGui::End();
}

} // namespace z2z
