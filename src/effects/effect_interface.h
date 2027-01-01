#pragma once
// 效果业务接口（路线 B 第 2/3 轮 + v0.3.1 音频效果器）。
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
enum class EffectType { Crop, ChromaKey, AudioGain, AudioGate, AudioCompressor, ColorCorrection, RoundedRect, Blur, ShapeMask, DropShadow, PluginComponent };

// 5.0-B：插件组件通过 AddLayerEffect 命令入栈时使用的临时效果类型令牌。
// UI 入栈后由插件管理器在进入 UI/渲染/保存前归一化为 EffectType::PluginComponent，
// 避免改动既有 command.cpp 的 AddLayerEffect 逻辑，同时允许多个组件同层共存。
inline constexpr int kPluginComponentEffectTypeBase = 10000;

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

// 音频增益参数（dB）
struct GainEffectParams {
    float gain_db = 0.0f;       // -30 ~ +30
    bool soft_limiter = true;   // 软限幅防削波
};

// 噪声门限参数（对标 OBS）
struct GateEffectParams {
    float close_threshold_db = -32.0f;
    float open_threshold_db = -26.0f;   // 保证 open >= close
    float attack_ms = 25.0f;
    float hold_ms = 200.0f;
    float release_ms = 150.0f;
};

// 压缩器参数（对标 OBS）
struct CompressorEffectParams {
    float threshold_db = -18.0f;
    float ratio = 4.0f;         // 1 ~ 32
    float attack_ms = 6.0f;
    float release_ms = 60.0f;
    float output_gain_db = 0.0f;
};

// 色彩校正参数（对标 OBS）
struct ColorCorrectionEffectParams {
    float gamma = 1.0f;         // 0.10 ~ 3.00
    float contrast = 0.0f;      // -1.0 ~ 1.0
    float brightness = 0.0f;    // -1.0 ~ 1.0
    float saturation = 0.0f;    // -1.0 ~ 1.0
    float hue_shift = 0.0f;     // -180 ~ 180 度
};

// 圆角与描边参数
struct RoundedRectEffectParams {
    float radius_px = 24.0f;        // 0 ~ 512
    float feather_px = 1.0f;        // 0 ~ 64
    float border_width_px = 0.0f;   // 0 ~ 64，0 关闭描边
    float border_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

// Kawase 平滑模糊参数（多趟乒乓）
struct BlurEffectParams {
    float strength = 20.0f;         // 0 ~ 100（0 = 直通零开销）
    bool  preserve_edges = true;    // 采样 UV 严格 clamp，防边缘渗黑
};

// 形状遮罩与软边羽化参数（单趟 SDF）
struct ShapeMaskEffectParams {
    int   shape = 1;                // 0=矩形 1=椭圆/圆形 2=圆角矩形 3=菱形
    float feather = 0.05f;          // 0 ~ 0.5
    float corner_radius = 0.15f;    // 0 ~ 0.5（仅圆角矩形）
    float scale_x = 1.0f, scale_y = 1.0f;   // 0.05 ~ 1.5
    float offset_x = 0.0f, offset_y = 0.0f; // -0.5 ~ 0.5
    bool  invert = false;           // 反选遮罩
};

// 投影与外发光参数（偏移非零=投影，偏移为零=外发光；需对称边缘留白防截断）
struct DropShadowEffectParams {
    float color[3] = {0.0f, 0.0f, 0.0f};
    float opacity = 0.6f;           // 0 ~ 1
    float offset_x = 8.0f, offset_y = 8.0f;   // 像素，-100 ~ 100
    float blur = 16.0f;             // 柔化扩散半径，0 ~ 64 px
};

// 单个效果实例
struct LayerEffect {
    uint64_t instance_id = 0;
    EffectType type = EffectType::Crop;
    bool enabled = true;
    CropEffectParams crop;
    ChromaKeyEffectParams chroma_key;
    GainEffectParams gain;
    GateEffectParams gate;
    CompressorEffectParams compressor;
    ColorCorrectionEffectParams color_correction;
    RoundedRectEffectParams rounded_rect;
    BlurEffectParams blur;
    ShapeMaskEffectParams shape_mask;
    DropShadowEffectParams drop_shadow;
    // 插件组件（5.0-B）：plugin_id/component_id 与 params 均持久化到 .z2z。
    // plugin_missing 为运行时标志，不写入工程文件；缺插件时 params 原样保留。
    std::string plugin_id;
    std::string component_id;
    nlohmann::json plugin_params = nlohmann::json::object();
    bool plugin_missing = false;
};

// 音频 DSP 内部运行状态（按 instance_id 存放在音频引擎侧；音频线程独占，严禁在 LayerEffect 上修改）
struct AudioEffectDspState {
    bool  gate_open = false;
    int   gate_hold_frames = 0;
    float gate_env_db = -80.0f;    // 噪声门增益包络（起始关闭）
    float comp_env_db = 0.0f;      // 压缩器增益衰减包络（起始无衰减）
    float limiter_env = 0.0f;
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

    // 音频 DSP：对交错立体声 float 原地处理（禁止 heap 分配 / 锁 / ImGui；state 由音频引擎按 instance_id 提供）
    virtual void process_audio(const LayerEffect& fx, float* interleaved_stereo,
                               int frame_count, int sample_rate, AudioEffectDspState& state) const {}

    virtual void draw_ui(EffectUiContext& ctx, const Layer& layer, const LayerEffect& fx) const = 0;
};

// ---- 显式注册表（严禁跨编译单元静态全局自动注册）----
void register_builtin_effects();                          // main.cpp 初始化阶段显式调用一次（幂等）
const IEffectHandler* find_effect_handler(EffectType type);
const IEffectHandler* find_effect_handler_by_id(const std::string& id_str);
const std::vector<const IEffectHandler*>& all_effect_handlers();

} // namespace z2z
