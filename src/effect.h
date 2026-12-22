#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>

namespace z2z {

// 单 Pass 视觉滤镜参数（不透明度 / 原地裁剪 / 色度键抠像），每次 apply 传入。
struct VisualParams {
    float opacity = 1.0f;
    float crop_left = 0.0f, crop_right = 0.0f, crop_top = 0.0f, crop_bottom = 0.0f;
    bool force_opaque = false;
    bool source_premultiplied = false;   // 源纹理已是预乘 Alpha（image/text/solid/browser/media 等）
    bool chroma_enabled = false;
    float key_color[3] = {0.0f, 1.0f, 0.0f};
    float similarity = 0.40f, smoothness = 0.08f, spill = 0.10f;
    bool y_flip = false;   // 3D（y-up）顶点裁剪方向
    // 色彩校正
    bool color_enabled = false;
    float gamma = 1.0f, contrast = 0.0f, brightness = 0.0f, saturation = 0.0f, hue_shift = 0.0f;
    // 圆角与描边（rect_size 为裁剪后可见像素尺寸，供 PS 精确 SDF）
    bool rounded_enabled = false;
    float radius_px = 24.0f, feather_px = 1.0f, border_width_px = 0.0f;
    float border_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float rect_size[2] = {0.0f, 0.0f};
    // 形状遮罩（单趟 SDF，预乘 color *= mask_alpha）
    bool mask_enabled = false;
    int  mask_shape = 1;               // 0=rect 1=ellipse 2=rounded rect 3=diamond
    float mask_feather = 0.05f, mask_corner_radius = 0.15f;
    float mask_scale_x = 1.0f, mask_scale_y = 1.0f;
    float mask_offset_x = 0.0f, mask_offset_y = 0.0f;
    bool  mask_invert = false;
    // 多趟效果标记（由 compositor 消费，不走单趟着色器）
    bool  blur_enabled = false;
    float blur_strength = 20.0f;
    bool  blur_preserve_edges = true;
    bool  shadow_enabled = false;
    float shadow_color[3] = {0.0f, 0.0f, 0.0f};
    float shadow_opacity = 0.6f;
    float shadow_offset_x = 8.0f, shadow_offset_y = 8.0f;
    float shadow_blur = 16.0f;
};

// 默认 effect：World * ViewProj + image 采样，单 Pass 内联 opacity / crop / chroma。
class Effect {
public:
    bool init(ID3D11Device* dev);
    void shutdown();

    void bind(ID3D11DeviceContext* ctx);
    void apply(ID3D11DeviceContext* ctx,
               const DirectX::XMMATRIX& viewProj,
               const DirectX::XMMATRIX& world,
               ID3D11ShaderResourceView* srv,
               const VisualParams& p);

    ID3D11InputLayout* input_layout() const { return layout_; }

private:
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader*  ps_ = nullptr;
    ID3D11InputLayout*  layout_ = nullptr;
    ID3D11Buffer*       cb_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
};

} // namespace z2z
