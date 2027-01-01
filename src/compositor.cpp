#define NOMINMAX
#include "compositor.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include "window_capture.h"
#include "game_capture.h"
#include "mouse_highlight.h"
#include "capture.h"
#include "texture.h"
#include "diagnostics.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <unordered_map>
#pragma comment(lib, "d3dcompiler.lib")

namespace z2z {

using namespace DirectX;

namespace {
std::atomic<bool> g_chroma_bypass_active{false};
std::atomic<LayerId> g_chroma_bypass_layer{0};
std::atomic<uint64_t> g_chroma_bypass_effect{0};
std::atomic<uint64_t> g_chroma_bypass_until{0};
}

void compositor_set_chroma_bypass(LayerId layer, uint64_t effect_instance) {
    g_chroma_bypass_layer.store(layer, std::memory_order_relaxed);
    g_chroma_bypass_effect.store(effect_instance, std::memory_order_relaxed);
    // UI 每帧刷新；若面板全部隐藏导致处理链中断，500ms 后自动失效，避免抠像被永久旁路。
    g_chroma_bypass_until.store(GetTickCount64() + 500, std::memory_order_relaxed);
    g_chroma_bypass_active.store(true, std::memory_order_release);
}

void compositor_clear_chroma_bypass() {
    g_chroma_bypass_active.store(false, std::memory_order_release);
}

// 2D 四边形：y-down，uv 左上原点
static const Vertex kQuad2D[4] = {
    {-0.5f, -0.5f, 0, 0, 0},
    { 0.5f, -0.5f, 0, 1, 0},
    {-0.5f,  0.5f, 0, 0, 1},
    { 0.5f,  0.5f, 0, 1, 1},
};
// 3D 四边形：y-up
static const Vertex kQuad3D[4] = {
    {-0.5f, -0.5f, 0, 0, 1},
    { 0.5f, -0.5f, 0, 1, 1},
    {-0.5f,  0.5f, 0, 0, 0},
    { 0.5f,  0.5f, 0, 1, 0},
};
static const uint16_t kIndices[6] = {0, 1, 2, 2, 1, 3};

// 运行时变换只落在临时 Layer 上，原图层/工程字段保持不动。
static void apply_runtime_transform(const Z2zLayerRuntimeTransform& rt, const Layer& base,
                                    Layer& out) {
    out.id = base.id;
    out.parent_id = base.parent_id;
    out.is_3d = base.is_3d;
    out.anchor_to_world = base.anchor_to_world;
    out.anchor_point = base.anchor_point;
    out.x = rt.pos_2d[0];
    out.y = rt.pos_2d[1];
    out.w = rt.size_2d[0];
    out.h = rt.size_2d[1];
    out.rot_deg = rt.rot_2d_deg;
    out.position = XMFLOAT3{rt.pos_3d[0], rt.pos_3d[1], rt.pos_3d[2]};
    out.rotation_deg = XMFLOAT3{rt.rot_3d_deg[0], rt.rot_3d_deg[1], rt.rot_3d_deg[2]};
    out.scale = XMFLOAT3{rt.scale_3d[0], rt.scale_3d[1], rt.scale_3d[2]};
    out.opacity = rt.opacity;
    out.visible = rt.visible != 0;
}

static ID3D11Buffer* make_buffer(ID3D11Device* dev, const void* data, UINT bytes, UINT bind) {
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = bytes;
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = data;
    ID3D11Buffer* buf = nullptr;
    dev->CreateBuffer(&bd, &init, &buf);
    return buf;
}

// 从图层构建单 Pass 视觉滤镜参数（裁剪/色度键从效果栈换算，归一化含 >=1px 保护）
static VisualParams make_visual_params(const std::shared_ptr<Layer>& l, bool y_flip,
                                       float opacity_override = -1.0f) {
    VisualParams p;
    auto fc = [](float v, float lo, float hi, float def) {
        if (!std::isfinite(v)) return def;
        return v < lo ? lo : (v > hi ? hi : v);
    };
    p.opacity = fc(opacity_override >= 0.0f ? opacity_override : l->opacity, 0.0f, 1.0f, 1.0f);
    float cl, cr, ct, cb; l->crop_normalized(cl, cr, ct, cb);
    p.crop_left = cl; p.crop_right = cr; p.crop_top = ct; p.crop_bottom = cb;
    const bool is_dxgi_desktop = l->source && dynamic_cast<DxgiCaptureSource*>(l->source.get()) != nullptr;
    bool is_game_dxgi = false;
    if (l->is_game && l->source) {
        if (auto* gs = dynamic_cast<GameCaptureSource*>(l->source.get()))
            is_game_dxgi = gs->status().find("DXGI") != std::string::npos;
    }
    p.force_opaque = (l->is_window && !l->window_props.allow_transparency) ||
                     (l->is_game && !l->game_props.allow_transparency) ||
                     is_dxgi_desktop || is_game_dxgi;
    // 源 Alpha 格式：image/text/solid/browser/media/comp 均已预乘；window/game/DXGI 桌面为直通。
    // DXGI Desktop Duplication 的 BGRA alpha 可能为 0/未定义，必须强制不透明，否则模糊/后处理会整层透明。
    p.source_premultiplied = l->source ? l->source->source_premultiplied() : true;
    if (l->is_window || l->is_game || is_dxgi_desktop) p.source_premultiplied = false;
    const bool chroma_bypass = g_chroma_bypass_active.load(std::memory_order_acquire) &&
                               GetTickCount64() <= g_chroma_bypass_until.load(std::memory_order_relaxed) &&
                               g_chroma_bypass_layer.load(std::memory_order_relaxed) == l->id;
    const uint64_t bypass_effect = g_chroma_bypass_effect.load(std::memory_order_relaxed);
    // 遍历效果栈，委托各 handler 写入视觉参数（apply_visual）
    for (auto& fx : l->effects) {
        if (!fx.enabled) continue;
        // 吸管取色期间跳过目标抠像，让未抠像的原始画面留在预览中；确认/取消后立即恢复。
        if (chroma_bypass && fx.type == EffectType::ChromaKey && fx.instance_id == bypass_effect) continue;
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (h) h->apply_visual(*l, fx, p);
    }
    // 规则参数统一钳位/有限化：防止坏工程、极端滑块或 NaN/Inf 进入 HLSL 常量缓冲。
    p.crop_left   = fc(p.crop_left,   0.0f, 1.0f, 0.0f);
    p.crop_right  = fc(p.crop_right,  0.0f, 1.0f, 0.0f);
    p.crop_top    = fc(p.crop_top,    0.0f, 1.0f, 0.0f);
    p.crop_bottom = fc(p.crop_bottom, 0.0f, 1.0f, 0.0f);
    if (p.crop_left + p.crop_right >= 0.999f) { p.crop_left = 0.0f; p.crop_right = 0.0f; }
    if (p.crop_top + p.crop_bottom >= 0.999f) { p.crop_top = 0.0f; p.crop_bottom = 0.0f; }

    for (int i = 0; i < 3; ++i) p.key_color[i] = fc(p.key_color[i], 0.0f, 1.0f, 0.0f);
    p.similarity = fc(p.similarity, 0.0f, 1.0f, 0.40f);
    p.smoothness = fc(p.smoothness, 0.0f, 1.0f, 0.08f);
    p.spill      = fc(p.spill,      0.0f, 1.0f, 0.10f);

    p.gamma       = fc(p.gamma,       0.10f, 3.0f, 1.0f);
    p.contrast    = fc(p.contrast,   -1.0f,  1.0f, 0.0f);
    p.brightness  = fc(p.brightness, -1.0f,  1.0f, 0.0f);
    p.saturation  = fc(p.saturation, -1.0f,  1.0f, 0.0f);
    p.hue_shift   = fc(p.hue_shift, -180.0f, 180.0f, 0.0f);

    p.radius_px       = fc(p.radius_px,       0.0f, 512.0f, 24.0f);
    p.feather_px      = fc(p.feather_px,      0.0f,  64.0f, 1.0f);
    p.border_width_px = fc(p.border_width_px, 0.0f,  64.0f, 0.0f);
    for (int i = 0; i < 4; ++i) p.border_color[i] = fc(p.border_color[i], 0.0f, 1.0f, 1.0f);

    p.mask_shape = p.mask_shape < 0 ? 0 : (p.mask_shape > 3 ? 3 : p.mask_shape);
    p.mask_feather       = fc(p.mask_feather,       0.0f, 0.5f, 0.05f);
    p.mask_corner_radius = fc(p.mask_corner_radius, 0.0f, 0.5f, 0.15f);
    p.mask_scale_x       = fc(p.mask_scale_x,       0.01f, 4.0f, 1.0f);   // 防 0 缩放导致 SDF 除零
    p.mask_scale_y       = fc(p.mask_scale_y,       0.01f, 4.0f, 1.0f);
    p.mask_offset_x      = fc(p.mask_offset_x,     -1.0f, 1.0f, 0.0f);
    p.mask_offset_y      = fc(p.mask_offset_y,     -1.0f, 1.0f, 0.0f);

    p.rect_size[0] = fc(p.rect_size[0], 0.0f, 32768.0f, 1.0f);
    p.rect_size[1] = fc(p.rect_size[1], 0.0f, 32768.0f, 1.0f);

    p.blur_strength = fc(p.blur_strength, 0.0f, 100.0f, 20.0f);
    if (p.blur_enabled && p.blur_strength <= 0.0f) p.blur_enabled = false;   // 0 = 零开销直通

    p.shadow_opacity  = fc(p.shadow_opacity, 0.0f, 1.0f, 0.6f);
    p.shadow_offset_x = fc(p.shadow_offset_x, -100.0f, 100.0f, 8.0f);
    p.shadow_offset_y = fc(p.shadow_offset_y, -100.0f, 100.0f, 8.0f);
    p.shadow_blur     = fc(p.shadow_blur, 0.0f, 64.0f, 16.0f);
    for (int i = 0; i < 3; ++i) p.shadow_color[i] = fc(p.shadow_color[i], 0.0f, 1.0f, 0.0f);

    p.y_flip = y_flip;
    return p;
}

// ---- 后处理着色器（Kawase 模糊 / 投影生成与合成 / 直通合成），预乘 Alpha 全流程 ----
static const char* kPostHLSL = R"(
cbuffer PostCB : register(b0) {
    row_major float4x4 ViewProj;
    row_major float4x4 World;
    float4 C0;   // texel.xy, kawase_offset, sigma
    float4 C1;   // shadow rgb, shadow_opacity
    float4 C2;   // shadow_offset_px.xy, step_px, 0
    float4 C3;   // uv_max.xy, 0, 0
    float4 C4;   // 插件 PS：time_sec, tex_w, tex_h, 0
}
Texture2D    tex0 : register(t0);
Texture2D    tex1 : register(t1);
SamplerState samp : register(s0);

struct VSIn  { float3 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

VSOut VSFull(VSIn v) {
    VSOut o;
    o.pos = float4(v.pos.xy * 2.0, 0.0, 1.0);
    // D3D11 规范：屏幕顶部 pos.y=+1 → uv.y=0；底部 pos.y=-1 → uv.y=1。
    // 修正 Y 方向，保证单趟/多趟乒乓输出恒为正立，绝不上下翻转。
    o.uv = float2(v.uv.x, 1.0 - v.uv.y);
    return o;
}
VSOut VSQuad(VSIn v) {
    VSOut o;
    o.pos = mul(mul(float4(v.pos, 1.0), World), ViewProj);
    o.uv = v.uv;
    return o;
}

float4 PSBlit(VSOut i) : SV_TARGET { return tex0.Sample(samp, i.uv); }

float4 PSTransition(VSOut i) : SV_TARGET {
    float4 c = tex0.Sample(samp, i.uv);
    float w = C0.x;
    return float4(c.rgb * w, c.a * w);
}

float4 PSBlur(VSOut i) : SV_TARGET {
    float2 off = C0.xy * C0.z;
    float4 c = 0.0;
    c += tex0.Sample(samp, i.uv + float2(off.x * 1.5, off.y * 0.5));
    c += tex0.Sample(samp, i.uv - float2(off.x * 1.5, off.y * 0.5));
    c += tex0.Sample(samp, i.uv + float2(off.x * 0.5, off.y * 1.5));
    c += tex0.Sample(samp, i.uv - float2(off.x * 0.5, off.y * 1.5));
    return c * 0.25;
}

// 阴影 Alpha 生成：偏移采样 + 显式有效区域判断（杜绝 CLAMP 锁边）
float4 PSShadowGen(VSOut i) : SV_TARGET {
    float2 uv = i.uv - C2.xy * C0.xy;
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x > C3.x || uv.y > C3.y) return float4(0.0, 0.0, 0.0, 0.0);
    float a = tex0.Sample(samp, uv).a;
    return float4(0.0, 0.0, 0.0, a);
}

// 可分离高斯：水平（仅 Alpha，49 tap，3-sigma 归零，显式边界判断）
float4 PSShadowBlurH(VSOut i) : SV_TARGET {
    float step_uv = C2.z * C0.x;
    float sigma = C0.w;
    float sum = 0.0, wsum = 0.0;
    for (int k = -24; k <= 24; ++k) {
        float d = (float)k * C2.z;
        float w = exp(-0.5 * (d * d) / (sigma * sigma));
        float2 uv = i.uv + float2((float)k * step_uv, 0.0);
        if (uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= C3.x && uv.y <= C3.y) {
            sum += tex0.Sample(samp, uv).a * w;
            wsum += w;
        }
    }
    float a = (wsum > 1e-6) ? (sum / wsum) : 0.0;
    return float4(0.0, 0.0, 0.0, a);
}

// 可分离高斯：垂直
float4 PSShadowBlurV(VSOut i) : SV_TARGET {
    float step_uv = C2.z * C0.y;
    float sigma = C0.w;
    float sum = 0.0, wsum = 0.0;
    for (int k = -24; k <= 24; ++k) {
        float d = (float)k * C2.z;
        float w = exp(-0.5 * (d * d) / (sigma * sigma));
        float2 uv = i.uv + float2(0.0, (float)k * step_uv);
        if (uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= C3.x && uv.y <= C3.y) {
            sum += tex0.Sample(samp, uv).a * w;
            wsum += w;
        }
    }
    float a = (wsum > 1e-6) ? (sum / wsum) : 0.0;
    return float4(0.0, 0.0, 0.0, a);
}

// 合成：预乘 SrcOver，src + sh*(1-src.a)
float4 PSShadowComp(VSOut i) : SV_TARGET {
    float4 src = tex0.Sample(samp, i.uv);
    float sa = tex1.Sample(samp, i.uv).a;
    float a = saturate(sa * C1.w);
    float4 sh = float4(C1.rgb * a, a);
    return src + sh * (1.0 - src.a);
}
)";

