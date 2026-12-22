#define NOMINMAX
#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"
#include <algorithm>

namespace z2z {

namespace {
struct ShapeMaskHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }
    bool supports_layer(const Layer& layer) const override { return layer.has_visual(); }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        (void)layer;
        for (auto& e : layer.effects)
            if (e.type == EffectType::ShapeMask) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::ShapeMask; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.shape_mask = ShapeMaskEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["shape"] = fx.shape_mask.shape;
        out["feather"] = fx.shape_mask.feather;
        out["corner_radius"] = fx.shape_mask.corner_radius;
        out["scale_x"] = fx.shape_mask.scale_x;
        out["scale_y"] = fx.shape_mask.scale_y;
        out["offset_x"] = fx.shape_mask.offset_x;
        out["offset_y"] = fx.shape_mask.offset_y;
        out["invert"] = fx.shape_mask.invert;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.shape_mask.shape = in.value("shape", 1);
        fx.shape_mask.feather = in.value("feather", 0.05f);
        fx.shape_mask.corner_radius = in.value("corner_radius", 0.15f);
        fx.shape_mask.scale_x = in.value("scale_x", 1.0f);
        fx.shape_mask.scale_y = in.value("scale_y", 1.0f);
        fx.shape_mask.offset_x = in.value("offset_x", 0.0f);
        fx.shape_mask.offset_y = in.value("offset_y", 0.0f);
        fx.shape_mask.invert = in.value("invert", false);
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        vp.mask_enabled = true;
        vp.mask_shape = fx.shape_mask.shape;
        vp.mask_feather = fx.shape_mask.feather;
        vp.mask_corner_radius = fx.shape_mask.corner_radius;
        vp.mask_scale_x = fx.shape_mask.scale_x;
        vp.mask_scale_y = fx.shape_mask.scale_y;
        vp.mask_offset_x = fx.shape_mask.offset_x;
        vp.mask_offset_y = fx.shape_mask.offset_y;
        vp.mask_invert = fx.shape_mask.invert;
        int sw, sh; layer.source_size(sw, sh);
        float cl, cr, ct, cb; layer.crop_normalized(cl, cr, ct, cb);
        vp.rect_size[0] = (float)sw * (1.0f - cl - cr);
        vp.rect_size[1] = (float)sh * (1.0f - ct - cb);
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        bool ch = false;
        if (ImGui::BeginTable("##sm_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.mask_shape"));
            const char* shapes[] = { tr("effect.mask_shape_rect"), tr("effect.mask_shape_ellipse"),
                                     tr("effect.mask_shape_rounded"), tr("effect.mask_shape_diamond") };
            ch |= ImGui::Combo("##smshape", &u.shape_mask.shape, shapes, 4);
            ctx.prop_cell(tr("effect.mask_feather"));
            ch |= ImGui::SliderFloat("##smfeather", &u.shape_mask.feather, 0.0f, 0.5f, "%.3f");
            if (u.shape_mask.shape == 2) {
                ctx.prop_cell(tr("effect.mask_corner_radius"));
                ch |= ImGui::SliderFloat("##smcorner", &u.shape_mask.corner_radius, 0.0f, 0.5f, "%.3f");
            }
            ctx.prop_cell(tr("effect.mask_scale"));
            float sc[2] = { u.shape_mask.scale_x, u.shape_mask.scale_y };
            ch |= ImGui::SliderFloat2("##smscale", sc, 0.05f, 1.5f, "%.2f");
            u.shape_mask.scale_x = sc[0]; u.shape_mask.scale_y = sc[1];
            ctx.prop_cell(tr("effect.mask_offset"));
            float off[2] = { u.shape_mask.offset_x, u.shape_mask.offset_y };
            ch |= ImGui::SliderFloat2("##smoffset", off, -0.5f, 0.5f, "%.2f");
            u.shape_mask.offset_x = off[0]; u.shape_mask.offset_y = off[1];
            ctx.prop_cell(tr("effect.mask_invert"));
            ch |= ImGui::Checkbox("##sminvert", &u.shape_mask.invert);
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor ShapeMaskHandler::desc = {
    EffectType::ShapeMask, "shape_mask", "effect.shape_mask",
    "shape mask sdf 遮罩 圆形 椭圆 圆角 菱形 羽化 头像", TargetVisual, true
};
} // namespace

const IEffectHandler* shape_mask_effect_handler() {
    static ShapeMaskHandler h;
    return &h;
}

} // namespace z2z
