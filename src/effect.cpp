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
    float3 _pad;
    float4 KeyColor;      // rgb
    float4 ChromaParams;  // similarity, smoothness, spill, _pad
    float4 CropUV;        // cl, ct, cr, cb
}
Texture2D    image : register(t0);
SamplerState imageSampler : register(s0);

struct VSIn {
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float3 RGBToYCbCr(float3 rgb) {
    float y  = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    float cb = dot(rgb, float3(-0.114572, -0.385428, 0.5)) + 0.5;
    float cr = dot(rgb, float3(0.5, -0.454153, -0.045847)) + 0.5;
    return float3(y, cb, cr);
}

VSOut VSMain(VSIn v) {
    VSOut o;
    // 原地裁剪：收缩局部矩形 + UV 同步重映射，未裁区像素纹丝不动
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

    // 0) 源已预乘且未 force_opaque：先还原直通色（供 YCbCr 抠像与正确衰减，避免二次预乘发黑）
    if (SourcePremultiplied != 0 && ForceOpaque == 0)
        color.rgb /= max(color.a, 1e-5);

    // 1) force_opaque（必须在抠像之前，否则 WGC 强制不透明会覆盖抠像）
    if (ForceOpaque != 0) color.a = 1.0;

    // 2) 色度键抠像（YCbCr，BT.709）
    if (ChromaEnabled != 0) {
        float3 ycbcr = RGBToYCbCr(color.rgb);
        float3 kcbcr = RGBToYCbCr(KeyColor.rgb);
        float dist = length(ycbcr.yz - kcbcr.yz);
        float base_mask = saturate((dist - ChromaParams.x) / max(ChromaParams.y, 1e-4));
        color.a *= base_mask;
        // 溢色抑制：靠近 key 去绿（向灰度混合），远离 key 保留原色
        float spill_val = pow(saturate((dist - ChromaParams.x) / max(ChromaParams.z, 1e-4)), 1.5);
        float luma = dot(color.rgb, float3(0.299, 0.587, 0.114));
        color.rgb = lerp(luma.xxx, color.rgb, spill_val);
    }

    // 3) 不透明度
    color.a *= saturate(Opacity);

    // 4) 统一预乘输出（BlendState = ONE, INV_SRC_ALPHA）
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
    float pad[3];                     // 12
    DirectX::XMFLOAT4 KeyColor;       // 16
    DirectX::XMFLOAT4 ChromaParams;   // 16
    DirectX::XMFLOAT4 CropUV;         // 16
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
    ctx->PSSetConstantBuffers(0, 1, &cb_);   // PS 也读 PerObject（Opacity/Chroma/ForceOpaque）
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
    cb.KeyColor = DirectX::XMFLOAT4(p.key_color[0], p.key_color[1], p.key_color[2], 0.0f);
    cb.ChromaParams = DirectX::XMFLOAT4(p.similarity, p.smoothness, p.spill, 0.0f);
    cb.CropUV = DirectX::XMFLOAT4(p.crop_left, p.crop_top, p.crop_right, p.crop_bottom);
    ctx->UpdateSubresource(cb_, 0, nullptr, &cb, 0, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
}

} // namespace z2z
