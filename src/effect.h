#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>

namespace z2z {

// 默认 effect：World * ViewProj + image 采样。
// 2D 与 3D 共用同一个 effect，只靠 ViewProj/World 两个矩阵区分
// （对应「直接在 final_rt 上切换正交/透视矩阵绘制」的修正）。
class Effect {
public:
    bool init(ID3D11Device* dev);
    void shutdown();

    void bind(ID3D11DeviceContext* ctx);
    void apply(ID3D11DeviceContext* ctx,
               const DirectX::XMMATRIX& viewProj,
               const DirectX::XMMATRIX& world,
               ID3D11ShaderResourceView* srv);

    ID3D11InputLayout* input_layout() const { return layout_; }

private:
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader*  ps_ = nullptr;
    ID3D11InputLayout*  layout_ = nullptr;
    ID3D11Buffer*       cb_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
};

} // namespace z2z
