#include "effect.h"
#include <d3dcompiler.h>
#include <cstring>
#include <cstdio>
#pragma comment(lib, "d3dcompiler.lib")

namespace z2z {

// 行向量约定：row_major + mul(v, M)，与 DirectXMath 直接一致。
// BlendState 为预乘 Alpha（ONE, INV_SRC_ALPHA）。
static const char* kHLSL = R"(
cbuffer PerObject : register(b0) {
    row_major float4x4 ViewProj;
    row_major float4x4 World;
    int ForceOpaque;
    int ChromaEnabled;
    int SourcePremultiplied;
    int YFlip;
    float Opacity;
    int ColorEnabled;
    int RoundedEnabled;
    float _pad0;
    float4 KeyColor;
    float4 ChromaParams;
    float4 CropUV;
    float4 ColorCorrection;
    float4 ColorParams2;
    float4 RoundedParams;
    float4 BorderColor;
    float4 RectSize;
    int MaskEnabled;
    int MaskShape;
    int MaskInvert;
    float _pad1;
    float4 MaskParams;
    float4 MaskOffset;
}
Texture2D    image : register(t0);
SamplerState imageSampler : register(s0);

struct VSIn { float3 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

float3 RGBToYCbCr(float3 rgb) {
    float y  = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    float cb = dot(rgb, float3(-0.114572, -0.385428, 0.5)) + 0.5;
    float cr = dot(rgb, float3(0.5, -0.454153, -0.045847)) + 0.5;
    return float3(y, cb, cr);
}
float3 apply_hue(float3 c, float ang) {
    float co = cos(ang), si = sin(ang);
    float3x3 m = float3x3(
        0.299 + 0.701*co + 0.168*si, 0.587 - 0.587*co + 0.330*si, 0.114 - 0.114*co - 0.497*si,
        0.299 - 0.299*co - 0.328*si, 0.587 + 0.413*co + 0.035*si, 0.114 - 0.114*co + 0.292*si,
        0.299 - 0.300*co + 1.250*si, 0.587 - 0.588*co - 1.050*si, 0.114 + 0.886*co - 0.203*si);
    return mul(m, c);
}

VSOut VSMain(VSIn v) {
    VSOut o;
    float2 p;
    p.x = lerp(CropUV.x - 0.5, 0.5 - CropUV.z, v.uv.x);
    if (YFlip != 0) p.y = lerp(0.5 - CropUV.y, CropUV.w - 0.5, v.uv.y);
    else            p.y = lerp(CropUV.y - 0.5, 0.5 - CropUV.w, v.uv.y);
    o.pos = mul(mul(float4(p, 0.0, 1.0), World), ViewProj);
    o.uv.x = lerp(CropUV.x, 1.0 - CropUV.z, v.uv.x);
    o.uv.y = lerp(CropUV.y, 1.0 - CropUV.w, v.uv.y);
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET {
    float4 color = image.Sample(imageSampler, i.uv);

    if (SourcePremultiplied != 0 && ForceOpaque == 0)
        color.rgb /= max(color.a, 1e-5);
    if (ForceOpaque != 0) color.a = 1.0;

    if (ChromaEnabled != 0) {
        float3 ycbcr = RGBToYCbCr(color.rgb);
        float3 kcbcr = RGBToYCbCr(KeyColor.rgb);
        float dist = length(ycbcr.yz - kcbcr.yz);
        float base_mask = saturate((dist - ChromaParams.x) / max(ChromaParams.y, 1e-4));
        color.a *= base_mask;
        float spill_val = pow(saturate((dist - ChromaParams.x) / max(ChromaParams.z, 1e-4)), 1.5);
        float luma = dot(color.rgb, float3(0.299, 0.587, 0.114));
        color.rgb = lerp(luma.xxx, color.rgb, spill_val);
    }

    if (ColorEnabled != 0) {
        float g = clamp(ColorCorrection.x, 0.1, 3.0);
        color.rgb = pow(max(color.rgb, 0.0), 1.0 / g);
        float ct = ColorCorrection.y;
        color.rgb = (color.rgb - 0.5) * (1.0 + ct) + 0.5;
        color.rgb += ColorCorrection.z;
        float sat = ColorCorrection.w;
        float luma = dot(color.rgb, float3(0.299, 0.587, 0.114));
        color.rgb = lerp(luma.xxx, color.rgb, 1.0 + sat);
        color.rgb = apply_hue(color.rgb, radians(ColorParams2.x));
        color.rgb = clamp(color.rgb, 0.0, 1.0);
    }

    if (RoundedEnabled != 0) {
        float rw = max(RectSize.x, 1.0), rh = max(RectSize.y, 1.0);
        float radius = min(RoundedParams.x, min(rw, rh) * 0.5);
        float feather = max(RoundedParams.y, 1e-4);   // 0 羽化退化为硬边，避免 smoothstep 等边界退化
        float border = max(RoundedParams.z, 0.0);
        float2 p = i.uv * float2(rw, rh);
        float2 half = float2(rw, rh) * 0.5;
        float2 q = abs(p - half) - (half - radius);
        float dist = length(max(q, 0.0)) - radius + min(max(q.x, q.y), 0.0);
        float mask = 1.0 - smoothstep(-feather, feather, dist);
        if (border > 0.0) {
            float inner = 1.0 - smoothstep(-feather, feather, dist - border);
            float band = mask * (1.0 - inner);
            color.rgb = lerp(color.rgb, BorderColor.rgb, band * BorderColor.a);
        }
        color.a *= mask;
    }

    if (MaskEnabled != 0) {
        float rw = max(RectSize.x, 1.0), rh = max(RectSize.y, 1.0);
        float2 p = (i.uv - 0.5) * float2(rw, rh);
        p -= float2(MaskOffset.x * rw, MaskOffset.y * rh);
        float hw = max(rw * 0.5 * MaskParams.z, 1e-4);   // 缩放参数为 0/负时仍保持有限 SDF
        float hh = max(rh * 0.5 * MaskParams.w, 1e-4);
        float dist;
        if (MaskShape == 0) {
            dist = -1e6;
        } else if (MaskShape == 1) {
            float2 q = p / float2(hw, hh);
            dist = (length(q) - 1.0) * min(hw, hh);
        } else if (MaskShape == 2) {
            float rad = MaskParams.y * min(rw, rh);
            float2 half = float2(hw, hh);
            float2 q = abs(p) - (half - rad);
            dist = length(max(q, 0.0)) - rad + min(max(q.x, q.y), 0.0);
        } else {
            float2 q = abs(p) / float2(hw, hh);
            dist = (q.x + q.y - 1.0) * min(hw, hh);
        }
        float fp = max(MaskParams.x * min(rw, rh), 1e-4);
        float m = 1.0 - smoothstep(-fp, fp, dist);
        if (MaskInvert != 0) m = 1.0 - m;
        color *= m;
    }

    color.a *= saturate(Opacity);
    color.rgb *= color.a;
    return color;
}
)";

// 与 HLSL 的 row_major float4x4 逐位对应（16 字节对齐）
struct alignas(16) PerObjectCB {
    DirectX::XMMATRIX ViewProj;       // 64
    DirectX::XMMATRIX World;          // 64
    int ForceOpaque;                  // 4
    int ChromaEnabled;                // 4
    int SourcePremultiplied;          // 4
    int YFlip;                        // 4
    float Opacity;                    // 4
    int ColorEnabled;                 // 4
    int RoundedEnabled;               // 4
    float pad0;                       // 4
    DirectX::XMFLOAT4 KeyColor;       // 16
    DirectX::XMFLOAT4 ChromaParams;   // 16
    DirectX::XMFLOAT4 CropUV;         // 16
    DirectX::XMFLOAT4 ColorCorrection;// 16
    DirectX::XMFLOAT4 ColorParams2;   // 16
    DirectX::XMFLOAT4 RoundedParams;  // 16
    DirectX::XMFLOAT4 BorderColor;    // 16
    DirectX::XMFLOAT4 RectSize;       // 16
    int MaskEnabled;                  // 4
    int MaskShape;                    // 4
    int MaskInvert;                   // 4
    float pad1;                       // 4
    DirectX::XMFLOAT4 MaskParams;     // 16
    DirectX::XMFLOAT4 MaskOffset;     // 16
};
static_assert(sizeof(PerObjectCB) % 16 == 0, "PerObjectCB must be 16-byte aligned");

bool Effect::init(ID3D11Device* dev) {
    ID3DBlob* vsBlob = nullptr, * psBlob = nullptr, * err = nullptr;

    HRESULT hr = D3DCompile(kHLSL, strlen(kHLSL), nullptr, nullptr, nullptr,
                            "VSMain", "vs_4_0", 0, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        if (err) {
            const char* msg = (const char*)err->GetBufferPointer();
            OutputDebugStringA(msg);
            std::fprintf(stderr, "[effect] VSMain compile failed (hr=0x%08X):\n%s\n", (unsigned)hr, msg);
            err->Release();
        }
        return false;
    }
    hr = D3DCompile(kHLSL, strlen(kHLSL), nullptr, nullptr, nullptr,
                    "PSMain", "ps_4_0", 0, 0, &psBlob, &err);
    if (FAILED(hr)) {
        if (err) {
            const char* msg = (const char*)err->GetBufferPointer();
            OutputDebugStringA(msg);
            std::fprintf(stderr, "[effect] PSMain compile failed (hr=0x%08X):\n%s\n", (unsigned)hr, msg);
            err->Release();
        }
        vsBlob->Release();
        return false;
    }

    dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_);
    dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_);

