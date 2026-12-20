#include "compositor.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include "window_capture.h"
#include "game_capture.h"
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

// 从图层构建单 Pass 视觉滤镜参数（裁剪/色度键从效果栈换算，归一化含 >=1px 保护）
static VisualParams make_visual_params(const std::shared_ptr<Layer>& l, bool y_flip) {
    VisualParams p;
    p.opacity = l->opacity < 0.0f ? 0.0f : (l->opacity > 1.0f ? 1.0f : l->opacity);
    float cl, cr, ct, cb; l->crop_normalized(cl, cr, ct, cb);
    p.crop_left = cl; p.crop_right = cr; p.crop_top = ct; p.crop_bottom = cb;
    p.force_opaque = (l->is_window && !l->window_props.allow_transparency) ||
                     (l->is_game && !l->game_props.allow_transparency);
    // 源 Alpha 格式：image/text/solid/browser/media/comp 均已预乘；window/game 为直通（force_opaque）
    p.source_premultiplied = !(l->is_window || l->is_game);
    // 遍历效果栈，委托各 handler 写入视觉参数（apply_visual）
    for (auto& fx : l->effects) {
        if (!fx.enabled) continue;
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (h) h->apply_visual(*l, fx, p);
    }
    p.y_flip = y_flip;
    return p;
}

bool Compositor::init(ID3D11Device* dev) {
    dev_ = dev;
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
    release_nested();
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
    dev_  = nullptr;
}

void Compositor::release_nested() {
    for (auto& kv : nested_) {
        if (kv.second.srv) kv.second.srv->Release();
        if (kv.second.rtv) kv.second.rtv->Release();
        if (kv.second.tex) kv.second.tex->Release();
    }
    nested_.clear();
}

void Compositor::ensure_nested_rt(ID3D11Device* dev, SceneId id, int w, int h) {
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    auto it = nested_.find(id);
    if (it != nested_.end() && it->second.w == w && it->second.h == h && it->second.srv)
        return;
    if (it != nested_.end()) {
        if (it->second.srv) it->second.srv->Release();
        if (it->second.rtv) it->second.rtv->Release();
        if (it->second.tex) it->second.tex->Release();
        nested_.erase(it);
    }

    NestedRT rt;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &rt.tex))) {
        dev->CreateRenderTargetView(rt.tex, nullptr, &rt.rtv);
        dev->CreateShaderResourceView(rt.tex, nullptr, &rt.srv);
    }
    rt.w = w; rt.h = h;
    nested_[id] = rt;
}

// 3D 段内深度排序：世界空间几何中心（含父级链）→ 视图空间 Z（far→near）
static float layer_view_depth(const Layer& l, const Scene* scene, const XMMATRIX& view, const ScreenToWorldZ0& z0) {
    XMVECTOR c = l.geometry_center_with_parent(scene, z0);
    return XMVectorGetZ(XMVector3TransformCoord(c, view));   // LH：Z 越大越远
}

void Compositor::render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                        SceneCollection& collection, float width, float height) {
    Scene* scene = collection.active();
    if (!scene) return;
    rendered_.clear();
    render_scene(ctx, rtv, *scene, collection, width, height, 0);
}

