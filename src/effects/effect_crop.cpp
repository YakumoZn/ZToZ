#include "effects/effect_interface.h"
#include "scene.h"
#include "imgui.h"
#include "i18n.h"

namespace z2z {

namespace {
struct CropHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }

    bool supports_layer(const Layer& layer) const override {
        return !layer.is_null && !layer.is_audio;
    }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        for (auto& e : layer.effects)
            if (e.type == EffectType::Crop) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::Crop; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.crop = CropEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["left"] = fx.crop.left; out["right"] = fx.crop.right;
        out["top"] = fx.crop.top; out["bottom"] = fx.crop.bottom;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.crop.left = in.value("left", 0); fx.crop.right = in.value("right", 0);
        fx.crop.top = in.value("top", 0); fx.crop.bottom = in.value("bottom", 0);
    }

    void apply_crop(const Layer& layer, const LayerEffect& fx,
                    float& cl, float& ct, float& cr, float& cb) const override {
        int sw, sh; layer.source_size(sw, sh);
        int maxl = sw > 1 ? sw - 1 : 0;
        int L = fx.crop.left  < 0 ? 0 : (fx.crop.left  > maxl ? maxl : fx.crop.left);
        int R = fx.crop.right < 0 ? 0 : (fx.crop.right > maxl ? maxl : fx.crop.right);
        if (L + R > maxl) R = maxl - L;
        int maxt = sh > 1 ? sh - 1 : 0;
        int T = fx.crop.top    < 0 ? 0 : (fx.crop.top    > maxt ? maxt : fx.crop.top);
        int B = fx.crop.bottom < 0 ? 0 : (fx.crop.bottom > maxt ? maxt : fx.crop.bottom);
        if (T + B > maxt) B = maxt - T;
        cl = (float)L / (float)sw; ct = (float)T / (float)sh;
        cr = (float)R / (float)sw; cb = (float)B / (float)sh;
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        int sw, sh; layer.source_size(sw, sh);
        int maxl = sw > 1 ? sw - 1 : 0, maxt = sh > 1 ? sh - 1 : 0;
        LayerEffect u = fx;
        int L = u.crop.left, R = u.crop.right, T = u.crop.top, B = u.crop.bottom;
        bool ch = false;
        if (ImGui::BeginTable("##crop_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.crop_left"));
            if (ImGui::InputInt("##cl", &L, 1, 10)) { if (L < 0) L = 0; if (L > maxl) L = maxl; if (L + R > maxl) R = maxl - L; ch = true; }
            ctx.prop_cell(tr("effect.crop_right"));
            if (ImGui::InputInt("##cr", &R, 1, 10)) { if (R < 0) R = 0; if (R > maxl) R = maxl; if (L + R > maxl) L = maxl - R; ch = true; }
            ctx.prop_cell(tr("effect.crop_top"));
            if (ImGui::InputInt("##ct", &T, 1, 10)) { if (T < 0) T = 0; if (T > maxt) T = maxt; if (T + B > maxt) B = maxt - T; ch = true; }
            ctx.prop_cell(tr("effect.crop_bottom"));
            if (ImGui::InputInt("##cb", &B, 1, 10)) { if (B < 0) B = 0; if (B > maxt) B = maxt; if (T + B > maxt) T = maxt - B; ch = true; }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%s: %d x %d px", tr("effect.src_size"), sw, sh);
        if (ch) { u.crop.left = L; u.crop.right = R; u.crop.top = T; u.crop.bottom = B; ctx.commit(u); }
    }
};
const EffectDescriptor CropHandler::desc = {
    EffectType::Crop, "crop", "effect.crop", "crop 裁剪 裁切 像素", TargetVisual, true
};
} // namespace

const IEffectHandler* crop_effect_handler() {
    static CropHandler h;
    return &h;
}

} // namespace z2z
