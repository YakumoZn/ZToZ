#include "effects/effect_interface.h"
#include "scene.h"
#include "effect.h"
#include "imgui.h"
#include "i18n.h"

namespace z2z {

namespace {
struct ChromaKeyHandler : IEffectHandler {
    static const EffectDescriptor desc;
    const EffectDescriptor& descriptor() const override { return desc; }

    bool supports_layer(const Layer& layer) const override {
        return !layer.is_null && !layer.is_audio;
    }
    bool can_attach(const Layer& layer, std::string* out_reason_key) const override {
        for (auto& e : layer.effects)
            if (e.type == EffectType::ChromaKey) { if (out_reason_key) *out_reason_key = "effect.added"; return false; }
        return true;
    }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx; fx.instance_id = id; fx.type = EffectType::ChromaKey; fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override { fx.chroma_key = ChromaKeyEffectParams{}; }

    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["key_color"] = {fx.chroma_key.key_color[0], fx.chroma_key.key_color[1], fx.chroma_key.key_color[2]};
        out["similarity"] = fx.chroma_key.similarity;
        out["smoothness"] = fx.chroma_key.smoothness;
        out["spill"] = fx.chroma_key.spill;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        if (in.contains("key_color") && in["key_color"].is_array() && in["key_color"].size() >= 3)
            for (int i = 0; i < 3; ++i) fx.chroma_key.key_color[i] = in["key_color"][i].get<float>();
        fx.chroma_key.similarity = in.value("similarity", 0.40f);
        fx.chroma_key.smoothness = in.value("smoothness", 0.08f);
        fx.chroma_key.spill = in.value("spill", 0.10f);
    }

    void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const override {
        (void)layer;
        vp.chroma_enabled = true;
        for (int i = 0; i < 3; ++i) vp.key_color[i] = fx.chroma_key.key_color[i];
        vp.similarity = fx.chroma_key.similarity;
        vp.smoothness = fx.chroma_key.smoothness;
        vp.spill = fx.chroma_key.spill;
    }

    void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const override {
        (void)layer;
        LayerEffect u = fx;
        ChromaKeyEffectParams& ck = u.chroma_key;
        bool ch = false;

        // 预设 + 吸管按钮行
        if (ImGui::SmallButton(tr("effect.chroma_green"))) { ck.key_color[0] = 0.0f; ck.key_color[1] = 1.0f; ck.key_color[2] = 0.0f; ch = true; }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("effect.chroma_blue"))) { ck.key_color[0] = 0.0f; ck.key_color[1] = 0.0f; ck.key_color[2] = 1.0f; ch = true; }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("effect.chroma_magenta"))) { ck.key_color[0] = 1.0f; ck.key_color[1] = 0.0f; ck.key_color[2] = 1.0f; ch = true; }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("effect.eyedropper"))) ctx.start_eyedropper(u);

        if (ImGui::BeginTable("##chroma_tbl", 2, ImGuiTableFlags_SizingStretchProp)) {
            ctx.prop_cell(tr("effect.chroma_color"));
            float col[3] = {ck.key_color[0], ck.key_color[1], ck.key_color[2]};
            if (ImGui::ColorEdit3("##keyc", col)) {
                ck.key_color[0] = col[0]; ck.key_color[1] = col[1]; ck.key_color[2] = col[2]; ch = true;
            }
            ctx.prop_cell(tr("effect.chroma_similarity"));
            ch |= ImGui::SliderFloat("##sim", &ck.similarity, 0.001f, 1.0f, "%.3f");
            ctx.prop_cell(tr("effect.chroma_smoothness"));
            ch |= ImGui::SliderFloat("##smo", &ck.smoothness, 0.001f, 1.0f, "%.3f");
            ctx.prop_cell(tr("effect.chroma_spill"));
            ch |= ImGui::SliderFloat("##spl", &ck.spill, 0.001f, 1.0f, "%.3f");
            ImGui::EndTable();
        }
        if (ch) ctx.commit(u);
    }
};
const EffectDescriptor ChromaKeyHandler::desc = {
    EffectType::ChromaKey, "chroma_key", "effect.chroma_key", "chroma key 色度 抠像 抠图 绿幕", TargetVisual, true
};
} // namespace

const IEffectHandler* chroma_key_effect_handler() {
    static ChromaKeyHandler h;
    return &h;
}

} // namespace z2z
