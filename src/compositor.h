#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <unordered_map>
#include <unordered_set>
#include "scene.h"
#include "effect.h"

namespace z2z {

struct Vertex { float x, y, z; float u, v; };

// 分段合成：按 layers 顺序分段，直接在 final_rt 上切换正交/透视矩阵绘制。
// 修正：不建 world_rt/screen_rt 两个中间 RT，天然支持 [3D段A - 2D遮罩 - 3D段B] 穿插。
// 嵌套合成：按 SceneId 缓存离屏 RT，渲染父场景前递归把可见嵌套合成渲染到各自离屏纹理。
class Compositor {
public:
    bool init(ID3D11Device* dev);
    void shutdown();
    void render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                SceneCollection& collection, float width, float height);

private:
    struct NestedRT {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        int w = 0, h = 0;
    };

    void render_scene(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                      Scene& scene, SceneCollection& collection,
                      float width, float height, int depth);
    void ensure_nested_rt(ID3D11Device* dev, SceneId id, int w, int h);
    void release_nested();

    Effect effect_;
    ID3D11Device* dev_ = nullptr;

    ID3D11Buffer* vb2d_ = nullptr;   // 2D 单位四边形（y-down，左上原点）
    ID3D11Buffer* vb3d_ = nullptr;   // 3D 单位四边形（y-up）
    ID3D11Buffer* ib_   = nullptr;   // 共享索引

    ID3D11RasterizerState*   raster_ = nullptr;   // CullMode = NONE（3D 双面可见）
    ID3D11BlendState*        blend_  = nullptr;   // 预乘 Alpha：ONE, INV_SRC_ALPHA
    ID3D11DepthStencilState* depth_  = nullptr;   // 第一版禁用深度（无逐像素遮挡）

    std::unordered_map<SceneId, NestedRT> nested_;          // 嵌套合成离屏 RT 缓存
    std::unordered_set<SceneId> rendered_;                  // 本帧已渲染的嵌套场景（去重）
};

} // namespace z2z
