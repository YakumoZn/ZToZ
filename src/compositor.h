#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include "scene.h"
#include "effect.h"

namespace z2z {

struct Vertex { float x, y, z; float u, v; };

// 分段合成：按 layers 顺序分段，直接在 final_rt 上切换正交/透视矩阵绘制。
// 修正：不建 world_rt/screen_rt 两个中间 RT，天然支持 [3D段A - 2D遮罩 - 3D段B] 穿插。
class Compositor {
public:
    bool init(ID3D11Device* dev);
    void shutdown();
    void render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                Scene& scene, float width, float height);

private:
    Effect effect_;

    ID3D11Buffer* vb2d_ = nullptr;   // 2D 单位四边形（y-down，左上原点）
    ID3D11Buffer* vb3d_ = nullptr;   // 3D 单位四边形（y-up）
    ID3D11Buffer* ib_   = nullptr;   // 共享索引

    ID3D11RasterizerState*   raster_ = nullptr;   // CullMode = NONE（3D 双面可见）
    ID3D11BlendState*        blend_  = nullptr;   // 预乘 Alpha：ONE, INV_SRC_ALPHA
    ID3D11DepthStencilState* depth_  = nullptr;   // 第一版禁用深度（无逐像素遮挡）
};

} // namespace z2z