void Compositor::render_scene(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                              Scene& scene, SceneCollection& collection,
                              float width, float height, int depth) {
    const std::vector<Segment>& segs = scene.segments();

    ctx->ClearRenderTargetView(rtv, scene.bg_color);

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

    const ScreenToWorldZ0 z0 = reference_z0(width, height);

    // 帧开始：解析可见源/嵌套合成的 SRV（按源指针去重；嵌套合成递归渲染到各自离屏 RT）
    std::unordered_map<Z2ZSource*, ID3D11ShaderResourceView*> src_srv;
    std::unordered_map<LayerId, ID3D11ShaderResourceView*> comp_srv;
    std::vector<Z2ZSource*> active_sources;
    for (auto& l : scene.layers()) {
        if (!l->visible) continue;
        if (l->is_comp) {
            if (l->nested_scene_id == 0 || depth >= kMaxNestDepth) continue;
            Scene* target = collection.find_scene(l->nested_scene_id);
            if (!target || target->width <= 0 || target->height <= 0) continue;
            if (rendered_.find(l->nested_scene_id) == rendered_.end()) {
                ensure_nested_rt(dev_, l->nested_scene_id, target->width, target->height);
                auto& n = nested_[l->nested_scene_id];
                if (n.rtv) {
                    render_scene(ctx, n.rtv, *target, collection,
                                 (float)target->width, (float)target->height, depth + 1);
                    rendered_.insert(l->nested_scene_id);
                }
            }
            auto it = nested_.find(l->nested_scene_id);
            comp_srv[l->id] = (it != nested_.end()) ? it->second.srv : nullptr;
        } else if (l->source) {
            if (l->is_solid)
                static_cast<SolidColorSource*>(l->source.get())->ensure_updated(ctx, l->solid_color);
            else if (l->is_text) {
                auto* ts = static_cast<TextSource*>(l->source.get());
                ts->ensure_updated(ctx, l->text_props);
                if (ts->width > 0 && ts->height > 0) {
                    if (l->text_props.custom_extents) {
                        // 自定义文本区：图层尺寸跟随 extents
                        l->w = (float)l->text_props.extents_w;
                        l->h = (float)l->text_props.extents_h;
                    } else if (!l->is_3d) {
                        // 自适应：2D 同步为纹理自然像素尺寸
                        l->w = (float)ts->width;
                        l->h = (float)ts->height;
                    } else {
                        // 3D：保持像素密度与正确宽高比
                        l->scale.x = (float)ts->width * z0.units_per_pixel_x;
                        l->scale.y = (float)ts->height * z0.units_per_pixel_y;
                    }
                }
            }
            else if (l->is_media) {
                auto* ms = static_cast<MediaSource*>(l->source.get());
                ms->apply_props(l->media_props);
                ms->present(ctx);
            }
            else if (l->is_browser) {
                auto* bs = static_cast<BrowserSource*>(l->source.get());
                bs->apply_props(l->browser_props);
                bs->present(ctx);
            }
            else if (l->is_window) {
                auto* ws = static_cast<WindowCaptureSource*>(l->source.get());
                ws->apply_props(l->window_props);
            }
            else if (l->is_game) {
                auto* gs = static_cast<GameCaptureSource*>(l->source.get());
                gs->apply_props(l->game_props);
            }
            Z2ZSource* s = l->source.get();
            if (src_srv.find(s) != src_srv.end()) continue;
            ID3D11ShaderResourceView* srv = nullptr;
            bool ok = SUCCEEDED(s->begin_read(srv));
            src_srv[s] = ok ? srv : nullptr;
            active_sources.push_back(s);
        }
    }

    // 嵌套递归渲染会切换 RT/视口，绘制本场景前必须恢复
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);

    const float aspect = width / height;
    const XMMATRIX ortho = XMMatrixOrthographicOffCenterLH(0, width, height, 0, 0, 1);
    const XMMATRIX view  = scene.camera.view_with_parent(&scene, z0);
    const XMMATRIX viewProj = view * scene.camera.proj(aspect);

    effect_.bind(ctx);

    // 画家算法：自底向顶
    for (auto it = segs.rbegin(); it != segs.rend(); ++it) {
        const Segment& seg = *it;

        if (seg.type == Segment::Type::Single2D) {
            auto& l = seg.single;
            ID3D11ShaderResourceView* srv = l->is_comp ? comp_srv[l->id] : src_srv[l->source.get()];
            if (!l->visible || !srv) continue;
            ctx->IASetVertexBuffers(0, 1, &vb2d_, &stride, &offset);
            effect_.apply(ctx, ortho, l->screen_matrix_with_parent(&scene), srv, make_visual_params(l, false));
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
                ID3D11ShaderResourceView* srv = l->is_comp ? comp_srv[l->id] : src_srv[l->source.get()];
                if (!l->visible || !srv) continue;
                XMMATRIX world = l->world_matrix_with_parent(&scene, z0);
                effect_.apply(ctx, viewProj, world, srv, make_visual_params(l, true));
                ctx->DrawIndexed(6, 0, 0);
            }
        }
    }

    for (auto* s : active_sources) s->end_read();
}

} // namespace z2z
