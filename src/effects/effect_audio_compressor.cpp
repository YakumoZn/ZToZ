#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "imgui.h"
#include "i18n.h"
#include <cmath>
#include <algorithm>

namespace z2z {

namespace {
struct AudioCompressorHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }

    bool supports_layer(const Layer& layer) const override { return layer.has_audio(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::AudioCompressor) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::AudioCompressor; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.compressor = CompressorEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["threshold_db"] = fx.compressor.threshold_db;
        out["ratio"] = fx.compressor.ratio;
        out["attack_ms"] = fx.compressor.attack_ms;
        out["release_ms"] = fx.compressor.release_ms;
        out["output_gain_db"] = fx.compressor.output_gain_db;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.compressor.threshold_db = in.value("threshold_db", -18.0f);
        fx.compressor.ratio = in.value("ratio", 4.0f);
        fx.compressor.attack_ms = in.value("attack_ms", 6.0f);
        fx.compressor.release_ms = in.value("release_ms", 60.0f);
        fx.compressor.output_gain_db = in.value("output_gain_db", 0.0f);
    }

    void process_audio(const LayerEffect& fx, float* s, int frames, int sr, AudioEffectDspState& st) const override {
        if (!s || frames <= 0 || sr <= 0) return;
        const CompressorEffectParams& p = fx.compressor;
        auto finite_or = [](float v, float def) { return std::isfinite(v) ? v : def; };
        const float threshold_db = std::clamp(finite_or(p.threshold_db, -18.0f), -60.0f, 0.0f);
        const float ratio = std::clamp(finite_or(p.ratio, 4.0f), 1.0f, 32.0f);
        const float attack_ms = std::clamp(finite_or(p.attack_ms, 6.0f), 0.0f, 200.0f);
        const float release_ms = std::clamp(finite_or(p.release_ms, 60.0f), 0.0f, 2000.0f);
        const float output_db = std::clamp(finite_or(p.output_gain_db, 0.0f), -30.0f, 30.0f);
        auto env_coef = [sr](float ms) -> float {
            if (ms <= 0.0f) return 0.0f;   // 0ms = 立即响应，避免 1/0
            return std::exp(-1.0f / (0.001f * ms * (float)sr));
        };
        const float attack_coef = env_coef(attack_ms);
        const float release_coef = env_coef(release_ms);
        const float out_gain = std::pow(10.0f, output_db / 20.0f);
        if (!std::isfinite(st.comp_env_db)) st.comp_env_db = 0.0f;
        for (int i = 0; i < frames; ++i) {
            float& l = s[i * 2];
            float& r = s[i * 2 + 1];
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            float peak = std::max(std::fabs(l), std::fabs(r));
            float db = 20.0f * std::log10(peak + 1e-9f);
            float over = db - threshold_db;
            float target_db = (over <= 0.0f) ? 0.0f : over * (1.0f / ratio - 1.0f);
            if (!std::isfinite(target_db)) target_db = 0.0f;
            float coef = (target_db < st.comp_env_db) ? attack_coef : release_coef;
            st.comp_env_db = target_db + (st.comp_env_db - target_db) * coef;
            if (!std::isfinite(st.comp_env_db)) st.comp_env_db = target_db;
            float gr = std::pow(10.0f, st.comp_env_db / 20.0f);
            l = l * gr * out_gain;
            r = r * gr * out_gain;
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
        }
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##comp_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.comp_threshold"));
            ch |= ImGui::SliderFloat("##cth", &u.compressor.threshold_db, -60.0f, 0.0f, "%.1f dB");
            ctx.prop_cell(tr("effect.comp_ratio"));
            ch |= ImGui::SliderFloat("##crt", &u.compressor.ratio, 1.0f, 32.0f, "%.1f : 1");
            ctx.prop_cell(tr("effect.comp_attack"));
            ch |= ImGui::SliderFloat("##cat", &u.compressor.attack_ms, 0.0f, 200.0f, "%.0f ms");
            ctx.prop_cell(tr("effect.comp_release"));
            ch |= ImGui::SliderFloat("##crl", &u.compressor.release_ms, 0.0f, 2000.0f, "%.0f ms");
            ctx.prop_cell(tr("effect.comp_output_gain"));
            ch |= ImGui::SliderFloat("##cog", &u.compressor.output_gain_db, -30.0f, 30.0f, "%.1f dB");
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor AudioCompressorHandler::desc = {
    EffectType::AudioCompressor, "audio_compressor", "effect.audio_compressor", "compressor 压缩 压缩器 动态 comp", TargetAudio, true
};
} // namespace

const IEffectHandler* audio_compressor_effect_handler() {
    static AudioCompressorHandler h;
    return &h;
}

} // namespace z2z