struct alignas(16) PostCB {
    DirectX::XMMATRIX ViewProj;
    DirectX::XMMATRIX World;
    DirectX::XMFLOAT4 c0;
    DirectX::XMFLOAT4 c1;
    DirectX::XMFLOAT4 c2;
    DirectX::XMFLOAT4 c3;
    DirectX::XMFLOAT4 c4;
};
static_assert(sizeof(PostCB) % 16 == 0, "PostCB must be 16-byte aligned");

// 鼠标点击高亮圆环（左键暖金 / 右键蓝 / 中键浅绿，抗锯齿环）
static const char* kHighlightHLSL = R"(
cbuffer CB : register(b0) {
    float2 center;
    float radius;
    float alpha;
    float3 color;
    float thickness;
}
struct VSOut { float4 pos : SV_POSITION; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    return o;
}
float4 PS(VSOut i) : SV_TARGET {
    float d = length(i.pos.xy - center);
    float half_w = thickness * 0.5;
    float ring = 1.0 - smoothstep(half_w - 1.0, half_w + 1.0, abs(d - radius));
    if (ring <= 0.001) discard;
    return float4(color * ring * alpha, ring * alpha);   // 预乘 alpha，杜绝环外污染
}
)";

// 由 strength 映射 1~5 趟 Kawase（0 = 直通）
static int blur_passes(float strength) {
    if (strength <= 0.0f) return 0;
    if (strength < 20.0f) return 1;
    if (strength < 40.0f) return 2;
    if (strength < 60.0f) return 3;
    if (strength < 80.0f) return 4;
    return 5;
}

