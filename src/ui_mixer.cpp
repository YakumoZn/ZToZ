#include "ui_internal.h"
#include "media_source.h"
#include "browser_source.h"

namespace z2z {

void build_mixer_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue, AudioMixer& mixer) {
    ImGui::Begin(win_title("panel.mixer", "PanelMixer").c_str(), &st.show_mixer);
    bool any = false;
    for (auto& l : scene.layers()) {
        bool produces = l->is_audio;
        if (l->is_media) {
            auto* ms = dynamic_cast<MediaSource*>(l->source.get());
            produces = ms && ms->have_audio();
        } else if (l->is_browser) {
            produces = l->browser_props.control_audio;
        } else if (l->is_window) {
            produces = l->window_props.capture_audio;
        } else if (l->is_game) {
            produces = l->game_props.capture_audio;
        }
        if (!produces) continue;
        any = true;

        ImGui::PushID((int)l->id);
        std::string name = std::string(layer_type_tag(l.get())) + " " + l->name;
        if (ImGui::Selectable(name.c_str(), st.selected == l->id)) {
            st.selected = l->id; st.camera_selected = false;
        }

        auto lv = mixer.get_level(l->id);
        level_meters(lv.first, lv.second, 8.0f);

        // 音量 + 静音（按类型走各自属性与命令）
        if (l->is_audio) {
            float vol = l->audio_volume * 100.0f;
            if (ImGui::SliderFloat("##vol", &vol, 0.0f, 200.0f, "%.0f%%")) {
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
        } else if (l->is_media) {
            float vol = l->media_props.volume * 100.0f;
            if (ImGui::SliderFloat("##vol", &vol, 0.0f, 200.0f, "%.0f%%")) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetMedia; c.layer = l->id;
                c.media_props = l->media_props; c.media_props.volume = vol / 100.0f;
                queue.push(c);
            }
            bool muted = l->media_props.muted;
            if (ImGui::Checkbox(tr("audio.muted"), &muted)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetMedia; c.layer = l->id;
                c.media_props = l->media_props; c.media_props.muted = muted;
                queue.push(c);
            }
        } else if (l->is_browser) {
            float vol = l->browser_props.volume * 100.0f;
            if (ImGui::SliderFloat("##vol", &vol, 0.0f, 200.0f, "%.0f%%")) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetBrowser; c.layer = l->id;
                c.browser_props = l->browser_props; c.browser_props.volume = vol / 100.0f;
                queue.push(c);
            }
            bool muted = l->browser_props.muted;
            if (ImGui::Checkbox(tr("audio.muted"), &muted)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetBrowser; c.layer = l->id;
                c.browser_props = l->browser_props; c.browser_props.muted = muted;
                queue.push(c);
            }
        } else if (l->is_window || l->is_game) {
            float vol = l->audio_volume * 100.0f;
            if (ImGui::SliderFloat("##vol", &vol, 0.0f, 200.0f, "%.0f%%")) {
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
        }
        ImGui::PopID();
    }
    if (!any) ImGui::TextDisabled("%s", tr("mixer.empty"));
    ImGui::End();
}

} // namespace z2z
