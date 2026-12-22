#include "ui_internal.h"
#include "version.h"
#include "output.h"
#include "vcam_output.h"
#include "streamer.h"
#include "ffmpeg_installer.h"
#include <shellapi.h>
#include <cstring>

namespace z2z {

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

void build_settings_modal(UIState& st, AppSettings& settings, Recorder& recorder, VcamOutput& vcam,
                          Streamer& streamer,
                          const Scene* scene, const std::shared_ptr<UpdateInfo>& update_info) {
    if (!st.show_settings) return;
    bool open = true;
    ImGui::SetNextWindowSize(ImVec2(700, 320), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(win_title("settings.title", "SettingsWindow").c_str(), &open,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        bool recording = recorder.recording();

        ImGui::BeginChild("##nav", ImVec2(110, 260));
        if (ImGui::Selectable(tr("settings.general"), st.settings_page == 0)) st.settings_page = 0;
        if (ImGui::Selectable(tr("settings.video"), st.settings_page == 1)) st.settings_page = 1;
        if (ImGui::Selectable(tr("settings.output"), st.settings_page == 2)) st.settings_page = 2;
        if (ImGui::Selectable(tr("settings.audio"), st.settings_page == 3)) st.settings_page = 3;
        if (ImGui::Selectable(tr("settings.vcam"), st.settings_page == 4)) st.settings_page = 4;
        if (ImGui::Selectable(tr("settings.stream"), st.settings_page == 5)) st.settings_page = 5;
        ImGui::EndChild();
        ImGui::SameLine();

        // 统一两栏：左标签列固定 175px，右控件列 Stretch
        ImGui::BeginChild("##content", ImVec2(560, 260));
        if (ImGui::BeginTable("##settings_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("##lbl", ImGuiTableColumnFlags_WidthFixed, 175.0f);
            ImGui::TableSetupColumn("##ctl", ImGuiTableColumnFlags_WidthStretch);

            if (st.settings_page == 0) {
                prop_cell(tr("settings.hide_from_capture"));
                ImGui::Checkbox("##hide", &settings.hide_from_capture);
                prop_cell(tr("settings.auto_check_updates"));
                ImGui::Checkbox("##autochk", &settings.auto_check_updates);

                // 当前版本 + 手动检查更新
                prop_cell(tr("settings.current_version"));
                ImGui::TextDisabled("v%s", kAppVersion);

                UpdateInfo::State up = update_info ? update_info->snapshot() : UpdateInfo::State{};
                prop_cell(tr("settings.check_now"));
                if (up.checking) ImGui::BeginDisabled();
                if (ImGui::Button(tr("settings.check_now_btn"))) {
                    st.update_seen = true;   // 手动结果由设置页内联展示，不再弹全局更新弹窗
                    check_for_updates_async(update_info, kAppVersion, settings.ignored_update_version, true);
                }
                if (up.checking) ImGui::EndDisabled();

                prop_cell(tr("settings.check_status"));
                if (up.checking) {
                    ImGui::TextDisabled("%s", tr("update.checking"));
                } else if (!up.error_msg.empty()) {
                    ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", up.error_msg.c_str());
                } else if (up.checked && up.available) {
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), tr("update.found"), up.version.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton(tr("update.download"))) {
                        ShellExecuteW(nullptr, L"open", wide_from_utf8(up.html_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
            } else if (st.settings_page == 1) {
                if (recording) {
                    ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s", tr("settings.recording_locked"));
                } else {
                    prop_cell(tr("settings.follow_scene"));
                    ImGui::Checkbox("##follow", &settings.follow_scene_resolution);
                    bool follow = settings.follow_scene_resolution;
                    if (follow) ImGui::BeginDisabled();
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
                    if (follow) ImGui::EndDisabled();
                    if (follow && scene)
                        ImGui::TextDisabled("%s: %dx%d @ %d fps", tr("settings.current_scene"),
                                            scene->width, scene->height, scene->fps);
                }
            } else if (st.settings_page == 2) {
                // 录制后端 + 录屏码率（录屏中锁定）
                if (recording) ImGui::BeginDisabled();
                prop_cell(tr("settings.record_backend"));
                const char* backends[] = { tr("settings.record_backend_mf"), tr("settings.record_backend_ffmpeg") };
                int bidx = settings.recording_backend == 1 ? 1 : 0;
                if (ImGui::Combo("##rbackend", &bidx, backends, 2)) settings.recording_backend = bidx;
                SliderWithInputInt(tr("settings.record_bitrate"), &settings.record_video_bitrate_kbps, 2000, 50000);
                ImGui::TextDisabled("%s", tr("settings.record_backend_hint"));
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
            } else if (st.settings_page == 3) {
                ImGui::TextDisabled("48 kHz, 2ch (stereo)");
                prop_cell(tr("settings.audio_bitrate"));
                const char* abr[] = {"128", "192", "320"};
                int aidx = (settings.audio_bitrate_kbps == 128) ? 0 : (settings.audio_bitrate_kbps == 320 ? 2 : 1);
                if (ImGui::Combo("##abr", &aidx, abr, 3))
                    settings.audio_bitrate_kbps = (aidx == 0) ? 128 : (aidx == 2 ? 320 : 192);
                prop_cell(tr("settings.audio_recording"));
                ImGui::Checkbox("##arec", &settings.enable_audio_recording);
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
                int pidx = settings.stream_preset_index;
                if (ImGui::Combo("##spreset", &pidx, spresets, 4)) {
                    settings.stream_preset_index = pidx;
                    if (pidx == 2) settings.rtmp_url = "rtmp://live.twitch.tv/app/";
                    else if (pidx == 3) settings.rtmp_url = "rtmp://a.rtmp.youtube.com/live2/";
                }
                if (pidx == 1 && settings.rtmp_url.empty())
                    ImGui::TextDisabled("rtmp://live-push.bilivideo.com/live-bvc/");

                prop_cell(tr("stream.url"));
                char urlbuf[512];
                memset(urlbuf, 0, sizeof(urlbuf));
                strncpy(urlbuf, settings.rtmp_url.c_str(), sizeof(urlbuf) - 1);
                if (ImGui::InputText("##surl", urlbuf, sizeof(urlbuf))) settings.rtmp_url = urlbuf;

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

                ImGui::TextDisabled("%s", tr("stream.hint"));

                if (streaming) ImGui::EndDisabled();
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();

        if (ImGui::Button(tr("settings.ok"))) {
            save_settings(settings, settings_path().c_str());
            apply_settings(settings);
            st.stream_show_key = false;
            st.show_settings = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("settings.cancel"))) {
            settings = st.settings_backup;
            st.stream_show_key = false;
            st.show_settings = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("settings.apply"))) {
            save_settings(settings, settings_path().c_str());
            apply_settings(settings);
        }
        ImGui::End();
    }
    if (!open) { settings = st.settings_backup; st.stream_show_key = false; st.show_settings = false; }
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

    ImGui::OpenPopup(tr("update.title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("update.title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s", tr("update.current"), kAppVersion);
        ImGui::Text("%s", tr("update.new"), up.version.c_str());
        ImGui::BeginChild("##update_body", ImVec2(420.0f, 180.0f), true);
        ImGui::TextWrapped("%s", up.body.c_str());
        ImGui::EndChild();

        if (ImGui::Button(tr("update.open"))) {
            ShellExecuteW(nullptr, L"open", wide_from_utf8(up.html_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            st.show_update = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("update.close"))) st.show_update = false;
        ImGui::SameLine();
        if (ImGui::Button(tr("update.ignore"))) {
            settings.ignored_update_version = up.version;
            save_settings(settings, settings_path().c_str());
            st.show_update = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_update = false;
}

} // namespace z2z
