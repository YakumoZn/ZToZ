#include "ui_internal.h"
#include "version.h"
#include "output.h"
#include "vcam_output.h"
#include "streamer.h"
#include "hotkey_manager.h"
#include "ffmpeg_installer.h"
#include "browser_installer.h"
#include "plugin_manager.h"
#include "plugin_ui.h"
#include "updater.h"
#include <shellapi.h>
#include <cstring>

namespace z2z {

static bool g_settings_replay_running = false;
static bool g_settings_outputs_active = false;

void ui_settings_set_replay_running(bool running) {
    g_settings_replay_running = running;
}

void ui_settings_set_outputs_active(bool active) {
    g_settings_outputs_active = active;
}

// 应用到系统（录制中锁定/隐藏窗口）
static void apply_settings(const AppSettings& s) {
    SetWindowDisplayAffinity(g_hwnd, s.hide_from_capture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
}

// 滑条 + 手动输入（表格两栏版：label 在左列，右列 = 滑条占剩余 + 固定 84px 输入框）
bool SliderWithInputInt(const char* label, int* v, int vmin, int vmax) {
    bool changed = false;
    prop_cell(label);
    ImGui::PushID(label);
    const float input_w = 84.0f;
    float slider_w = ImGui::GetContentRegionAvail().x - input_w - ImGui::GetStyle().ItemSpacing.x;
    if (slider_w < 40.0f) slider_w = 40.0f;
    ImGui::SetNextItemWidth(slider_w);
    if (ImGui::SliderInt("##slider", v, vmin, vmax)) changed = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(input_w);
    if (ImGui::InputInt("##input", v, 0)) {
        *v = std::clamp(*v, vmin, vmax);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

bool SliderWithInputFloat(const char* label, float* v, float vmin, float vmax, const char* fmt) {
    bool changed = false;
    prop_cell(label);
    ImGui::PushID(label);
    const float input_w = 84.0f;
    float slider_w = ImGui::GetContentRegionAvail().x - input_w - ImGui::GetStyle().ItemSpacing.x;
    if (slider_w < 40.0f) slider_w = 40.0f;
    ImGui::SetNextItemWidth(slider_w);
    if (ImGui::SliderFloat("##slider", v, vmin, vmax)) changed = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(input_w);
    if (ImGui::InputFloat("##input", v, 0.0f, 0.0f, fmt)) {
        *v = std::clamp(*v, vmin, vmax);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

// 热键 (mods, vk) → 可读字符串
static std::string hk_to_string(UINT mods, UINT vk) {
    if (vk == 0) return tr("hotkey.none");
    std::string s;
    if (mods & MOD_CONTROL) s += "Ctrl+";
    if (mods & MOD_ALT) s += "Alt+";
    if (mods & MOD_SHIFT) s += "Shift+";
    if (mods & MOD_WIN) s += "Win+";
    if (vk >= 'A' && vk <= 'Z') s += (char)vk;
    else if (vk >= '0' && vk <= '9') s += (char)vk;
    else if (vk >= VK_F1 && vk <= VK_F12) s += "F" + std::to_string(vk - VK_F1 + 1);
    else s += "VK_" + std::to_string(vk);
    return s;
}

// 热键页签（全宽渲染，脱离外层 ##settings_tbl 双列表，杜绝左侧空白死区）
static void draw_hotkeys_tab(UIState& st, AppSettings& settings) {
    ImGui::Checkbox(tr("hotkey.enabled"), &settings.hotkeys_enabled);
    ImGui::SameLine();
    static char hk_name_filter[64] = {};
    const float reset_w = ImGui::CalcTextSize(tr("hotkey.reset_all")).x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
    float filter_w = ImGui::GetContentRegionAvail().x - reset_w - ImGui::GetStyle().ItemSpacing.x;
    if (filter_w < 60.0f) filter_w = 60.0f;
    ImGui::SetNextItemWidth(filter_w);
    ImGui::InputTextWithHint("##hkname", tr("hotkey.filter_hint"), hk_name_filter, sizeof(hk_name_filter));
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.20f, 0.24f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.28f, 0.34f, 1.0f));
    if (ImGui::Button(tr("hotkey.reset_all"))) { g_hotkeys.reset_all(); g_hotkeys_dirty = true; }
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0, 8.0f));

    ImGui::BeginChild("##hkls", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8, 6));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    if (ImGui::BeginTable("##HotkeyTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("##hname", ImGuiTableColumnFlags_WidthFixed, 125.0f);
        ImGui::TableSetupColumn("##hkey", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##hact", ImGuiTableColumnFlags_WidthFixed, 104.0f);

        auto& entries = g_hotkeys.entries();
        std::string last_cat;
        for (size_t idx = 0; idx < entries.size(); ++idx) {
            const HotkeyEntry& e = entries[idx];
            const std::string label = tr(e.label_key.c_str());
            const std::string cat = tr(e.category_key.c_str());
            if (hk_name_filter[0]) {
                if ((label + " " + cat).find(hk_name_filter) == std::string::npos) continue;
            }
            if (e.category_key != last_cat) {
                last_cat = e.category_key;
                ImGui::TableNextRow();
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImVec4(0.22f, 0.22f, 0.26f, 1.0f)));
                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.88f, 0.95f, 1.0f));
                ImGui::Text("%s", cat.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::PushID(e.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            {
                const float tw = ImGui::CalcTextSize(label.c_str()).x;
                const float cw = ImGui::GetColumnWidth();
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + cw - tw - ImGui::GetStyle().CellPadding.x);
                ImGui::Text("%s", label.c_str());
            }

            ImGui::TableSetColumnIndex(1);
            {
                const bool capturing = ((int)idx == st.hk_capturing);
                ImVec4 base = ImVec4(0.15f, 0.15f, 0.18f, 1.0f);
                ImVec4 border = ImVec4(0.30f, 0.30f, 0.34f, 1.0f);
                if (capturing) { base = ImVec4(0.13f, 0.24f, 0.38f, 1.0f); border = ImVec4(0.35f, 0.60f, 0.95f, 1.0f); }
                else if (e.conflict_system) { border = ImVec4(0.90f, 0.30f, 0.20f, 1.0f); }
                else if (e.conflict_in_app) { border = ImVec4(0.90f, 0.65f, 0.20f, 1.0f); }
                ImGui::PushStyleColor(ImGuiCol_Button, base);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(base.x + 0.06f, base.y + 0.06f, base.z + 0.06f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Border, border);
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.05f, 0.5f));
                std::string slot_str = capturing ? tr("hotkey.capture_hint")
                                    : (e.vk == 0 ? tr("hotkey.none") : hk_to_string(e.mods, e.vk));
                if (ImGui::Button(slot_str.c_str(), ImVec2(-FLT_MIN, 0))) {
                    if (!capturing) { st.hk_capturing = (int)idx; g_hotkeys_capture = true; }
                }
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);
                if (ImGui::IsItemHovered()) {
                    if (e.conflict_system) ImGui::SetTooltip("%s", tr("hotkey.conflict_system"));
                    else if (e.conflict_in_app) ImGui::SetTooltip("%s: %s", tr("hotkey.conflict_in_app"), tr(e.conflict_with.c_str()));
                }
            }

