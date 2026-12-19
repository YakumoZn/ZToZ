#include "effect.h"
#include <d3dcompiler.h>
#include <cstring>
#pragma comment(lib, "d3dcompiler.lib")

namespace z2z {

// 行向量约定：row_major + mul(v, M)，与 DirectXMath 直接一致，无需 transpose。
// PS 输出沿用 预乘 Alpha（见 Compositor 的 BlendState）。
static const char* kHLSL = R"(
cbuffer PerObject : register(b0) {
    row_major float4x4 ViewProj;
    row_major float4x4 World;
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

VSOut VSMain(VSIn v) {
    VSOut o;
    o.pos = mul(mul(float4(v.pos, 1.0), World), ViewProj);
    o.uv  = v.uv;
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET {
    return image.Sample(imageSampler, i.uv);
}
)";

// 与 HLSL 的 row_major float4x4 逐位对应
struct alignas(16) PerObjectCB {
    DirectX::XMMATRIX ViewProj;
    DirectX::XMMATRIX World;
};

bool Effect::init(ID3D11Device* dev) {
    ID3DBlob* vsBlob = nullptr, * psBlob = nullptr, * err = nullptr;

    HRESULT hr = D3DCompile(kHLSL, strlen(kHLSL), nullptr, nullptr, nullptr,
                            "VSMain", "vs_4_0", 0, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        if (err) { OutputDebugStringA((const char*)err->GetBufferPointer()); err->Release(); }
        return false;
    }
    hr = D3DCompile(kHLSL, strlen(kHLSL), nullptr, nullptr, nullptr,
                    "PSMain", "ps_4_0", 0, 0, &psBlob, &err);
    if (FAILED(hr)) {
        if (err) { OutputDebugStringA((const char*)err->GetBufferPointer()); err->Release(); }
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
    ctx->PSSetSamplers(0, 1, &sampler_);
}

void Effect::apply(ID3D11DeviceContext* ctx,
                   const DirectX::XMMATRIX& viewProj,
                   const DirectX::XMMATRIX& world,
                   ID3D11ShaderResourceView* srv) {
    PerObjectCB cb;
    cb.ViewProj = viewProj;
    cb.World = world;
    ctx->UpdateSubresource(cb_, 0, nullptr, &cb, 0, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
}

} // namespace z2z
