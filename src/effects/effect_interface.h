#pragma once
// 效果业务接口（路线 B 第 2/3 轮：Effect Handler Interface）。
// 效果数据结构 + IEffectHandler 抽象 + 显式注册表接口。主干代码禁止 switch(EffectType)。
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include <nlohmann/json.hpp>

namespace z2z {

struct Layer;         // 前置声明（scene.h）
struct VisualParams;  // 前置声明（effect.h）

// ---- 效果数据结构 ----
enum class EffectType { Crop, ChromaKey };

enum EffectTargetFlags : uint32_t {
    TargetVisual = 1u << 0,
    TargetAudio  = 1u << 1,
    TargetAll    = TargetVisual | TargetAudio,
};

// 像素裁剪参数（px，>= 0）
struct CropEffectParams {
    int left = 0, right = 0, top = 0, bottom = 0;
};

// 色度键抠像参数
struct ChromaKeyEffectParams {
    float key_color[3] = {0.0f, 1.0f, 0.0f};
    float similarity = 0.40f;
    float smoothness = 0.08f;
    float spill = 0.10f;
};

// 单个效果实例
struct LayerEffect {
    uint64_t instance_id = 0;
    EffectType type = EffectType::Crop;
    bool enabled = true;
    CropEffectParams crop;
    ChromaKeyEffectParams chroma_key;
};

// 效果描述符
struct EffectDescriptor {
    EffectType type;
    const char* id_str;
    const char* name_key;
    const char* search_keywords;
    uint32_t target_flags;
    bool unique_per_layer;
};

// 效果 UI 回调上下文（避免效果文件耦合 ui_properties.cpp 内部细节）
struct EffectUiContext {
    std::function<void(const char* label)> prop_cell;      // 左标签列 + 进入右控件列
    std::function<void(const LayerEffect& fx)> commit;     // 提交效果参数更新（UpdateLayerEffect）
    std::function<void(const LayerEffect& fx)> start_eyedropper;  // 启动吸管取色
};

// 单个效果的全权业务接口
struct IEffectHandler {
    virtual ~IEffectHandler() = default;
    virtual const EffectDescriptor& descriptor() const = 0;

    // 两级准入（业务归效果自身）
    virtual bool supports_layer(const Layer& layer) const = 0;                    // 是否适用于此图层类型
    virtual bool can_attach(const Layer& layer, std::string* out_reason_key = nullptr) const = 0;  // 当前能否添加

    virtual LayerEffect make_default(uint64_t instance_id) const = 0;
    virtual void reset_params(LayerEffect& fx) const = 0;

    virtual void serialize_params(const LayerEffect& fx, nlohmann::json& out) const = 0;
    virtual void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const = 0;

    virtual void apply_visual(const Layer& layer, const LayerEffect& fx, VisualParams& vp) const {}
    // 像素裁剪 → 归一化（参数序：cl, ct, cr, cb = 左, 上, 右, 下；保底 >=1px）
    virtual void apply_crop(const Layer& layer, const LayerEffect& fx,
                            float& cl, float& ct, float& cr, float& cb) const {}

    virtual void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const = 0;
};

// ---- 显式注册表（严禁跨编译单元静态全局自动注册）----
void register_builtin_effects();                          // main.cpp 初始化阶段显式调用一次（幂等）
const IEffectHandler* find_effect_handler(EffectType type);
const IEffectHandler* find_effect_handler_by_id(const std::string& id_str);
const std::vector<const IEffectHandler*>& all_effect_handlers();

} // namespace z2z
