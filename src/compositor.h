#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include "scene.h"
#include "effect.h"
#include "plugin_manager.h"

namespace z2z {

struct Vertex { float x, y, z; float u, v; };

// 5A：吸管取色期间临时旁路指定图层的指定色度键效果（仅渲染读取，不改场景数据）。
void compositor_set_chroma_bypass(LayerId layer, uint64_t effect_instance);
void compositor_clear_chroma_bypass();

// 分段合成：按 layers 顺序分段，直接在 final_rt 上切换正交/透视矩阵绘制。
// 修正：不建 world_rt/screen_rt 两个中间 RT，天然支持 [3D段A - 2D遮罩 - 3D段B] 穿插。
// 嵌套合成：按 SceneId 缓存离屏 RT，渲染父场景前递归把可见嵌套合成渲染到各自离屏纹理。
class Compositor {
public:
    bool init(ID3D11Device* dev);
    void shutdown();
    void render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                SceneCollection& collection, float width, float height);
    void begin_transition(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                          ID3D11Texture2D* prev_scene_tex, int duration_ms);
    void cancel_transition();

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
    void release_transition_texture();

    // ---- 多趟后处理（Kawase 模糊 / 投影）乒乓 RT ----
    struct PostRT {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
    };
    bool init_post_fx(ID3D11Device* dev);
    void shutdown_post_fx();
    void ensure_post_rt(ID3D11Device* dev, UINT w, UINT h);
    void post_fullscreen_pass(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                              ID3D11PixelShader* ps,
                              ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                              const DirectX::XMFLOAT4& c0, const DirectX::XMFLOAT4& c1,
                              const DirectX::XMFLOAT4& c2, const DirectX::XMFLOAT4& c3,
                              ID3D11SamplerState* sampler,
                              const DirectX::XMFLOAT4& c4 = DirectX::XMFLOAT4(0, 0, 0, 0));
    // 处理带模糊/投影/插件托管 HLSL 的图层（含投影对称留白防截断），返回 true 表示已绘制
    bool draw_layer_posted(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                           Scene& scene, const Layer& l,
                           ID3D11ShaderResourceView* srv, const DirectX::XMMATRIX& viewProj,
                           bool is_2d, const VisualParams& p,
                           float width, float height, const ScreenToWorldZ0& z0,
                           const std::vector<PluginShaderPass>& plugin_passes);
    ID3D11PixelShader* ensure_plugin_shader(const PluginShaderPass& pass);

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

    // 后处理资源
    PostRT post_[3];   // 0=内容 1=乒乓 2=阴影（Kawase 乒乓复用）
    UINT post_w_ = 0, post_h_ = 0;
    ID3D11VertexShader* post_vs_full_ = nullptr;  // 全屏（模糊/阴影生成）
    ID3D11VertexShader* post_vs_quad_ = nullptr;  // 定位四边形（合成回场景）
    ID3D11PixelShader*  post_ps_blit_ = nullptr;
    ID3D11PixelShader*  post_ps_blur_ = nullptr;
    ID3D11PixelShader*  post_ps_shadow_gen_ = nullptr;
    ID3D11PixelShader*  post_ps_shadow_blur_h_ = nullptr;
    ID3D11PixelShader*  post_ps_shadow_blur_v_ = nullptr;
    ID3D11PixelShader*  post_ps_shadow_comp_ = nullptr;
    ID3D11PixelShader*  post_ps_highlight_ = nullptr;   // 鼠标点击圆环
    ID3D11PixelShader*  post_ps_transition_ = nullptr;  // 场景淡入淡出叠画
    ID3D11Buffer*       highlight_cb_ = nullptr;
    ID3D11Buffer*       post_cb_ = nullptr;
    ID3D11SamplerState* post_sampler_ = nullptr;          // 严格 clamp，preserve_edges=true
    ID3D11SamplerState* post_sampler_border_ = nullptr;   // 透明 border，preserve_edges=false
    std::unordered_map<std::string, ID3D11PixelShader*> plugin_shaders_;   // 按 plugin/component 缓存

    // 场景过渡快照（切场景前上一帧）
    ID3D11Texture2D* prev_scene_tex_ = nullptr;
    ID3D11ShaderResourceView* prev_scene_srv_ = nullptr;
    UINT prev_scene_w_ = 0, prev_scene_h_ = 0;
    DXGI_FORMAT prev_scene_format_ = DXGI_FORMAT_UNKNOWN;
    bool transition_active_ = false;
    std::chrono::steady_clock::time_point transition_start_{};
    int transition_ms_ = 0;
};

} // namespace z2z