// 计算单位四边形经 world*viewProj 后的屏幕 AABB（像素）
static void compute_quad_aabb(const XMMATRIX& world, const XMMATRIX& viewProj,
                              float width, float height, float& minx, float& miny, float& maxx, float& maxy) {
    minx = miny = 1e30f; maxx = maxy = -1e30f;
    const float corners[4][2] = { {-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f} };
    for (int i = 0; i < 4; ++i) {
        XMVECTOR p = XMVectorSet(corners[i][0], corners[i][1], 0.0f, 1.0f);
        p = XMVector3TransformCoord(p, world);
        p = XMVector3TransformCoord(p, viewProj);
        XMFLOAT3 c; XMStoreFloat3(&c, p);
        const float px = (c.x * 0.5f + 0.5f) * width;
        const float py = (0.5f - c.y * 0.5f) * height;
        if (px < minx) minx = px; if (px > maxx) maxx = px;
        if (py < miny) miny = py; if (py > maxy) maxy = py;
    }
}

bool Compositor::init(ID3D11Device* dev) {
    dev_ = dev;
    if (!effect_.init(dev)) return false;

    vb2d_ = make_buffer(dev, kQuad2D, sizeof(kQuad2D), D3D11_BIND_VERTEX_BUFFER);
    vb3d_ = make_buffer(dev, kQuad3D, sizeof(kQuad3D), D3D11_BIND_VERTEX_BUFFER);
    ib_   = make_buffer(dev, kIndices, sizeof(kIndices), D3D11_BIND_INDEX_BUFFER);
    if (!vb2d_ || !vb3d_ || !ib_) return false;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;          // 3D 双面可见
    rd.FrontCounterClockwise = FALSE;
    rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &raster_);

    D3D11_BLEND_DESC bd{};                  // 预乘 Alpha：ONE, INV_SRC_ALPHA
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend  = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp   = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha  = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha   = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bd, &blend_);

    D3D11_DEPTH_STENCIL_DESC dd{};          // 第一版无深度
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dev->CreateDepthStencilState(&dd, &depth_);

    if (!init_post_fx(dev)) return false;

    return true;
}

void Compositor::shutdown() {
    release_nested();
    release_transition_texture();
    shutdown_animated_textures();
    shutdown_post_fx();
    if (depth_)  depth_->Release();
    if (blend_)  blend_->Release();
    if (raster_) raster_->Release();
    if (ib_)  ib_->Release();
    if (vb3d_) vb3d_->Release();
    if (vb2d_) vb2d_->Release();
    effect_.shutdown();
    depth_  = nullptr;
    blend_  = nullptr;
    raster_ = nullptr;
    ib_   = nullptr;
    vb3d_ = nullptr;
    vb2d_ = nullptr;
    dev_  = nullptr;
}

void Compositor::release_nested() {
    for (auto& kv : nested_) {
        if (kv.second.srv) kv.second.srv->Release();
        if (kv.second.rtv) kv.second.rtv->Release();
        if (kv.second.tex) kv.second.tex->Release();
    }
    nested_.clear();
}

void Compositor::ensure_nested_rt(ID3D11Device* dev, SceneId id, int w, int h) {
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    auto it = nested_.find(id);
    if (it != nested_.end() && it->second.w == w && it->second.h == h && it->second.srv)
        return;
    if (it != nested_.end()) {
        if (it->second.srv) it->second.srv->Release();
        if (it->second.rtv) it->second.rtv->Release();
        if (it->second.tex) it->second.tex->Release();
        nested_.erase(it);
    }

    NestedRT rt;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &rt.tex))) {
        dev->CreateRenderTargetView(rt.tex, nullptr, &rt.rtv);
        dev->CreateShaderResourceView(rt.tex, nullptr, &rt.srv);
    }
    rt.w = w; rt.h = h;
    nested_[id] = rt;
}

// 3D 段内深度排序：世界空间几何中心（含父级链）→ 视图空间 Z（far→near）
static float layer_view_depth(const Layer& l, const Scene* scene, const XMMATRIX& view, const ScreenToWorldZ0& z0) {
    XMVECTOR c = l.geometry_center_with_parent(scene, z0);
    return XMVectorGetZ(XMVector3TransformCoord(c, view));   // LH：Z 越大越远
}

