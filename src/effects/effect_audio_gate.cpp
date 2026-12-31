#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "imgui.h"
#include "i18n.h"
#include <cmath>
#include <algorithm>

namespace z2z {

namespace {
struct AudioGateHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }

    bool supports_layer(const Layer& layer) const override { return layer.has_audio(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::AudioGate) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::AudioGate; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.gate = GateEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["close_threshold_db"] = fx.gate.close_threshold_db;
        out["open_threshold_db"] = fx.gate.open_threshold_db;
        out["attack_ms"] = fx.gate.attack_ms;
        out["hold_ms"] = fx.gate.hold_ms;
        out["release_ms"] = fx.gate.release_ms;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.gate.close_threshold_db = in.value("close_threshold_db", -32.0f);
        fx.gate.open_threshold_db = in.value("open_threshold_db", -26.0f);
        fx.gate.attack_ms = in.value("attack_ms", 25.0f);
        fx.gate.hold_ms = in.value("hold_ms", 200.0f);
        fx.gate.release_ms = in.value("release_ms", 150.0f);
    }

    void process_audio(const LayerEffect& fx, float* s, int frames, int sr, AudioEffectDspState& st) const override {
        if (!s || frames <= 0 || sr <= 0) return;
        const GateEffectParams& p = fx.gate;
        auto finite_or = [](float v, float def) { return std::isfinite(v) ? v : def; };
        const float close_db = std::clamp(finite_or(p.close_threshold_db, -32.0f), -60.0f, 0.0f);
        const float open_db = std::max(close_db, std::clamp(finite_or(p.open_threshold_db, -26.0f), -60.0f, 0.0f));
        const float attack_ms = std::clamp(finite_or(p.attack_ms, 25.0f), 0.0f, 500.0f);
        const float hold_ms = std::clamp(finite_or(p.hold_ms, 200.0f), 0.0f, 2000.0f);
        const float release_ms = std::clamp(finite_or(p.release_ms, 150.0f), 0.0f, 2000.0f);
        auto env_coef = [sr](float ms) -> float {
            if (ms <= 0.0f) return 0.0f;   // 0ms = 立即响应，避免 1/0
            return std::exp(-1.0f / (0.001f * ms * (float)sr));
        };
        const float attack_coef = env_coef(attack_ms);
        const float release_coef = env_coef(release_ms);
        int hold_frames = (int)(0.001f * hold_ms * (float)sr);
        if (hold_frames < 0) hold_frames = 0;
        if (!std::isfinite(st.gate_env_db)) st.gate_env_db = -80.0f;
        if (st.gate_hold_frames < 0) st.gate_hold_frames = 0;
        for (int i = 0; i < frames; ++i) {
            float& l = s[i * 2];
            float& r = s[i * 2 + 1];
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            float peak = std::max(std::fabs(l), std::fabs(r));
            float db = 20.0f * std::log10(peak + 1e-9f);
            if (st.gate_open) {
                if (db > close_db) st.gate_hold_frames = hold_frames;   // 高于关闭阈值，重置保持
                else if (st.gate_hold_frames > 0) st.gate_hold_frames--;
                else st.gate_open = false;                              // 保持耗尽 → 关闭
            } else {
                if (db > open_db) st.gate_open = true;                  // 高于开启阈值 → 打开
            }
            float target_db = st.gate_open ? 0.0f : -80.0f;
            float coef = (target_db > st.gate_env_db) ? attack_coef : release_coef;
            st.gate_env_db = target_db + (st.gate_env_db - target_db) * coef;
            if (!std::isfinite(st.gate_env_db)) st.gate_env_db = target_db;
            float g = std::pow(10.0f, st.gate_env_db / 20.0f);
            l *= g; r *= g;
        }
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##gate_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.gate_close"));
            ch |= ImGui::SliderFloat("##gcl", &u.gate.close_threshold_db, -60.0f, 0.0f, "%.1f dB");
            ctx.prop_cell(tr("effect.gate_open"));
            ch |= ImGui::SliderFloat("##gop", &u.gate.open_threshold_db, -60.0f, 0.0f, "%.1f dB");
            if (u.gate.open_threshold_db < u.gate.close_threshold_db) u.gate.open_threshold_db = u.gate.close_threshold_db;
            ctx.prop_cell(tr("effect.gate_attack"));
            ch |= ImGui::SliderFloat("##gat", &u.gate.attack_ms, 0.0f, 500.0f, "%.0f ms");
            ctx.prop_cell(tr("effect.gate_hold"));
            ch |= ImGui::SliderFloat("##ghd", &u.gate.hold_ms, 0.0f, 2000.0f, "%.0f ms");
            ctx.prop_cell(tr("effect.gate_release"));
            ch |= ImGui::SliderFloat("##grl", &u.gate.release_ms, 0.0f, 2000.0f, "%.0f ms");
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor AudioGateHandler::desc = {
    EffectType::AudioGate, "audio_gate", "effect.audio_gate", "gate 噪声门 门限 降噪 noise", TargetAudio, true
};
} // namespace

const IEffectHandler* audio_gate_effect_handler() {
    static AudioGateHandler h;
    return &h;
}

} // namespace z2z
