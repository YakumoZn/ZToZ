#include "compositor.h"
#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace z2z {

using namespace DirectX;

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

bool Compositor::init(ID3D11Device* dev) {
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

    return true;
}

void Compositor::shutdown() {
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
}

// 3D 段内深度排序：世界空间几何中心（含父级链）→ 视图空间 Z（far→near）
static float layer_view_depth(const Layer& l, const Scene* scene, const XMMATRIX& view, const ScreenToWorldZ0& z0) {
    XMVECTOR c = l.geometry_center_with_parent(scene, z0);
    return XMVectorGetZ(XMVector3TransformCoord(c, view));   // LH：Z 越大越远
}

void Compositor::render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                        Scene& scene, float width, float height) {
    const std::vector<Segment>& segs = scene.segments();

    float clear[4] = {0.10f, 0.10f, 0.13f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear);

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

    // 帧开始：对可见源统一 begin_read（按指针去重，一源多图层只读一次；短超时不卡 60fps）
    std::unordered_map<Z2ZSource*, ID3D11ShaderResourceView*> src_srv;
    std::vector<Z2ZSource*> active_sources;
    for (auto& l : scene.layers()) {
        if (!l->visible || !l->source) continue;
        Z2ZSource* s = l->source.get();
        if (src_srv.find(s) != src_srv.end()) continue;
        ID3D11ShaderResourceView* srv = nullptr;
        bool ok = SUCCEEDED(s->begin_read(srv));
        src_srv[s] = ok ? srv : nullptr;
        active_sources.push_back(s);
    }

    const float aspect = width / height;
    const XMMATRIX ortho = XMMatrixOrthographicOffCenterLH(0, width, height, 0, 0, 1);
    const XMMATRIX view  = scene.camera.view();
    const XMMATRIX viewProj = view * scene.camera.proj(aspect);
    const ScreenToWorldZ0 z0 = reference_z0(width, height);

    effect_.bind(ctx);

    // 画家算法：自底向顶
    for (auto it = segs.rbegin(); it != segs.rend(); ++it) {
        const Segment& seg = *it;

        if (seg.type == Segment::Type::Single2D) {
            auto& l = seg.single;
            ID3D11ShaderResourceView* srv = src_srv[l->source.get()];
            if (!l->visible || !srv) continue;
            ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &offset);
            effect_.apply(ctx, ortho, l->screen_matrix_with_parent(&scene), srv);
            ctx->DrawIndexed(6, 0, 0);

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
                ID3D11ShaderResourceView* srv = src_srv[l->source.get()];
                if (!l->visible || !srv) continue;
                XMMATRIX world = l->world_matrix_with_parent(&scene, z0);
                effect_.apply(ctx, viewProj, world, srv);
                ctx->DrawIndexed(6, 0, 0);
            }
        }
    }

    for (auto* s : active_sources) s->end_read();
}

} // namespace z2z