void Compositor::release_transition_texture() {
    if (prev_scene_srv_) { prev_scene_srv_->Release(); prev_scene_srv_ = nullptr; }
    if (prev_scene_tex_) { prev_scene_tex_->Release(); prev_scene_tex_ = nullptr; }
    prev_scene_w_ = prev_scene_h_ = 0;
    prev_scene_format_ = DXGI_FORMAT_UNKNOWN;
}

void Compositor::cancel_transition() {
    release_transition_texture();
    transition_active_ = false;
    transition_start_ = {};
    transition_ms_ = 0;
}

void Compositor::begin_transition(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                  ID3D11Texture2D* prev_scene_tex, int duration_ms) {
    if (!dev || !ctx || !prev_scene_tex || duration_ms <= 0) {
        cancel_transition();
        return;
    }
    if (duration_ms < 50) duration_ms = 50;
    if (duration_ms > 3000) duration_ms = 3000;

    D3D11_TEXTURE2D_DESC src{};
    prev_scene_tex->GetDesc(&src);
    if (src.Width == 0 || src.Height == 0) {
        cancel_transition();
        return;
    }
    if (!prev_scene_tex_ || prev_scene_w_ != src.Width || prev_scene_h_ != src.Height ||
        prev_scene_format_ != src.Format) {
        release_transition_texture();
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        D3D11_TEXTURE2D_DESC td = src;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = 0;
        td.MiscFlags = 0;
        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex)) && tex) {
            if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv)) || !srv) {
                tex->Release();
                tex = nullptr;
                srv = nullptr;
            }
        }
        if (!tex || !srv) {
            if (tex) tex->Release();
            if (srv) srv->Release();
            transition_active_ = false;
            return;
        }
        prev_scene_tex_ = tex;
        prev_scene_srv_ = srv;
        prev_scene_w_ = src.Width;
        prev_scene_h_ = src.Height;
        prev_scene_format_ = src.Format;
    }

    ctx->CopyResource(prev_scene_tex_, prev_scene_tex);
    transition_start_ = std::chrono::steady_clock::now();
    transition_ms_ = duration_ms;
    transition_active_ = true;
}

void Compositor::render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                        SceneCollection& collection, float width, float height) {
    Scene* scene = collection.active();
    if (!ctx || !rtv || !scene || !(width > 0.0f) || !(height > 0.0f) ||
        !std::isfinite(width) || !std::isfinite(height)) return;
    // 5.0-B：先推进组件时钟、同步实例与项目内效果身份，再进入渲染（仅主线程）。
    plugin_manager_instance().begin_component_frame();
    plugin_manager_instance().sync_component_instances(collection);
    plugin_manager_instance().sync_plugin_sources(collection);
    tick_animated_textures(ctx);
    rendered_.clear();
    render_scene(ctx, rtv, *scene, collection, width, height, 0);

    if (!transition_active_) return;
    if (!prev_scene_srv_ || prev_scene_w_ != (UINT)width || prev_scene_h_ != (UINT)height ||
        !post_ps_transition_) {
        cancel_transition();
        return;
    }
    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - transition_start_).count();
    const double duration = (double)transition_ms_ / 1000.0;
    float t = (duration > 0.0) ? (float)(elapsed / duration) : 1.0f;
    if (t >= 1.0f) {
        transition_active_ = false;
        return;
    }
    if (t < 0.0f) t = 0.0f;
    const float weight = 1.0f - t;

    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, width, height, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    post_fullscreen_pass(ctx, rtv, post_ps_transition_, prev_scene_srv_, nullptr,
                         XMFLOAT4(weight, 0.0f, 0.0f, 0.0f),
                         XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f),
                         XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f),
                         XMFLOAT4(1.0f, 1.0f, 0.0f, 0.0f), post_sampler_);
    ID3D11ShaderResourceView* nulls[1] = { nullptr };
    ctx->PSSetShaderResources(0, 1, nulls);
}