            ImGui::TableSetColumnIndex(2);
            {
                const bool is_default = (e.mods == e.default_mods && e.vk == e.default_vk);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.20f, 0.24f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.32f, 0.40f, 1.0f));
                if (is_default) ImGui::BeginDisabled();
                if (ImGui::SmallButton(tr("hotkey.set_default"))) { g_hotkeys.reset_entry(e.id); g_hotkeys_dirty = true; }
                if (is_default) ImGui::EndDisabled();
                ImGui::SameLine();
                const bool clear_disabled = (e.vk == 0);
                if (clear_disabled) ImGui::BeginDisabled();
                if (ImGui::SmallButton(tr("hotkey.clear"))) { g_hotkeys.clear_entry(e.id); g_hotkeys_dirty = true; }
                if (clear_disabled) ImGui::EndDisabled();
                ImGui::PopStyleColor(2);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar(3);
    ImGui::EndChild();

    if (st.hk_capturing >= 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) { st.hk_capturing = -1; g_hotkeys_capture = false; g_hotkeys_dirty = true; }
        else {
            UINT m = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) & 0x8000) m |= MOD_ALT;
            if (GetKeyState(VK_SHIFT) & 0x8000) m |= MOD_SHIFT;
            if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) m |= MOD_WIN;
            for (int k = 0x08; k <= 0xFE; ++k) {
                if (k == VK_CONTROL || k == VK_MENU || k == VK_SHIFT || k == VK_LWIN || k == VK_RWIN) continue;
                if (GetAsyncKeyState(k) & 0x8000) {
                    if ((size_t)st.hk_capturing < g_hotkeys.entries().size())
                        g_hotkeys.set_binding(g_hotkeys.entries()[st.hk_capturing].id, m, (UINT)k);
                    st.hk_capturing = -1; g_hotkeys_capture = false; g_hotkeys_dirty = true;
                    break;
                }
            }
        }
    }
}

static bool plugin_disabled_in_settings(const AppSettings& settings, const std::string& id) {
    return std::find(settings.disabled_plugins.begin(), settings.disabled_plugins.end(), id) !=
           settings.disabled_plugins.end();
}

static void set_plugin_disabled_in_settings(AppSettings& settings, const std::string& id,
                                            bool disabled) {
    if (id.empty()) return;
    auto it = std::find(settings.disabled_plugins.begin(), settings.disabled_plugins.end(), id);
    if (disabled) {
        if (it == settings.disabled_plugins.end()) settings.disabled_plugins.push_back(id);
    } else if (it != settings.disabled_plugins.end()) {
        settings.disabled_plugins.erase(it);
    }
}

static const char* plugin_state_tr_key(PluginState state) {
    switch (state) {
    case PluginState::Loaded: return "plugins.state_enabled";
    case PluginState::Disabled: return "plugins.state_disabled";
    case PluginState::SafeMode: return "plugins.state_safe_mode";
    case PluginState::Faulted: return "plugins.state_faulted";
    case PluginState::Failed: default: return "plugins.state_failed";
    }
}

