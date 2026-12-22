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