void Compositor::render_scene(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                              Scene& scene, SceneCollection& collection,
                              float width, float height, int depth) {
    if (!ctx || !rtv || !(width > 0.0f) || !(height > 0.0f) ||
        !std::isfinite(width) || !std::isfinite(height)) return;
    const std::vector<Segment>& segs = scene.segments();

    ctx->ClearRenderTargetView(rtv, scene.bg_color);

    D3D11_VIEWPORT vp{0, 0, width, height, 0.0f, 1.0f};
    ctx->RSSetViewports(1, &vp);

    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(depth_, 0);
    ctx->RSSetState(raster_);

    ctx->IASetInputLayout(effect_.input_layout());
    ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT stride = sizeof(Vertex), offset = 0;

    const ScreenToWorldZ0 z0 = reference_z0(width, height);

    // 帧开始：解析可见源/嵌套合成的 SRV（按源指针去重；嵌套合成递归渲染到各自离屏 RT）
    std::unordered_map<Z2ZSource*, ID3D11ShaderResourceView*> src_srv;
    std::unordered_map<LayerId, ID3D11ShaderResourceView*> comp_srv;
    std::vector<Z2ZSource*> active_sources;
    for (auto& l : scene.layers()) {
        if (!l->visible) continue;
        if (l->is_comp) {
            if (l->nested_scene_id == 0 || depth >= kMaxNestDepth) continue;
            Scene* target = collection.find_scene(l->nested_scene_id);
            if (!target || target->width <= 0 || target->height <= 0) continue;
            if (rendered_.find(l->nested_scene_id) == rendered_.end()) {
                ensure_nested_rt(dev_, l->nested_scene_id, target->width, target->height);
                auto& n = nested_[l->nested_scene_id];
                if (n.rtv) {
                    render_scene(ctx, n.rtv, *target, collection,
                                 (float)target->width, (float)target->height, depth + 1);
                    rendered_.insert(l->nested_scene_id);
                }
            }
            auto it = nested_.find(l->nested_scene_id);
            comp_srv[l->id] = (it != nested_.end()) ? it->second.srv : nullptr;
        } else if (l->source) {
            if (l->is_solid)
                static_cast<SolidColorSource*>(l->source.get())->ensure_updated(ctx, l->solid_color);
            else if (l->is_text) {
                auto* ts = static_cast<TextSource*>(l->source.get());
                ts->ensure_updated(ctx, l->text_props);
                if (ts->width > 0 && ts->height > 0) {
                    if (l->text_props.custom_extents) {
                        // 自定义文本区：图层尺寸跟随 extents
                        l->w = (float)l->text_props.extents_w;
                        l->h = (float)l->text_props.extents_h;
                    } else if (!l->is_3d) {
                        // 自适应：2D 同步为纹理自然像素尺寸
                        l->w = (float)ts->width;
                        l->h = (float)ts->height;
                    } else {
                        // 3D：保持像素密度与正确宽高比
                        l->scale.x = (float)ts->width * z0.units_per_pixel_x;
                        l->scale.y = (float)ts->height * z0.units_per_pixel_y;
                    }
                }
            }
            else if (l->is_media) {
                auto* ms = static_cast<MediaSource*>(l->source.get());
                ms->apply_props(l->media_props);
                ms->present(ctx);
            }
            else if (l->is_browser) {
                auto* bs = static_cast<BrowserSource*>(l->source.get());
                bs->apply_props(l->browser_props);
                bs->present(ctx);
            }
            else if (l->is_window) {
                auto* ws = static_cast<WindowCaptureSource*>(l->source.get());
                ws->apply_props(l->window_props);
            }
            else if (l->is_game) {
                auto* gs = static_cast<GameCaptureSource*>(l->source.get());
                gs->apply_props(l->game_props);
            }
            Z2ZSource* s = l->source.get();
            if (src_srv.find(s) != src_srv.end()) continue;
            ID3D11ShaderResourceView* srv = nullptr;
            bool ok = SUCCEEDED(s->begin_read(srv));
            src_srv[s] = ok ? srv : nullptr;
            active_sources.push_back(s);
        }
    }

    // 嵌套递归渲染会切换 RT/视口，绘制本场景前必须恢复
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);

    const float aspect = width / height;
    const XMMATRIX ortho = XMMatrixOrthographicOffCenterLH(0, width, height, 0, 0, 1);
    const XMMATRIX view  = scene.camera.view_with_parent(&scene, z0);
    const XMMATRIX viewProj = view * scene.camera.proj(aspect);

    effect_.bind(ctx);

    // 画家算法：自底向顶
    for (auto it = segs.rbegin(); it != segs.rend(); ++it) {
        const Segment& seg = *it;

        if (seg.type == Segment::Type::Single2D) {
            auto& l = seg.single;
            ID3D11ShaderResourceView* srv = l->is_comp ? comp_srv[l->id] : src_srv[l->source.get()];
            if (!l->visible || !srv) continue;
            ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &offset);
            Z2zLayerRuntimeTransform rt;
            plugin_manager_instance().build_layer_runtime_transform(*l, rt);
            plugin_manager_instance().apply_layer_ticks(*l, rt);
            if (!rt.visible) continue;
            Layer runtime_layer;
            apply_runtime_transform(rt, *l, runtime_layer);
            VisualParams vp = make_visual_params(l, false, rt.opacity);
            std::vector<PluginShaderPass> passes;
            plugin_manager_instance().prepare_layer_visual_passes(*l, rt, passes);
            if (vp.blur_enabled || vp.shadow_enabled || !passes.empty())
                draw_layer_posted(ctx, rtv, scene, runtime_layer, srv, ortho, true, vp,
                                  width, height, z0, passes);
            else {
                effect_.apply(ctx, ortho, runtime_layer.screen_matrix_with_parent(&scene), srv, vp);
                ctx->DrawIndexed(6, 0, 0);
            }

        } else { // Group3D：is_3d 与 anchor_to_world 混合，按几何中心深度排序
            std::vector<std::shared_ptr<Layer>> group = seg.group;
            std::sort(group.begin(), group.end(),
                [&](const std::shared_ptr<Layer>& a, const std::shared_ptr<Layer>& b) {
                    float za = layer_view_depth(*a, &scene, view, z0);
                    float zb = layer_view_depth(*b, &scene, view, z0);
                    return za > zb;
                });

            ctx->IASetVertexBuffers(0, 1, &vb3d_, &stride, &offset);
            for (auto& l : group) {
                ID3D11ShaderResourceView* srv = l->is_comp ? comp_srv[l->id] : src_srv[l->source.get()];
                if (!l->visible || !srv) continue;
                Z2zLayerRuntimeTransform rt;
                plugin_manager_instance().build_layer_runtime_transform(*l, rt);
                plugin_manager_instance().apply_layer_ticks(*l, rt);
                if (!rt.visible) continue;
                Layer runtime_layer;
                apply_runtime_transform(rt, *l, runtime_layer);
                VisualParams vp = make_visual_params(l, true, rt.opacity);
                std::vector<PluginShaderPass> passes;
                plugin_manager_instance().prepare_layer_visual_passes(*l, rt, passes);
                if (vp.blur_enabled || vp.shadow_enabled || !passes.empty())
                    draw_layer_posted(ctx, rtv, scene, runtime_layer, srv, viewProj, false, vp,
                                      width, height, z0, passes);
                else {
                    effect_.apply(ctx, viewProj, runtime_layer.world_matrix_with_parent(&scene, z0),
                                  srv, vp);
                    ctx->DrawIndexed(6, 0, 0);
                }
            }
        }
    }

    // 鼠标点击高亮圆环叠加（净画面合成结束、分发到预览/录屏/推流/VCam 前）
    if (g_mouse_highlight.enabled && post_ps_highlight_ && highlight_cb_) {
        HMONITOR pm = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(pm, &mi);
        const int mon_w = mi.rcMonitor.right - mi.rcMonitor.left;
        const int mon_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        const int mon_l = mi.rcMonitor.left, mon_t = mi.rcMonitor.top;
        auto now = std::chrono::steady_clock::now();
        for (const auto& r : g_mouse_highlight.ripples()) {
            const double t = std::chrono::duration<double>(now - r.start).count();
            if (t <= 0.0 || t > 0.35) continue;
            const float u = (float)(r.pos.x - mon_l) / (float)mon_w;
            const float v = (float)(r.pos.y - mon_t) / (float)mon_h;
            if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) continue;
            const float cx = u * width, cy = v * height;
            const float prog = (float)(t / 0.35);
            const float radius = 8.0f + prog * 22.0f;               // 8px → 30px 缓出
            const float alpha = 0.85f * (1.0f - prog) * (1.0f - prog);
            struct HLCB { float c[2]; float radius; float alpha; float col[3]; float th; } cb;
            cb.c[0] = cx; cb.c[1] = cy; cb.radius = radius; cb.alpha = alpha; cb.th = 3.0f;
            if (r.button == 0) { cb.col[0] = 1.0f; cb.col[1] = 0.80f; cb.col[2] = 0.20f; }
            else if (r.button == 1) { cb.col[0] = 0.25f; cb.col[1] = 0.55f; cb.col[2] = 1.0f; }
            else { cb.col[0] = 0.6f; cb.col[1] = 1.0f; cb.col[2] = 0.6f; }
            ctx->UpdateSubresource(highlight_cb_, 0, nullptr, &cb, 0, 0);
            ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
            UINT stride = sizeof(Vertex), off = 0;
            ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &off);
            ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
            ctx->IASetInputLayout(effect_.input_layout());
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(post_vs_full_, nullptr, 0);
            ctx->PSSetShader(post_ps_highlight_, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &highlight_cb_);
            ctx->PSSetConstantBuffers(0, 1, &highlight_cb_);
            ctx->DrawIndexed(6, 0, 0);
        }
    }

    for (auto* s : active_sources) s->end_read();
}