static ImVec4 plugin_state_color(PluginState state) {
    switch (state) {
    case PluginState::Loaded: return ImVec4(0.40f, 1.00f, 0.50f, 1.0f);
    case PluginState::Disabled: return ImVec4(0.65f, 0.65f, 0.70f, 1.0f);
    case PluginState::SafeMode: return ImVec4(1.00f, 0.75f, 0.25f, 1.0f);
    case PluginState::Faulted: return ImVec4(1.00f, 0.55f, 0.25f, 1.0f);
    case PluginState::Failed: default: return ImVec4(1.00f, 0.35f, 0.35f, 1.0f);
    }
}

static void draw_plugins_tab(AppSettings& settings) {
    PluginManager& mgr = plugin_manager_instance();

    if (mgr.safe_mode()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", tr("plugins.safe_mode_banner"));
        ImGui::Separator();
    }

    if (ImGui::Button(tr("plugins.open_dir"))) {
        ensure_plugins_directory();
        const std::wstring dir = plugins_directory();
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("plugins.restart_hint"));
    ImGui::Spacing();

    const std::vector<PluginView> views = mgr.views();
    if (views.empty()) {
        ImGui::TextDisabled("%s", tr("plugins.none"));
        return;
    }

    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings;
    if (ImGui::BeginTable("##plugins_tbl", 5, flags)) {
        ImGui::TableSetupColumn(tr("plugins.col_enabled"), ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupColumn(tr("plugins.col_name"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(tr("plugins.col_version"), ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn(tr("plugins.col_author"), ImGuiTableColumnFlags_WidthFixed, 105.0f);
        ImGui::TableSetupColumn(tr("plugins.col_status"), ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableHeadersRow();

        for (const auto& v : views) {
            ImGui::PushID(v.id.c_str());
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            bool enabled = !plugin_disabled_in_settings(settings, v.id);
            if (ImGui::Checkbox("##enabled", &enabled)) {
                set_plugin_disabled_in_settings(settings, v.id, !enabled);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("plugins.col_enabled"));

            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(v.name.c_str());
            if (ImGui::IsItemHovered() && !v.description.empty()) {
                ImGui::SetTooltip("%s", v.description.c_str());
            }
            ImGui::TextDisabled("%s: %s", tr("plugins.id"), v.id.c_str());

            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(v.version.c_str());

            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(v.author.c_str());

            ImGui::TableSetColumnIndex(4);
            ImGui::TextColored(plugin_state_color(v.state), "%s", tr(plugin_state_tr_key(v.state)));
            if (!v.reason.empty()) {
                ImGui::TextWrapped("%s", v.reason.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void build_settings_modal(UIState& st, AppSettings& settings, Recorder& recorder, VcamOutput& vcam,
                          Streamer& streamer,
                          const Scene* scene, const std::shared_ptr<UpdateInfo>& update_info) {
    if (!st.show_settings) return;
    bool open = true;
    ImGuiViewport* main_vp = ImGui::GetMainViewport();
    if (main_vp) {
        ImGui::SetNextWindowViewport(main_vp->ID);
        ImGui::SetNextWindowPos(main_vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSize(ImVec2(860, 520), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(860, 500), ImVec2(FLT_MAX, FLT_MAX));
    if (ImGui::Begin(win_title("settings.title", "SettingsWindow").c_str(), &open,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        z2z_clamp_floating_window();
        const bool recording = recorder.recording();
        const bool output_locked = recording || vcam.running() || streamer.streaming() || g_settings_replay_running;

        const float footer_h = 40.0f;   // 底部 确定/取消/应用 栏
        float content_h = ImGui::GetContentRegionAvail().y - footer_h;
        if (content_h < 120.0f) content_h = 120.0f;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.10f, 0.12f, 1.0f));
        ImGui::BeginChild("##nav", ImVec2(140, content_h));
        if (ImGui::Selectable(tr("settings.general"), st.settings_page == 0)) st.settings_page = 0;
        if (ImGui::Selectable(tr("settings.video"), st.settings_page == 1)) st.settings_page = 1;
        if (ImGui::Selectable(tr("settings.output"), st.settings_page == 2)) st.settings_page = 2;
        if (ImGui::Selectable(tr("settings.audio"), st.settings_page == 3)) st.settings_page = 3;
        if (ImGui::Selectable(tr("settings.vcam"), st.settings_page == 4)) st.settings_page = 4;
        if (ImGui::Selectable(tr("settings.stream"), st.settings_page == 5)) st.settings_page = 5;
        if (ImGui::Selectable(tr("settings.hotkeys"), st.settings_page == 6)) st.settings_page = 6;
        if (ImGui::Selectable(tr("settings.plugins"), st.settings_page == 7)) st.settings_page = 7;
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 12.0f);   // 左栏与右栏间距

        // 离开热键页时自动结束录入，恢复全局热键注册
        if (st.hk_capturing >= 0 && st.settings_page != 6) { st.hk_capturing = -1; g_hotkeys_capture = false; }

        // 统一两栏：左标签列固定 175px，右控件列 Stretch（内容区吃满剩余宽度）
        ImGui::BeginChild("##content", ImVec2(ImGui::GetContentRegionAvail().x, content_h));
        if (st.settings_page != 6 && st.settings_page != 7) {
        if (ImGui::BeginTable("##settings_tbl", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableSetupColumn("##lbl", ImGuiTableColumnFlags_WidthFixed, 320.0f);
            ImGui::TableSetupColumn("##ctl", ImGuiTableColumnFlags_WidthStretch);

            if (st.settings_page == 0) {
                prop_cell(tr("settings.hide_from_capture"));
                ImGui::Checkbox("##hide", &settings.hide_from_capture);
                prop_cell(tr("settings.auto_check_updates"));
                ImGui::Checkbox("##autochk", &settings.auto_check_updates);

                // 当前版本 + 更新镜像 + 手动检查更新
                prop_cell(tr("settings.current_version"));
                ImGui::TextDisabled("v%s", kAppVersion);

                prop_cell(tr("settings.update_mirror"));
                char mirror[512] = {};
                strncpy(mirror, settings.update_mirror_prefix.c_str(), sizeof(mirror) - 1);
                if (ImGui::InputTextWithHint("##update_mirror", "https://gh-proxy.com/", mirror, sizeof(mirror)))
                    settings.update_mirror_prefix = mirror;
                if (!settings.update_mirror_prefix.empty() && !is_valid_update_mirror(settings.update_mirror_prefix))
                    ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", tr("update.mirror_invalid"));
                ImGui::TextWrapped("%s", tr("settings.update_mirror_hint"));

                UpdateInfo::State up = update_info ? update_info->snapshot() : UpdateInfo::State{};
                prop_cell(tr("settings.check_now"));
                const bool checking_now = up.checking;
                if (checking_now) ImGui::BeginDisabled();
                if (ImGui::Button(tr("settings.check_now_btn"))) {
                    st.update_seen = true;   // 手动结果由设置页内联展示，不再弹全局更新弹窗
                    check_for_updates_async(update_info, kAppVersion, settings.ignored_update_version, true);
                }
                if (checking_now) ImGui::EndDisabled();

                prop_cell(tr("settings.check_status"));
                if (up.checking) {
                    ImGui::TextDisabled("%s", tr("update.checking"));
                } else if (!up.error_msg.empty()) {
                    ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", up.error_msg.c_str());
                } else if (up.checked && up.available) {
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), tr("update.found"), up.version.c_str());
                    if (up.downloading) {
                        const float frac = up.total > 0 ? (float)up.downloaded / (float)up.total : 0.0f;
                        ImGui::ProgressBar(frac, ImVec2(260.0f, 0.0f));
                        ImGui::SameLine();
                        if (ImGui::Button(tr("update.cancel"))) cancel_update_download(update_info);
                        ImGui::TextWrapped("%s", up.download_status.c_str());
                    } else if (up.update_ready) {
                        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", tr("update.ready_restart"));
                    } else {
                        if (output_locked) ImGui::BeginDisabled();
                        if (ImGui::Button(tr("update.auto_install")))
                            start_update_download(update_info, settings.update_mirror_prefix, output_locked);
                        if (output_locked) ImGui::EndDisabled();
                        ImGui::SameLine();
                        if (ImGui::Button(tr("update.manual_page")))
                            ShellExecuteW(nullptr, L"open", wide_from_utf8(up.html_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        if (output_locked) ImGui::TextDisabled("%s", tr("update.outputs_active"));
                        if (up.download_failed && !up.download_error.empty())
                            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), tr("update.failed"), up.download_error.c_str());
                    }
                } else if (up.checked) {
                    ImGui::TextDisabled(tr("update.uptodate"), up.latest_version.c_str());
                } else {
                    ImGui::TextDisabled("-");
                }

                prop_cell(tr("settings.language"));
                const char* langs[] = {"中文", "English", "日本語"};
                int lidx = (settings.language == "en-US") ? 1 : (settings.language == "ja-JP") ? 2 : 0;
                if (ImGui::Combo("##lang", &lidx, langs, 3)) {
                    settings.language = (lidx == 0) ? "zh-CN" : (lidx == 1) ? "en-US" : "ja-JP";
                    st.pending_language = settings.language;   // 延迟到帧首 i18n_load，避免帧中失效 tr() 指针
                    SetWindowTextW(g_hwnd, wide_from_utf8(app_window_title()).c_str());
                }

                prop_cell(tr("settings.close_to_tray"));
                ImGui::Checkbox("##closetray", &settings.close_to_tray);

                prop_cell(tr("settings.mouse_highlight"));
                ImGui::Checkbox("##mousehl", &settings.mouse_highlight_enabled);

                prop_cell(tr("settings.snap_enabled"));
                ImGui::Checkbox("##snap2d", &settings.snap_2d);

                prop_cell(tr("settings.snap_distance"));
                const bool snap_disabled = !settings.snap_2d;
                if (snap_disabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                float snapd = settings.snap_distance_px;
                if (ImGui::InputFloat("##snapd", &snapd, 1.0f, 1.0f, "%.1f px")) {
                    if (snapd < 0.0f) snapd = 0.0f;
                    if (snapd > 100.0f) snapd = 100.0f;
                    settings.snap_distance_px = snapd;
                }
                if (snap_disabled) ImGui::EndDisabled();
            } else if (st.settings_page == 1) {
                if (recording) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.3f, 0.3f, 1));
                    ImGui::TextWrapped("%s", tr("settings.recording_locked"));
                    ImGui::PopStyleColor();
                }
                prop_cell(tr("settings.follow_scene"));
                if (output_locked) ImGui::BeginDisabled();
                ImGui::Checkbox("##follow", &settings.follow_scene_resolution);
                if (output_locked) ImGui::EndDisabled();
                const bool follow = settings.follow_scene_resolution;
                const bool res_locked = follow || output_locked;
                if (res_locked) ImGui::BeginDisabled();
                prop_cell(tr("settings.canvas"));
                const char* presets[] = {"1280x720", "1920x1080", "2560x1440"};
                int pidx = 0;
                if (settings.canvas_width == 1920 && settings.canvas_height == 1080) pidx = 1;
                else if (settings.canvas_width == 2560 && settings.canvas_height == 1440) pidx = 2;
                if (ImGui::Combo("##canvas", &pidx, presets, 3)) {
                    if (pidx == 0) { settings.canvas_width = 1280; settings.canvas_height = 720; }
                    else if (pidx == 1) { settings.canvas_width = 1920; settings.canvas_height = 1080; }
                    else { settings.canvas_width = 2560; settings.canvas_height = 1440; }
                }
                prop_cell(tr("settings.fps"));
                const char* fpsv[] = {"30", "60"};
                int fidx = (settings.fps == 30) ? 0 : 1;
                if (ImGui::Combo("##fps", &fidx, fpsv, 2)) settings.fps = (fidx == 0) ? 30 : 60;
                if (res_locked) ImGui::EndDisabled();
                if (follow && scene)
                    ImGui::TextDisabled("%s: %dx%d @ %d %s", tr("settings.current_scene"),
                                        scene->width, scene->height, scene->fps, tr("settings.fps"));
                prop_cell(tr("settings.scene_transition"));
                const char* transitions[] = {tr("settings.transition_none"), tr("settings.transition_fade")};
                int trans_idx = settings.scene_transition_type == 1 ? 1 : 0;
                if (ImGui::Combo("##scene_transition", &trans_idx, transitions, 2))
                    settings.scene_transition_type = trans_idx;
                const bool trans_enabled = settings.scene_transition_type != 0;
                prop_cell(tr("settings.transition_ms"));
                if (!trans_enabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                if (ImGui::InputInt("##transition_ms", &settings.scene_transition_ms, 10, 50)) {
                    if (settings.scene_transition_ms < 50) settings.scene_transition_ms = 50;
                    if (settings.scene_transition_ms > 3000) settings.scene_transition_ms = 3000;
                }
                ImGui::SameLine();
                ImGui::TextDisabled("ms");
                if (!trans_enabled) ImGui::EndDisabled();
            } else if (st.settings_page == 2) {
                // 录制后端 + 录屏码率（录屏中锁定）
                if (recording) ImGui::BeginDisabled();
                prop_cell(tr("settings.record_backend"));
                const char* backends[] = { tr("settings.record_backend_mf"), tr("settings.record_backend_ffmpeg") };
                int bidx = settings.recording_backend == 1 ? 1 : 0;
                if (ImGui::Combo("##rbackend", &bidx, backends, 2)) settings.recording_backend = bidx;
                SliderWithInputInt(tr("settings.record_bitrate"), &settings.record_video_bitrate_kbps, 2000, 50000);
                ImGui::TextWrapped("%s", tr("settings.record_backend_hint"));
                if (recording) ImGui::EndDisabled();

                if (recording) {
                    ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s", tr("settings.recording_locked"));
                } else {
                    prop_cell(tr("settings.recording_dir"));
                    char dirbuf[512];
                    memset(dirbuf, 0, sizeof(dirbuf));
                    strncpy(dirbuf, settings.recording_dir.c_str(), sizeof(dirbuf) - 1);
                    char hint[512];
                    snprintf(hint, sizeof(hint), tr("settings.recording_dir_default"),
                             utf8_from_wide(default_recordings_dir()).c_str());
                    float btn_w = ImGui::CalcTextSize(tr("settings.browse")).x + ImGui::GetStyle().FramePadding.x * 2.0f + 4.0f;
                    float input_w = ImGui::GetContentRegionAvail().x - btn_w - ImGui::GetStyle().ItemSpacing.x;
                    if (input_w < 40.0f) input_w = 40.0f;
                    ImGui::SetNextItemWidth(input_w);
                    if (ImGui::InputTextWithHint("##dir", hint, dirbuf, sizeof(dirbuf))) settings.recording_dir = dirbuf;
                    ImGui::SameLine();
                    if (ImGui::Button(tr("settings.browse"))) {
                        std::wstring dir;
                        if (pick_folder(dir)) settings.recording_dir = utf8_from_wide(dir);
                    }

                    prop_cell(tr("settings.encoder"));
                    const char* encoders[] = {"libx264", "h264_nvenc", "h264_amf", "h264_qsv"};
                    int eidx = 0;
                    for (int i = 0; i < 4; ++i) if (settings.encoder == encoders[i]) { eidx = i; break; }
                    if (ImGui::Combo("##enc", &eidx, encoders, 4)) settings.encoder = encoders[eidx];

                    // FFmpeg 状态与操作区
                    prop_cell(tr("ffmpeg.title"));
                    std::wstring ff = resolve_ffmpeg_path(settings.ffmpeg_path);
                    if (ff.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", tr("ffmpeg.not_found"));
                    else ImGui::TextWrapped("%s", utf8_from_wide(ff).c_str());

                    prop_cell(tr("ffmpeg.download"));
                    FfmpegInstallState fs = ffmpeg_install_state();
                    if (fs.status == 1 || fs.status == 2) {
                        float frac = (fs.total > 0) ? (float)fs.downloaded / (float)fs.total : 0.0f;
                        ImGui::ProgressBar(frac, ImVec2(-1, 0));
                        ImGui::SameLine();
                        if (ImGui::SmallButton(tr("ffmpeg.cancel"))) cancel_ffmpeg_install();
                    } else if (ImGui::Button(tr("ffmpeg.download"))) {
                        start_ffmpeg_install();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(tr("ffmpeg.browse"))) {
                        wchar_t buf[MAX_PATH] = {};
                        OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                        ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
                        ofn.lpstrFilter = L"ffmpeg.exe\0ffmpeg.exe\0\0";
                        ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
                        if (GetOpenFileNameW(&ofn)) { settings.ffmpeg_path = utf8_from_wide(buf); }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(tr("ffmpeg.open_page")))
                        ShellExecuteW(nullptr, L"open", L"https://www.gyan.dev/ffmpeg/builds/", nullptr, nullptr, SW_SHOW);
                    if (!settings.ffmpeg_path.empty()) {
                        ImGui::SameLine();
                        if (ImGui::Button(tr("ffmpeg.clear"))) settings.ffmpeg_path.clear();
                    }
                    if (fs.status == 4 && !fs.error.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
                        ImGui::TextWrapped("%s", fs.error.c_str());
                        ImGui::PopStyleColor();
                    }
                    // 浏览器扩展下载/解压失败同样透出技术原因（复用现有状态区，不新增翻译 key）。
                    const BrowserInstallState bs = browser_install_snapshot();
                    if (bs.status == BrowserInstallStatus::Failed && !bs.error.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
                        ImGui::TextWrapped("%s %s", tr("browser.install_failed"), bs.error.c_str());
                        ImGui::PopStyleColor();
                    }

                    prop_cell(tr("settings.rate_control"));
                    const char* rc[] = {"CRF", "CBR"};
                    int ridx = (settings.rate_control == "CBR") ? 1 : 0;
                    if (ImGui::Combo("##rc", &ridx, rc, 2)) settings.rate_control = (ridx == 0) ? "CRF" : "CBR";

                    SliderWithInputInt(tr("settings.crf"), &settings.crf, 0, 51);
                    SliderWithInputInt(tr("settings.bitrate"), &settings.bitrate_kbps, 500, 50000);

                    prop_cell(tr("settings.container"));
                    const char* cont[] = {"mp4", "mkv"};
                    int cidx = (settings.container == "mkv") ? 1 : 0;
                    if (ImGui::Combo("##cont", &cidx, cont, 2)) settings.container = (cidx == 0) ? "mp4" : "mkv";
                }

                prop_cell(tr("settings.replay_enabled"));
                ImGui::Checkbox("##replayon", &settings.replay_buffer_enabled);

                prop_cell(tr("settings.replay_duration"));
                const bool replay_disabled = !settings.replay_buffer_enabled;
                if (replay_disabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                int rbs = settings.replay_buffer_seconds;
                if (ImGui::InputInt("##replaysec", &rbs, 5, 5)) {
                    if (rbs < 5) rbs = 5;
                    if (rbs > 300) rbs = 300;
                    settings.replay_buffer_seconds = rbs;
                }
                if (replay_disabled) ImGui::EndDisabled();
            } else if (st.settings_page == 3) {
                ImGui::TextDisabled("48 kHz / 2ch");
                prop_cell(tr("settings.audio_bitrate"));
                const char* abr[] = {"128", "192", "320"};
                int aidx = (settings.audio_bitrate_kbps == 128) ? 0 : (settings.audio_bitrate_kbps == 320 ? 2 : 1);
                if (ImGui::Combo("##abr", &aidx, abr, 3))
                    settings.audio_bitrate_kbps = (aidx == 0) ? 128 : (aidx == 2 ? 320 : 192);
                prop_cell(tr("settings.audio_recording"));
                ImGui::Checkbox("##arec", &settings.enable_audio_recording);

                prop_cell(tr("settings.multitrack"));
                ImGui::Checkbox("##mtrack", &settings.record_multitrack_audio);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("settings.multitrack_tip"));

                prop_cell(tr("settings.mic_gate"));
                ImGui::Checkbox("##mgate", &settings.mic_gate_enabled);
                prop_cell(tr("settings.mic_gate_threshold"));
                const bool gate_disabled = !settings.mic_gate_enabled;
                if (gate_disabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                float mgt = settings.mic_gate_threshold_db;
                if (ImGui::InputFloat("##mgatet", &mgt, 1.0f, 1.0f, "%.1f dB")) {
                    if (mgt < -80.0f) mgt = -80.0f; if (mgt > 0.0f) mgt = 0.0f;
                    settings.mic_gate_threshold_db = mgt;
                }
                if (gate_disabled) ImGui::EndDisabled();

                prop_cell(tr("settings.ducking"));
                ImGui::Checkbox("##duck", &settings.audio_ducking_enabled);
                const bool duck_disabled = !settings.audio_ducking_enabled;
                prop_cell(tr("settings.ducking_threshold"));
                if (duck_disabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                float dth = settings.ducking_threshold_db;
                if (ImGui::InputFloat("##duckt", &dth, 1.0f, 1.0f, "%.1f dB")) {
                    if (dth < -60.0f) dth = -60.0f; if (dth > 0.0f) dth = 0.0f;
                    settings.ducking_threshold_db = dth;
                }
                if (duck_disabled) ImGui::EndDisabled();

                prop_cell(tr("settings.ducking_amount"));
                if (duck_disabled) ImGui::BeginDisabled();
                ImGui::SetNextItemWidth(120.0f);
                float dam = settings.ducking_amount_db;
                if (ImGui::InputFloat("##ducka", &dam, 1.0f, 1.0f, "%.1f dB")) {
                    if (dam < -36.0f) dam = -36.0f; if (dam > 0.0f) dam = 0.0f;
                    settings.ducking_amount_db = dam;
                }
                if (duck_disabled) ImGui::EndDisabled();
            } else if (st.settings_page == 4) {
                // 虚拟摄像机：注册状态 + 注册/卸载
                VcamRegState rs = vcam.check_registration();
                prop_cell(tr("vcam.status"));
                switch (rs) {
                case VcamRegState::MissingDll:
                    ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", tr("vcam.status_missing"));
                    break;
                case VcamRegState::NotRegistered:
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", tr("vcam.status_not_registered"));
                    break;
                case VcamRegState::StalePath:
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", tr("vcam.status_stale"));
                    break;
                default:
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", tr("vcam.status_ready"));
                    break;
                }
                prop_cell(tr("vcam.register"));
                if (ImGui::Button(tr("vcam.register_btn"))) vcam.register_drivers();
                prop_cell(tr("vcam.unregister"));
                if (ImGui::Button(tr("vcam.unregister_btn"))) {
                    if (vcam.running()) vcam.stop();   // 卸载前先停推帧
                    vcam.unregister_drivers();
                }
            } else if (st.settings_page == 5) {
                // 推流（RTMP）
                const bool streaming = streamer.streaming();
                if (streaming)
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.2f, 1.0f), "%s", tr("stream.locked"));
                if (streaming) ImGui::BeginDisabled();

                prop_cell(tr("stream.preset"));
                const char* spresets[] = { tr("stream.preset_custom"), tr("stream.preset_bilibili"),
                                           tr("stream.preset_twitch"), tr("stream.preset_youtube") };
                int pidx = std::clamp(settings.stream_preset_index, 0, 3);
                if (ImGui::Combo("##spreset", &pidx, spresets, 4)) {
                    settings.stream_preset_index = pidx;
                    if (pidx == 1)      settings.rtmp_url = "rtmp://live-push.bilivideo.com/live-bvc/";
                    else if (pidx == 2) settings.rtmp_url = "rtmp://live.twitch.tv/app/";
                    else if (pidx == 3) settings.rtmp_url = "rtmp://a.rtmp.youtube.com/live2/";
                }

                prop_cell(tr("stream.url"));
                char urlbuf[512];
                memset(urlbuf, 0, sizeof(urlbuf));
                strncpy(urlbuf, settings.rtmp_url.c_str(), sizeof(urlbuf) - 1);
                if (ImGui::InputTextWithHint("##surl", "rtmp://...", urlbuf, sizeof(urlbuf)))
                    settings.rtmp_url = urlbuf;

                prop_cell(tr("stream.key"));
                char keybuf[512];
                memset(keybuf, 0, sizeof(keybuf));
                strncpy(keybuf, settings.rtmp_key.c_str(), sizeof(keybuf) - 1);
                const float kbtn_w = ImGui::CalcTextSize(tr(st.stream_show_key ? "stream.hide_key" : "stream.show_key")).x + 24.0f;
                float kin_w = ImGui::GetContentRegionAvail().x - kbtn_w - ImGui::GetStyle().ItemSpacing.x;
                if (kin_w < 80.0f) kin_w = 80.0f;
                ImGui::SetNextItemWidth(kin_w);
                if (ImGui::InputText("##skey", keybuf, sizeof(keybuf),
                                     st.stream_show_key ? 0 : ImGuiInputTextFlags_Password))
                    settings.rtmp_key = keybuf;
                ImGui::SameLine();
                if (ImGui::Button(tr(st.stream_show_key ? "stream.hide_key" : "stream.show_key")))
                    st.stream_show_key = !st.stream_show_key;

                SliderWithInputInt(tr("stream.video_bitrate"), &settings.stream_video_bitrate_kbps, 1000, 20000);

                prop_cell(tr("stream.audio_bitrate"));
                const char* sabr[] = {"96", "128", "160", "192", "320"};
                int saidx = 2;
                if (settings.stream_audio_bitrate_kbps == 96) saidx = 0;
                else if (settings.stream_audio_bitrate_kbps == 128) saidx = 1;
                else if (settings.stream_audio_bitrate_kbps == 192) saidx = 3;
                else if (settings.stream_audio_bitrate_kbps == 320) saidx = 4;
                if (ImGui::Combo("##sabr", &saidx, sabr, 5)) {
                    const int vals[5] = {96, 128, 160, 192, 320};
                    settings.stream_audio_bitrate_kbps = vals[saidx];
                }

                ImGui::TextWrapped("%s", tr("stream.hint"));

                if (streaming) ImGui::EndDisabled();
            }
            ImGui::EndTable();
        }
        } else if (st.settings_page == 6) {
            draw_hotkeys_tab(st, settings);
        } else {
            draw_plugins_tab(settings);
        }
        ImGui::EndChild();

        // 底部按钮栏（右对齐贴底，顺序 确定 | 取消 | 应用）
        {
            float bw = 0.0f;
            const char* bl[3] = { tr("settings.ok"), tr("settings.cancel"), tr("settings.apply") };
            for (int i = 0; i < 3; ++i) bw += ImGui::CalcTextSize(bl[i]).x + ImGui::GetStyle().FramePadding.x * 2.0f;
            bw += ImGui::GetStyle().ItemSpacing.x * 2.0f;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - bw);

            if (ImGui::Button(tr("settings.ok"))) {
                g_hotkeys.store_bindings(settings);
                save_settings(settings, settings_path().c_str());
                apply_settings(settings);
                st.stream_show_key = false;
                st.hk_capturing = -1; g_hotkeys_capture = false;
                st.show_settings = false;
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("settings.cancel"))) {
                settings = st.settings_backup;
                st.stream_show_key = false;
                st.hk_capturing = -1; g_hotkeys_capture = false;
                st.show_settings = false;
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("settings.apply"))) {
                g_hotkeys.store_bindings(settings);
                save_settings(settings, settings_path().c_str());
                apply_settings(settings);
            }
        }
        ImGui::End();
    }
    if (!open) { settings = st.settings_backup; st.stream_show_key = false; st.hk_capturing = -1; g_hotkeys_capture = false; st.show_settings = false; }
}

void build_update_modal(UIState& st, AppSettings& settings, const std::shared_ptr<UpdateInfo>& update_info) {
    if (!update_info) return;
    UpdateInfo::State up = update_info->snapshot();
    if (!up.available) return;

    if (!st.update_seen) {   // 本会话首次检测到 → 打开
        st.update_seen = true;
        st.show_update = true;
    }
    if (!st.show_update) return;

    z2z_prepare_modal_center();
    ImGui::OpenPopup(tr("update.title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("update.title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        z2z_clamp_floating_window();
        ImGui::Text(tr("update.current"), kAppVersion);
        ImGui::Text(tr("update.new"), up.version.c_str());
        ImGui::BeginChild("##update_body", ImVec2(420.0f, 180.0f), true);
        ImGui::TextWrapped("%s", up.body.c_str());
        ImGui::EndChild();

        if (up.downloading) {
            const float frac = up.total > 0 ? (float)up.downloaded / (float)up.total : 0.0f;
            ImGui::ProgressBar(frac, ImVec2(400.0f, 0.0f));
            ImGui::TextWrapped("%s", up.download_status.c_str());
            if (ImGui::Button(tr("update.cancel"))) cancel_update_download(update_info);
        } else if (up.update_ready) {
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", tr("update.ready_restart"));
        } else {
            if (up.download_failed && !up.download_error.empty())
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), tr("update.failed"), up.download_error.c_str());
            if (g_settings_outputs_active) ImGui::TextDisabled("%s", tr("update.outputs_active"));
            if (g_settings_outputs_active) ImGui::BeginDisabled();
            if (ImGui::Button(tr("update.auto")))
                start_update_download(update_info, settings.update_mirror_prefix, g_settings_outputs_active);
            if (g_settings_outputs_active) ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(tr("update.manual"))) {
                ShellExecuteW(nullptr, L"open", wide_from_utf8(up.html_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                st.show_update = false;
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("update.later"))) st.show_update = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_update = false;
}

} // namespace z2z
