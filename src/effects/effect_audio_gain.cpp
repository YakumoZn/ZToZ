#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "imgui.h"
#include "i18n.h"
#include <cmath>
#include <algorithm>

namespace z2z {

namespace {
struct AudioGainHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }

    bool supports_layer(const Layer& layer) const override { return layer.has_audio(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::AudioGain) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::AudioGain; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.gain = GainEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["gain_db"] = fx.gain.gain_db; out["soft_limiter"] = fx.gain.soft_limiter;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.gain.gain_db = in.value("gain_db", 0.0f);
        fx.gain.soft_limiter = in.value("soft_limiter", true);
    }

    void process_audio(const LayerEffect& fx, float* s, int frames, int sr, AudioEffectDspState& st) const override {
        (void)sr; (void)st;
        if (!s || frames <= 0) return;
        float db = std::isfinite(fx.gain.gain_db) ? fx.gain.gain_db : 0.0f;
        db = std::clamp(db, -30.0f, 30.0f);
        const float g = std::pow(10.0f, db / 20.0f);
        const bool limiter = fx.gain.soft_limiter;
        for (int i = 0; i < frames * 2; ++i) {
            float v = s[i] * g;
            if (!std::isfinite(v)) v = 0.0f;   // 输入/增益异常不得把 NaN/Inf 扩散到整条总线
            if (limiter) v = std::tanh(v);     // 软限幅到 ±1
            s[i] = v;
        }
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##gain_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.gain_db"));
            ch |= ImGui::SliderFloat("##gdb", &u.gain.gain_db, -30.0f, 30.0f, "%.1f dB");
            ctx.prop_cell(tr("effect.soft_limiter"));
            ch |= ImGui::Checkbox("##lim", &u.gain.soft_limiter);
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor AudioGainHandler::desc = {
    EffectType::AudioGain, "audio_gain", "effect.audio_gain", "gain 增益 音量 放大 gain", TargetAudio, true
};
} // namespace

const IEffectHandler* audio_gain_effect_handler() {
    static AudioGainHandler h;
    return &h;
}

} // namespace z2z