    D3D11_INPUT_ELEMENT_DESC desc[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    dev->CreateInputLayout(desc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &layout_);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(PerObjectCB);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&bd, nullptr, &cb_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    dev->CreateSamplerState(&sd, &sampler_);

    vsBlob->Release(); psBlob->Release();
    return true;
}

void Effect::shutdown() {
    if (sampler_) sampler_->Release();
    if (cb_) cb_->Release();
    if (layout_) layout_->Release();
    if (ps_) ps_->Release();
    if (vs_) vs_->Release();
    sampler_ = nullptr;
    cb_ = nullptr;
    layout_ = nullptr;
    ps_ = nullptr;
    vs_ = nullptr;
}

void Effect::bind(ID3D11DeviceContext* ctx) {
    ctx->VSSetShader(vs_, nullptr, 0);
    ctx->PSSetShader(ps_, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb_);
    ctx->PSSetConstantBuffers(0, 1, &cb_);
    ctx->PSSetSamplers(0, 1, &sampler_);
}

void Effect::apply(ID3D11DeviceContext* ctx,
                   const DirectX::XMMATRIX& viewProj,
                   const DirectX::XMMATRIX& world,
                   ID3D11ShaderResourceView* srv,
                   const VisualParams& p) {
    PerObjectCB cb;
    cb.ViewProj = viewProj;
    cb.World = world;
    cb.ForceOpaque = p.force_opaque ? 1 : 0;
    cb.ChromaEnabled = p.chroma_enabled ? 1 : 0;
    cb.SourcePremultiplied = p.source_premultiplied ? 1 : 0;
    cb.YFlip = p.y_flip ? 1 : 0;
    cb.Opacity = p.opacity;
    cb.ColorEnabled = p.color_enabled ? 1 : 0;
    cb.RoundedEnabled = p.rounded_enabled ? 1 : 0;
    cb.KeyColor = DirectX::XMFLOAT4(p.key_color[0], p.key_color[1], p.key_color[2], 0.0f);
    cb.ChromaParams = DirectX::XMFLOAT4(p.similarity, p.smoothness, p.spill, 0.0f);
    cb.CropUV = DirectX::XMFLOAT4(p.crop_left, p.crop_top, p.crop_right, p.crop_bottom);
    cb.ColorCorrection = DirectX::XMFLOAT4(p.gamma, p.contrast, p.brightness, p.saturation);
    cb.ColorParams2 = DirectX::XMFLOAT4(p.hue_shift, 0.0f, 0.0f, 0.0f);
    cb.RoundedParams = DirectX::XMFLOAT4(p.radius_px, p.feather_px, p.border_width_px, 0.0f);
    cb.BorderColor = DirectX::XMFLOAT4(p.border_color[0], p.border_color[1], p.border_color[2], p.border_color[3]);
    cb.RectSize = DirectX::XMFLOAT4(p.rect_size[0], p.rect_size[1], 0.0f, 0.0f);
    cb.MaskEnabled = p.mask_enabled ? 1 : 0;
    cb.MaskShape = p.mask_shape;
    cb.MaskInvert = p.mask_invert ? 1 : 0;
    cb.pad1 = 0.0f;
    cb.MaskParams = DirectX::XMFLOAT4(p.mask_feather, p.mask_corner_radius, p.mask_scale_x, p.mask_scale_y);
    cb.MaskOffset = DirectX::XMFLOAT4(p.mask_offset_x, p.mask_offset_y, 0.0f, 0.0f);
    ctx->UpdateSubresource(cb_, 0, nullptr, &cb, 0, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
}

} // namespace z2z
