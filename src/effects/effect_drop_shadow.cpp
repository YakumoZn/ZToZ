#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"
#include <algorithm>

namespace z2z {

namespace {
struct DropShadowHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }
    bool supports_layer(const Layer& layer) const override { return layer.has_visual(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::DropShadow) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::DropShadow; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.drop_shadow = DropShadowEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["color"] = {fx.drop_shadow.color[0], fx.drop_shadow.color[1], fx.drop_shadow.color[2]};
        out["opacity"] = fx.drop_shadow.opacity;
        out["offset_x"] = fx.drop_shadow.offset_x;
        out["offset_y"] = fx.drop_shadow.offset_y;
        out["blur"] = fx.drop_shadow.blur;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        if (in.contains("color") && in["color"].is_array() && in["color"].size() >= 3)
            for (int i = 0; i < 3; ++i) fx.drop_shadow.color[i] = in["color"][i].get<float>();
        fx.drop_shadow.opacity = in.value("opacity", 0.6f);
        fx.drop_shadow.offset_x = in.value("offset_x", 8.0f);
        fx.drop_shadow.offset_y = in.value("offset_y", 8.0f);
        fx.drop_shadow.blur = in.value("blur", 16.0f);
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        (void)layer;
        vp.shadow_enabled = true;
        for (int i = 0; i < 3; ++i) vp.shadow_color[i] = fx.drop_shadow.color[i];
        vp.shadow_opacity = fx.drop_shadow.opacity;
        vp.shadow_offset_x = fx.drop_shadow.offset_x;
        vp.shadow_offset_y = fx.drop_shadow.offset_y;
        vp.shadow_blur = fx.drop_shadow.blur;
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##ds_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.ds_color"));
            ch |= ImGui::ColorEdit3("##dscol", u.drop_shadow.color);
            ctx.prop_cell(tr("effect.ds_opacity"));
            ch |= ImGui::SliderFloat("##dsop", &u.drop_shadow.opacity, 0.0f, 1.0f, "%.2f");
            ctx.prop_cell(tr("effect.ds_offset"));
            float off[2] = { u.drop_shadow.offset_x, u.drop_shadow.offset_y };
            ch |= ImGui::SliderFloat2("##dsoff", off, -100.0f, 100.0f, "%.0f px");
            u.drop_shadow.offset_x = off[0]; u.drop_shadow.offset_y = off[1];
            ctx.prop_cell(tr("effect.ds_blur"));
            ch |= ImGui::SliderFloat("##dsblur", &u.drop_shadow.blur, 0.0f, 64.0f, "%.0f px");
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor DropShadowHandler::desc = {
    EffectType::DropShadow, "drop_shadow", "effect.drop_shadow",
    "drop shadow glow 投影 阴影 外发光 立体 卡片", TargetVisual, true
};
} // namespace

const IEffectHandler* drop_shadow_effect_handler() {
    static DropShadowHandler h;
    return &h;
}

} // namespace z2z