bool Compositor::init_post_fx(ID3D11Device* dev) {
    ID3DBlob* vsfull = nullptr, * vsquad = nullptr, * psblit = nullptr, * psblur = nullptr;
    ID3DBlob* pstrans = nullptr;
    ID3DBlob* pssg = nullptr, * pssh = nullptr, * pssv = nullptr, * pssc = nullptr, * hlps = nullptr, * err = nullptr;
    auto compile = [&](const char* entry, const char* target, ID3DBlob** out) -> bool {
        HRESULT hr = D3DCompile(kPostHLSL, (SIZE_T)strlen(kPostHLSL), nullptr, nullptr, nullptr,
                                entry, target, 0, 0, out, &err);
        if (FAILED(hr)) {
            if (err) { std::fprintf(stderr, "[compositor] %s compile failed: %s\n", entry, (const char*)err->GetBufferPointer()); err->Release(); }
            return false;
        }
        return true;
    };
    if (!compile("VSFull", "vs_4_0", &vsfull)) return false;
    if (!compile("VSQuad", "vs_4_0", &vsquad)) return false;
    if (!compile("PSBlit", "ps_4_0", &psblit)) return false;
    if (!compile("PSBlur", "ps_4_0", &psblur)) return false;
    if (!compile("PSTransition", "ps_4_0", &pstrans)) return false;
    if (!compile("PSShadowGen", "ps_4_0", &pssg)) return false;
    if (!compile("PSShadowBlurH", "ps_4_0", &pssh)) return false;
    if (!compile("PSShadowBlurV", "ps_4_0", &pssv)) return false;
    if (!compile("PSShadowComp", "ps_4_0", &pssc)) return false;

    dev->CreateVertexShader(vsfull->GetBufferPointer(), vsfull->GetBufferSize(), nullptr, &post_vs_full_);
    dev->CreateVertexShader(vsquad->GetBufferPointer(), vsquad->GetBufferSize(), nullptr, &post_vs_quad_);
    dev->CreatePixelShader(psblit->GetBufferPointer(), psblit->GetBufferSize(), nullptr, &post_ps_blit_);
    dev->CreatePixelShader(psblur->GetBufferPointer(), psblur->GetBufferSize(), nullptr, &post_ps_blur_);
    dev->CreatePixelShader(pstrans->GetBufferPointer(), pstrans->GetBufferSize(), nullptr, &post_ps_transition_);
    dev->CreatePixelShader(pssg->GetBufferPointer(), pssg->GetBufferSize(), nullptr, &post_ps_shadow_gen_);
    dev->CreatePixelShader(pssh->GetBufferPointer(), pssh->GetBufferSize(), nullptr, &post_ps_shadow_blur_h_);
    dev->CreatePixelShader(pssv->GetBufferPointer(), pssv->GetBufferSize(), nullptr, &post_ps_shadow_blur_v_);
    dev->CreatePixelShader(pssc->GetBufferPointer(), pssc->GetBufferSize(), nullptr, &post_ps_shadow_comp_);
    vsfull->Release(); vsquad->Release(); psblit->Release(); psblur->Release(); pstrans->Release();
    pssg->Release(); pssh->Release(); pssv->Release(); pssc->Release();

    // 鼠标点击高亮圆环着色器（仅 PS，复用 post_vs_full_ 全屏 VS）
    if (SUCCEEDED(D3DCompile(kHighlightHLSL, (SIZE_T)strlen(kHighlightHLSL), nullptr, nullptr, nullptr, "PS", "ps_4_0", 0, 0, &hlps, &err))) {
        dev->CreatePixelShader(hlps->GetBufferPointer(), hlps->GetBufferSize(), nullptr, &post_ps_highlight_);
        hlps->Release();
    }
    if (err) { err->Release(); err = nullptr; }
    {
        D3D11_BUFFER_DESC hb{}; hb.ByteWidth = 32; hb.Usage = D3D11_USAGE_DEFAULT; hb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        dev->CreateBuffer(&hb, nullptr, &highlight_cb_);
    }

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(PostCB);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&bd, nullptr, &post_cb_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    dev->CreateSamplerState(&sd, &post_sampler_);
    D3D11_SAMPLER_DESC border_sd = sd;
    border_sd.AddressU = border_sd.AddressV = border_sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    border_sd.BorderColor[0] = border_sd.BorderColor[1] = border_sd.BorderColor[2] = border_sd.BorderColor[3] = 0.0f;
    dev->CreateSamplerState(&border_sd, &post_sampler_border_);
    return true;
}

void Compositor::shutdown_post_fx() {
    for (auto& kv : plugin_shaders_) {
        if (kv.second) kv.second->Release();
    }
    plugin_shaders_.clear();
    if (post_sampler_border_) post_sampler_border_->Release();
    if (post_sampler_) post_sampler_->Release();
    if (highlight_cb_) highlight_cb_->Release();
    if (post_ps_highlight_) post_ps_highlight_->Release();
    if (post_ps_transition_) post_ps_transition_->Release();
    if (post_cb_) post_cb_->Release();
    if (post_ps_shadow_comp_) post_ps_shadow_comp_->Release();
    if (post_ps_shadow_blur_v_) post_ps_shadow_blur_v_->Release();
    if (post_ps_shadow_blur_h_) post_ps_shadow_blur_h_->Release();
    if (post_ps_shadow_gen_) post_ps_shadow_gen_->Release();
    if (post_ps_blur_) post_ps_blur_->Release();
    if (post_ps_blit_) post_ps_blit_->Release();
    if (post_vs_quad_) post_vs_quad_->Release();
    if (post_vs_full_) post_vs_full_->Release();
    for (int i = 0; i < 3; ++i) {
        if (post_[i].srv) post_[i].srv->Release();
        if (post_[i].rtv) post_[i].rtv->Release();
        if (post_[i].tex) post_[i].tex->Release();
        post_[i] = PostRT{};
    }
    post_sampler_border_ = nullptr;
    post_sampler_ = nullptr;
    post_cb_ = nullptr;
    post_ps_transition_ = nullptr;
    post_ps_shadow_comp_ = nullptr;
    post_ps_shadow_blur_v_ = nullptr;
    post_ps_shadow_blur_h_ = nullptr;
    post_ps_shadow_gen_ = nullptr;
    post_ps_blur_ = nullptr;
    post_ps_blit_ = nullptr;
    post_vs_quad_ = nullptr;
    post_vs_full_ = nullptr;
    post_w_ = post_h_ = 0;
}

void Compositor::ensure_post_rt(ID3D11Device* dev, UINT w, UINT h) {
    if (!dev || w < 1 || h < 1 || w > 8192 || h > 8192) return;   // 非法/超大纹理尺寸安全跳过
    if (post_w_ == w && post_h_ == h && post_[0].tex) return;
    for (int i = 0; i < 3; ++i) {
        if (post_[i].srv) post_[i].srv->Release();
        if (post_[i].rtv) post_[i].rtv->Release();
        if (post_[i].tex) post_[i].tex->Release();
        post_[i] = PostRT{};
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    for (int i = 0; i < 3; ++i) {
        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &post_[i].tex))) {
            dev->CreateRenderTargetView(post_[i].tex, nullptr, &post_[i].rtv);
            dev->CreateShaderResourceView(post_[i].tex, nullptr, &post_[i].srv);
        }
    }
    post_w_ = w; post_h_ = h;
}

