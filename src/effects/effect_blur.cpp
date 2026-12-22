#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"
#include <algorithm>

namespace z2z {

namespace {
struct BlurHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }
    bool supports_layer(const Layer& layer) const override { return layer.has_visual(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::Blur) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::Blur; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.blur = BlurEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["strength"] = fx.blur.strength;
        out["preserve_edges"] = fx.blur.preserve_edges;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.blur.strength = in.value("strength", 20.0f);
        fx.blur.preserve_edges = in.value("preserve_edges", true);
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        (void)layer;
        vp.blur_enabled = true;
        vp.blur_strength = fx.blur.strength;
        vp.blur_preserve_edges = fx.blur.preserve_edges;
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##blur_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.blur_strength"));
            ch |= ImGui::SliderFloat("##blurs", &u.blur.strength, 0.0f, 100.0f, "%.0f");
            ctx.prop_cell(tr("effect.blur_preserve_edges"));
            ch |= ImGui::Checkbox("##blurpe", &u.blur.preserve_edges);
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor BlurHandler::desc = {
    EffectType::Blur, "blur", "effect.blur",
    "kawase blur smooth 模糊 打码 磨砂 景深 虚化", TargetVisual, true
};
} // namespace

const IEffectHandler* blur_effect_handler() {
    static BlurHandler h;
    return &h;
}

} // namespace z2z
