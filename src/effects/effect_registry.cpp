#include "effects/effect_interface.h"
#include "plugin_manager.h"

namespace z2z {

// 前向声明（各效果文件实现）
const IEffectHandler* crop_effect_handler();
const IEffectHandler* chroma_key_effect_handler();
const IEffectHandler* audio_gain_effect_handler();
const IEffectHandler* audio_gate_effect_handler();
const IEffectHandler* audio_compressor_effect_handler();
const IEffectHandler* color_correction_effect_handler();
const IEffectHandler* rounded_rect_effect_handler();
const IEffectHandler* blur_effect_handler();
const IEffectHandler* shape_mask_effect_handler();
const IEffectHandler* drop_shadow_effect_handler();

namespace {
std::vector<const IEffectHandler*>& registry() {
    static std::vector<const IEffectHandler*> r;
    return r;
}
} // namespace

void register_builtin_effects() {
    static bool done = false;
    if (done) return;
    done = true;
    registry().push_back(crop_effect_handler());
    registry().push_back(chroma_key_effect_handler());
    registry().push_back(audio_gain_effect_handler());
    registry().push_back(audio_gate_effect_handler());
    registry().push_back(audio_compressor_effect_handler());
    registry().push_back(color_correction_effect_handler());
    registry().push_back(rounded_rect_effect_handler());
    registry().push_back(blur_effect_handler());
    registry().push_back(shape_mask_effect_handler());
    registry().push_back(drop_shadow_effect_handler());
    registry().push_back(plugin_component_effect_handler());
}

const IEffectHandler* find_effect_handler(EffectType type) {
    for (auto* h : registry()) if (h->descriptor().type == type) return h;
    return nullptr;
}

const IEffectHandler* find_effect_handler_by_id(const std::string& id_str) {
    for (auto* h : registry()) if (id_str == h->descriptor().id_str) return h;
    return nullptr;
}

const std::vector<const IEffectHandler*>& all_effect_handlers() {
    return registry();
}

} // namespace z2z