void Compositor::post_fullscreen_pass(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                                      ID3D11PixelShader* ps,
                                      ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                                      const XMFLOAT4& c0, const XMFLOAT4& c1, const XMFLOAT4& c2,
                                      const XMFLOAT4& c3, ID3D11SamplerState* sampler,
                                      const XMFLOAT4& c4) {
    PostCB cb;
    cb.ViewProj = XMMatrixIdentity();
    cb.World = XMMatrixIdentity();
    cb.c0 = c0; cb.c1 = c1; cb.c2 = c2; cb.c3 = c3; cb.c4 = c4;
    ctx->UpdateSubresource(post_cb_, 0, nullptr, &cb, 0, 0);
    // 先解除上一趟仍在槽位上的 SRV，再绑定新 RTV：避免 D3D11 因 RTV/SRV 冲突静默置空源纹理。
    ID3D11ShaderResourceView* null_srvs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, null_srvs);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetDepthStencilState(depth_, 0);
    ctx->RSSetState(raster_);
    ctx->VSSetShader(post_vs_full_, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &post_cb_);
    ctx->PSSetConstantBuffers(0, 1, &post_cb_);
    ID3D11SamplerState* use_sampler = sampler ? sampler : post_sampler_;
    ctx->PSSetSamplers(0, 1, &use_sampler);
    ID3D11ShaderResourceView* srvs[2] = { srv0, srv1 };
    ctx->PSSetShaderResources(0, 2, srvs);
    UINT stride = sizeof(Vertex), off = 0;
    ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &off);
    ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
    ctx->IASetInputLayout(effect_.input_layout());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->DrawIndexed(6, 0, 0);
}

ID3D11PixelShader* Compositor::ensure_plugin_shader(const PluginShaderPass& pass) {
    auto it = plugin_shaders_.find(pass.key);
    if (it != plugin_shaders_.end()) return it->second;
    ID3D11PixelShader* ps = nullptr;
    if (!pass.bytecode || pass.bytecode_size == 0) {
        plugin_shaders_.emplace(pass.key, nullptr);
        return nullptr;
    }
    if (FAILED(dev_->CreatePixelShader(pass.bytecode, pass.bytecode_size, nullptr, &ps)) || !ps) {
        diag_log("compositor", "plugin pixel shader create failed: %s", pass.key.c_str());
        ps = nullptr;
    }
    plugin_shaders_.emplace(pass.key, ps);
    return ps;
}

