#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"
#include <algorithm>

namespace z2z {

namespace {
struct RoundedRectHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }
    bool supports_layer(const Layer& layer) const override { return layer.has_visual(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::RoundedRect) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::RoundedRect; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.rounded_rect = RoundedRectEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["radius_px"] = fx.rounded_rect.radius_px;
        out["feather_px"] = fx.rounded_rect.feather_px;
        out["border_width_px"] = fx.rounded_rect.border_width_px;
        out["border_color"] = {fx.rounded_rect.border_color[0], fx.rounded_rect.border_color[1],
                               fx.rounded_rect.border_color[2], fx.rounded_rect.border_color[3]};
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.rounded_rect.radius_px = in.value("radius_px", 24.0f);
        fx.rounded_rect.feather_px = in.value("feather_px", 1.0f);
        fx.rounded_rect.border_width_px = in.value("border_width_px", 0.0f);
        if (in.contains("border_color") && in["border_color"].is_array() && in["border_color"].size() >= 4)
            for (int i = 0; i < 4; ++i) fx.rounded_rect.border_color[i] = in["border_color"][i].get<float>();
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        vp.rounded_enabled = true;
        vp.radius_px = fx.rounded_rect.radius_px;
        vp.feather_px = fx.rounded_rect.feather_px;
        vp.border_width_px = fx.rounded_rect.border_width_px;
        for (int i = 0; i < 4; ++i) vp.border_color[i] = fx.rounded_rect.border_color[i];
        int sw, sh; layer.source_size(sw, sh);
        float cl, cr, ct, cb; layer.crop_normalized(cl, cr, ct, cb);
        vp.rect_size[0] = (float)sw * (1.0f - cl - cr);
        vp.rect_size[1] = (float)sh * (1.0f - ct - cb);
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##rr_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.rr_radius"));
            ch |= ImGui::SliderFloat("##rrr", &u.rounded_rect.radius_px, 0.0f, 512.0f, "%.0f px");
            ctx.prop_cell(tr("effect.rr_feather"));
            ch |= ImGui::SliderFloat("##rrf", &u.rounded_rect.feather_px, 0.0f, 64.0f, "%.1f px");
            ctx.prop_cell(tr("effect.rr_border_width"));
            ch |= ImGui::SliderFloat("##rrb", &u.rounded_rect.border_width_px, 0.0f, 64.0f, "%.1f px");
            ctx.prop_cell(tr("effect.rr_border_color"));
            ch |= ImGui::ColorEdit4("##rrc", u.rounded_rect.border_color);
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor RoundedRectHandler::desc = {
    EffectType::RoundedRect, "rounded_rect", "effect.rounded_rect",
    "rounded corner border mask 圆角 蒙版 描边 边框 羽化", TargetVisual, true
};
} // namespace

const IEffectHandler* rounded_rect_effect_handler() {
    static RoundedRectHandler h;
    return &h;
}

} // namespace z2z
