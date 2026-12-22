#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"

namespace z2z {

namespace {
struct ColorCorrectionHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }
    bool supports_layer(const Layer& layer) const override { return layer.has_visual(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::ColorCorrection) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::ColorCorrection; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.color_correction = ColorCorrectionEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["gamma"] = fx.color_correction.gamma;
        out["contrast"] = fx.color_correction.contrast;
        out["brightness"] = fx.color_correction.brightness;
        out["saturation"] = fx.color_correction.saturation;
        out["hue_shift"] = fx.color_correction.hue_shift;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.color_correction.gamma = in.value("gamma", 1.0f);
        fx.color_correction.contrast = in.value("contrast", 0.0f);
        fx.color_correction.brightness = in.value("brightness", 0.0f);
        fx.color_correction.saturation = in.value("saturation", 0.0f);
        fx.color_correction.hue_shift = in.value("hue_shift", 0.0f);
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        (void)layer;
        vp.color_enabled = true;
        vp.gamma = fx.color_correction.gamma;
        vp.contrast = fx.color_correction.contrast;
        vp.brightness = fx.color_correction.brightness;
        vp.saturation = fx.color_correction.saturation;
        vp.hue_shift = fx.color_correction.hue_shift;
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##colorcc_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.cc_gamma"));
            ch |= ImGui::SliderFloat("##ccg", &u.color_correction.gamma, 0.10f, 3.00f, "%.2f");
            ctx.prop_cell(tr("effect.cc_contrast"));
            ch |= ImGui::SliderFloat("##ccc", &u.color_correction.contrast, -1.0f, 1.0f, "%.2f");
            ctx.prop_cell(tr("effect.cc_brightness"));
            ch |= ImGui::SliderFloat("##ccb", &u.color_correction.brightness, -1.0f, 1.0f, "%.2f");
            ctx.prop_cell(tr("effect.cc_saturation"));
            ch |= ImGui::SliderFloat("##ccs", &u.color_correction.saturation, -1.0f, 1.0f, "%.2f");
            ctx.prop_cell(tr("effect.cc_hue"));
            ch |= ImGui::SliderFloat("##cch", &u.color_correction.hue_shift, -180.0f, 180.0f, "%.0f");
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor ColorCorrectionHandler::desc = {
    EffectType::ColorCorrection, "color_correction", "effect.color_correction",
    "color correction 色彩 调色 亮度 对比度 饱和度 色相 伽马", TargetVisual, true
};
} // namespace

const IEffectHandler* color_correction_effect_handler() {
    static ColorCorrectionHandler h;
    return &h;
}

} // namespace z2z