bool Compositor::draw_layer_posted(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                                   Scene& scene, const Layer& l,
                                   ID3D11ShaderResourceView* srv, const XMMATRIX& viewProj,
                                   bool is_2d, const VisualParams& p,
                                   float width, float height, const ScreenToWorldZ0& z0,
                                   const std::vector<PluginShaderPass>& plugin_passes) {
    (void)scene;
    const XMMATRIX world = is_2d ? l.screen_matrix_with_parent(&scene)
                                 : l.world_matrix_with_parent(&scene, z0);

    float minx, miny, maxx, maxy;
    compute_quad_aabb(world, viewProj, width, height, minx, miny, maxx, maxy);
    if (!std::isfinite(minx) || !std::isfinite(miny) || !std::isfinite(maxx) || !std::isfinite(maxy) ||
        maxx <= minx || maxy <= miny) {
        return false;   // 非法变换/退化投影：安全跳过离屏后处理，绝不把 NaN/超大尺寸送入 D3D11
    }

    // 对称留白：投影 = max(|offset|) + blur*1.4 + 4（3-sigma 尾迹全包容），模糊叠加取最大
    UINT pad = 0;
    if (p.shadow_enabled) {
        const float shadow_need = std::max(std::fabs(p.shadow_offset_x), std::fabs(p.shadow_offset_y)) + p.shadow_blur * 1.4f;
        pad = (UINT)std::ceil(shadow_need) + 4;
    }
    if (p.blur_enabled) {
        const int N = blur_passes(p.blur_strength);
        float spread = 0.0f;
        for (int i = 1; i <= N; ++i) spread += (float)i * 1.5f;
        const UINT bpad = (UINT)std::ceil(spread) + 4;
        if (bpad > pad) pad = bpad;
    }
    if (pad > 256) pad = 256;
    const float qwf = std::ceil(maxx - minx);
    const float qhf = std::ceil(maxy - miny);
    if (!std::isfinite(qwf) || !std::isfinite(qhf)) return false;
    const UINT qw = (qwf > 8192.0f) ? 8192u : (UINT)qwf;
    const UINT qh = (qhf > 8192.0f) ? 8192u : (UINT)qhf;
    const UINT rw = qw + pad * 2, rh = qh + pad * 2;
    const bool post_too_large = qwf > 8192.0f || qhf > 8192.0f || rw > 8192 || rh > 8192;
    if (!post_too_large) ensure_post_rt(dev_, rw, rh);

    UINT stride = sizeof(Vertex), off = 0;

    // 后处理 RT 创建失败/尺寸过大时不能让图层静默消失：退回单 Pass 直接绘制（仍受效果链支持）。
    if (post_too_large || !post_[0].tex || !post_[0].rtv || !post_[0].srv ||
        !post_[1].tex || !post_[1].rtv || !post_[1].srv ||
        (p.shadow_enabled && (!post_[2].tex || !post_[2].rtv || !post_[2].srv))) {
        D3D11_VIEWPORT vpFull{ 0.0f, 0.0f, width, height, 0.0f, 1.0f };
        ID3D11ShaderResourceView* null_srvs[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(0, 2, null_srvs);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->RSSetViewports(1, &vpFull);
        ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(depth_, 0);
        ctx->RSSetState(raster_);
        effect_.bind(ctx);
        effect_.apply(ctx, viewProj, world, srv, p);
        ctx->IASetVertexBuffers(0, 1, is_2d ? &vb2d_ : &vb3d_, &stride, &off);
        ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->DrawIndexed(6, 0, 0);
        return true;
    }

    // 1) 渲染图层到 post_[0]：保持原始 2D/3D 投影，仅用偏移 viewport 截取 AABB+留白区域。
    //    3D 绝不能把世界矩阵换到像素正交投影，否则图层会被投射到 RT 外而整层消失。
    D3D11_VIEWPORT vp2{ (float)pad - minx, (float)pad - miny, width, height, 0.0f, 1.0f };
    ID3D11ShaderResourceView* null_init_srvs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, null_init_srvs);
    ctx->OMSetRenderTargets(1, &post_[0].rtv, nullptr);
    ctx->RSSetViewports(1, &vp2);
    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(depth_, 0);
    ctx->RSSetState(raster_);
    float clr[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ctx->ClearRenderTargetView(post_[0].rtv, clr);
    effect_.bind(ctx);
    effect_.apply(ctx, viewProj, world, srv, p);
    ctx->IASetVertexBuffers(0, 1, is_2d ? &vb2d_ : &vb3d_, &stride, &off);
    ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->DrawIndexed(6, 0, 0);

    // 后续模糊/阴影 pass 都在整张 post RT 上工作，必须恢复 0..rw/rh 的 viewport。
    D3D11_VIEWPORT vpPost{ 0.0f, 0.0f, (float)rw, (float)rh, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vpPost);

    // 2) Kawase 模糊（乒乓，全屏覆写）
    int content = 0, other = 1;
    if (p.blur_enabled) {
        const int passes = blur_passes(p.blur_strength);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        for (int i = 0; i < passes; ++i) {
            const float offpx = (float)(i + 1);
            const XMFLOAT4 c0(1.0f / rw, 1.0f / rh, offpx, 0.0f);
            post_fullscreen_pass(ctx, post_[other].rtv, post_ps_blur_, post_[content].srv, nullptr,
                                 c0, XMFLOAT4(0, 0, 0, 0), XMFLOAT4(0, 0, 0, 0), XMFLOAT4(1, 1, 0, 0),
                                 p.blur_preserve_edges ? post_sampler_ : post_sampler_border_);
            std::swap(content, other);
        }
    }

    // 3) 阴影 Alpha 生成 + 横/纵两趟可分离高斯（3-sigma 归零，显式边界判断）
    int shadow_rt = 2;
    if (p.shadow_enabled) {
        const float sigma = std::max(p.shadow_blur / 3.0f, 0.5f);
        const float step_px = std::max(1.0f, (p.shadow_blur * 1.25f) / 24.0f);
        const XMFLOAT4 c0(1.0f / rw, 1.0f / rh, 0.0f, sigma);
        const XMFLOAT4 c1(p.shadow_color[0], p.shadow_color[1], p.shadow_color[2], p.shadow_opacity);
        const XMFLOAT4 c2(p.shadow_offset_x, p.shadow_offset_y, step_px, 0.0f);
        const XMFLOAT4 c3(1.0f, 1.0f, 0.0f, 0.0f);   // post RT 精确尺寸 → uv_max=(1,1)
        const int free_rt = 1 - content;
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        float z[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        ctx->ClearRenderTargetView(post_[2].rtv, z);
        ctx->ClearRenderTargetView(post_[free_rt].rtv, z);
        // 3a) 阴影 Alpha 生成（偏移采样，无模糊）
        post_fullscreen_pass(ctx, post_[2].rtv, post_ps_shadow_gen_, post_[content].srv, nullptr, c0, c1, c2, c3, post_sampler_);
        // 3b) 两趟可分离高斯（H + V），blur<=0.01 跳过直通
        if (p.shadow_blur > 0.01f) {
            post_fullscreen_pass(ctx, post_[free_rt].rtv, post_ps_shadow_blur_h_, post_[2].srv, nullptr, c0, c1, c2, c3, post_sampler_);
            post_fullscreen_pass(ctx, post_[2].rtv, post_ps_shadow_blur_v_, post_[free_rt].srv, nullptr, c0, c1, c2, c3, post_sampler_);
        }
    }

    // 3.5) 托管 HLSL 视觉组件：按效果栈顺序在全屏 post-pass 链上执行。
    if (!plugin_passes.empty()) {
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        const float time_sec = (float)plugin_manager_instance().component_time_sec();
        const XMFLOAT4 c4(time_sec, (float)rw, (float)rh, 0.0f);
        for (const PluginShaderPass& pass : plugin_passes) {
            ID3D11PixelShader* ps = ensure_plugin_shader(pass);
            if (!ps) continue;
            const XMFLOAT4 p0(pass.params[0], pass.params[1], pass.params[2], pass.params[3]);
            const XMFLOAT4 p1(pass.params[4], pass.params[5], pass.params[6], pass.params[7]);
            const XMFLOAT4 p2(pass.params[8], pass.params[9], pass.params[10], pass.params[11]);
            const XMFLOAT4 p3(pass.params[12], pass.params[13], pass.params[14], pass.params[15]);
            post_fullscreen_pass(ctx, post_[other].rtv, ps, post_[content].srv, nullptr,
                                 p0, p1, p2, p3, post_sampler_, c4);
            std::swap(content, other);
        }
    }

    // 4) 合成回场景（定位四边形 + 预乘 SrcOver：out = src + shadow*(1-src.a)）
    ID3D11ShaderResourceView* null_final_srvs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, null_final_srvs);
    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vpsc{ 0.0f, 0.0f, width, height, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vpsc);
    const XMMATRIX ortho = XMMatrixOrthographicOffCenterLH(0.0f, width, height, 0.0f, 0.0f, 1.0f);
    const XMMATRIX comp_world = XMMatrixMultiply(
        XMMatrixScaling((float)rw, (float)rh, 1.0f),
        XMMatrixTranslation(minx - (float)pad + rw * 0.5f, miny - (float)pad + rh * 0.5f, 0.0f));
    PostCB cb;
    cb.ViewProj = ortho;
    cb.World = comp_world;
    cb.c0 = XMFLOAT4(0, 0, 0, 0);
    cb.c1 = XMFLOAT4(p.shadow_color[0], p.shadow_color[1], p.shadow_color[2], p.shadow_opacity);
    cb.c2 = XMFLOAT4(0, 0, 0, 0);
    cb.c3 = XMFLOAT4(0, 0, 0, 0);
    cb.c4 = XMFLOAT4(0, 0, 0, 0);
    ctx->UpdateSubresource(post_cb_, 0, nullptr, &cb, 0, 0);
    ctx->VSSetShader(post_vs_quad_, nullptr, 0);
    ctx->PSSetShader(p.shadow_enabled ? post_ps_shadow_comp_ : post_ps_blit_, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &post_cb_);
    ctx->PSSetConstantBuffers(0, 1, &post_cb_);
    ctx->PSSetSamplers(0, 1, &post_sampler_);
    ID3D11ShaderResourceView* srvs[2] = { post_[content].srv, post_[shadow_rt].srv };
    ctx->PSSetShaderResources(0, p.shadow_enabled ? 2 : 1, srvs);
    ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &off);
    ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R16_UINT, 0);
    ctx->IASetInputLayout(effect_.input_layout());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->DrawIndexed(6, 0, 0);

    // 恢复单 Pass 效果管线与原始 2D/3D 顶点缓冲，防止后续普通图层继续使用 post_vs_quad/post_ps_blit/vb2d 而消失。
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    effect_.bind(ctx);
    ctx->IASetVertexBuffers(0, 1, is_2d ? &vb2d_ : &vb3d_, &stride, &off);
    return true;
}

} // namespace z2z
