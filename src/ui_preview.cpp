#include "ui_internal.h"
#include "compositor.h"
#include "imgui.h"
#include <chrono>

namespace z2z {

using namespace DirectX;

namespace {

struct CamPresetDef { float yaw_deg; float pitch_deg; float dist; };
const CamPresetDef kCamPresets[5] = {
    {  0.0f,   0.0f, 5.0f },
    {-35.0f,  20.0f, 5.5f },
    { 35.0f,  20.0f, 5.5f },
    {  0.0f,  85.0f, 5.5f },
    {  0.0f, -18.0f, 5.5f },
};

struct CamPresetAnim {
    bool active = false;
    SceneId scene = 0;
    std::chrono::steady_clock::time_point start{};
    float yaw0 = 0, yaw1 = 0;
    float pitch0 = 0, pitch1 = 0;
    float dist0 = 5, dist1 = 5;
    float fov0 = 60, fov1 = 60;
    XMFLOAT3 target0{0, 0, 0}, target1{0, 0, 0};
};

CamPresetAnim s_cam_anim;
int s_cam_preset_idx = -1;
SceneId s_cam_scene = 0;

void start_cam_preset(const Scene& scene, int idx) {
    if (idx < 0 || idx >= 5) return;
    const XMFLOAT3 pos = scene.camera.position;
    const XMFLOAT3 tgt = scene.camera.target;
    XMVECTOR o = XMLoadFloat3(&pos) - XMLoadFloat3(&tgt);
    float dist = XMVectorGetX(XMVector3Length(o));
    if (dist < 0.01f) { dist = 5.0f; o = XMVectorSet(0.0f, 0.0f, -5.0f, 0.0f); }
    const float yaw0 = atan2f(XMVectorGetX(o), -XMVectorGetZ(o));
    float py = XMVectorGetY(o) / dist;
    if (py < -1.0f) py = -1.0f;
    if (py > 1.0f) py = 1.0f;
    const float pitch0 = asinf(py);
    const float yaw1 = XMConvertToRadians(kCamPresets[idx].yaw_deg);

    s_cam_anim.active = true;
    s_cam_anim.scene = scene.id;
    s_cam_anim.start = std::chrono::steady_clock::now();
    s_cam_anim.yaw0 = yaw0;
    s_cam_anim.yaw1 = yaw0 + atan2f(sinf(yaw1 - yaw0), cosf(yaw1 - yaw0));
    s_cam_anim.pitch0 = pitch0;
    s_cam_anim.pitch1 = XMConvertToRadians(kCamPresets[idx].pitch_deg);
    s_cam_anim.dist0 = dist;
    s_cam_anim.dist1 = kCamPresets[idx].dist;
    s_cam_anim.fov0 = scene.camera.fov_deg;
    s_cam_anim.fov1 = 60.0f;
    s_cam_anim.target0 = tgt;
    s_cam_anim.target1 = XMFLOAT3{0.0f, 0.0f, 0.0f};
}

} // namespace

static float layer_view_z(const Layer& l, const Scene* scene, const XMMATRIX& view, const ScreenToWorldZ0& z0) {
    XMVECTOR c = l.geometry_center_with_parent(scene, z0);
    return XMVectorGetZ(XMVector3TransformCoord(c, view));
}

static void make_pick_ray(const SceneCamera& cam, float aspect, float ndc_x, float ndc_y,
                          XMVECTOR& origin, XMVECTOR& dir) {
    XMMATRIX invVP = XMMatrixInverse(nullptr, cam.view_proj(aspect));
    XMVECTOR pf = XMVectorSet(ndc_x, ndc_y, 1.0f, 1.0f);
    XMVECTOR wf = XMVector4Transform(pf, invVP);
    XMVECTOR far_world = wf / XMVectorGetW(wf);
    origin = XMLoadFloat3(&cam.position);
    dir = XMVector3Normalize(far_world - origin);
}

static XMVECTOR ray_plane_intersect(XMVECTOR origin, XMVECTOR dir,
                                    XMVECTOR plane_point, XMVECTOR plane_normal) {
    float denom = XMVectorGetX(XMVector3Dot(dir, plane_normal));
    if (denom > -1e-6f && denom < 1e-6f) return plane_point;
    float t = XMVectorGetX(XMVector3Dot(plane_point - origin, plane_normal)) / denom;
    return origin + dir * t;
}

// 严格按渲染逆序命中测试：scene.segments() 顶→底，Group3D 段内近→远
static Layer* pick_layer(Scene& scene, float cx, float cy, float ndc_x, float ndc_y,
                         const SceneCamera& cam, float aspect, const ScreenToWorldZ0& z0) {
    XMVECTOR origin, dir;
    make_pick_ray(cam, aspect, ndc_x, ndc_y, origin, dir);
    XMMATRIX view = cam.view();

    const auto& segs = scene.segments();
    for (const auto& seg : segs) {
        if (seg.type == Segment::Type::Single2D) {
            Layer* l = seg.single.get();
            if (!l->visible || l->locked || (!l->source && !l->is_comp)) continue;
            XMMATRIX inv = XMMatrixInverse(nullptr, l->screen_matrix_with_parent(&scene));
            XMVECTOR local = XMVector3TransformCoord(XMVectorSet(cx, cy, 0, 1), inv);
            float lx = XMVectorGetX(local), ly = XMVectorGetY(local);
            if (l->local_inside(lx, ly)) return l;
        } else {
            auto group = seg.group;
            std::sort(group.begin(), group.end(),
                [&](const std::shared_ptr<Layer>& a, const std::shared_ptr<Layer>& b) {
                    return layer_view_z(*a, &scene, view, z0) < layer_view_z(*b, &scene, view, z0);
                });
            for (auto& l : group) {
                if (!l->visible || l->locked || (!l->source && !l->is_comp)) continue;
                XMMATRIX world = l->world_matrix_with_parent(&scene, z0);
                XMMATRIX invW = XMMatrixInverse(nullptr, world);
                XMVECTOR lo = XMVector3TransformCoord(origin, invW);
                XMVECTOR ld = XMVector3TransformNormal(dir, invW);
                float dz = XMVectorGetZ(ld);
                if (dz > -1e-6f && dz < 1e-6f) continue;
                float t = -XMVectorGetZ(lo) / dz;
                if (t < 0) continue;
                XMVECTOR hit = lo + ld * t;
                float lx = XMVectorGetX(hit), ly = XMVectorGetY(hit);
                if (l->local_inside(lx, ly)) return l.get();
            }
        }
    }
    return nullptr;
}

// 空对象命中：点击锚点附近（约 12px 半径）即可选中/拖拽
static Layer* pick_null(Scene& scene, float cx, float cy, const SceneCamera& cam, float aspect,
                        const ScreenToWorldZ0& z0, int canvas_w, int canvas_h) {
    for (auto& l : scene.layers()) {
        if (!l->is_null || !l->visible || l->locked) continue;
        float ax, ay;
        if (!l->is_3d) {
            XMVECTOR p = XMVector3TransformCoord(XMVectorSet(0, 0, 0, 1), l->screen_matrix_with_parent(&scene));
            ax = XMVectorGetX(p); ay = XMVectorGetY(p);
        } else {
            XMVECTOR c = l->geometry_center_with_parent(&scene, z0);
            XMVECTOR clip = XMVector4Transform(c, cam.view_proj(aspect));
            float w = XMVectorGetW(clip);
            if (w < 1e-6f) continue;
            float nx = XMVectorGetX(clip) / w;
            float ny = XMVectorGetY(clip) / w;
            ax = (nx * 0.5f + 0.5f) * canvas_w;
            ay = (1.0f - (ny * 0.5f + 0.5f)) * canvas_h;
        }
        float dx = ax - cx, dy = ay - cy;
        if (dx * dx + dy * dy <= 144.0f) return l.get();
    }
    return nullptr;
}

static void draw_layer_outline(Layer* l, const Scene* scene, const SceneCamera& cam, float aspect,
                               const ScreenToWorldZ0& z0, const ImVec2& img_min, const ImVec2& img_size,
                               int canvas_w, int canvas_h) {
    DirectX::XMFLOAT2 corners[4];
    l->cropped_corners(corners);
    ImVec2 pts[4];
    for (int i = 0; i < 4; ++i) {
        float sx, sy;
        if (!l->is_3d) {
            XMVECTOR p = XMVector3TransformCoord(XMVectorSet(corners[i].x, corners[i].y, 0, 1), l->screen_matrix_with_parent(scene));
            float cx = XMVectorGetX(p), cy = XMVectorGetY(p);
            sx = img_min.x + cx / canvas_w * img_size.x;
            sy = img_min.y + cy / canvas_h * img_size.y;
        } else {
            XMMATRIX wvp = l->world_matrix_with_parent(scene, z0) * cam.view_proj(aspect);
            XMVECTOR clip = XMVector4Transform(XMVectorSet(corners[i].x, corners[i].y, 0, 1), wvp);
            float w = XMVectorGetW(clip);
            if (w > -1e-6f && w < 1e-6f) { pts[i] = img_min; continue; }
            float nx = XMVectorGetX(clip) / w;
            float ny = XMVectorGetY(clip) / w;
            sx = img_min.x + (nx * 0.5f + 0.5f) * img_size.x;
            sy = img_min.y + (1.0f - (ny * 0.5f + 0.5f)) * img_size.y;
        }
        pts[i] = ImVec2(sx, sy);
    }
    ImGui::GetWindowDrawList()->AddQuad(pts[0], pts[1], pts[2], pts[3], IM_COL32(255, 200, 40, 255), 2.0f);
}

// 空对象标记：在锚点位置画十字准星 + 小方框（仅 UI 覆盖层，净画面/录屏不可见）
static void draw_null_marker(Layer* l, const Scene* scene, const SceneCamera& cam, float aspect,
                             const ScreenToWorldZ0& z0, const ImVec2& img_min, const ImVec2& img_size,
                             int canvas_w, int canvas_h) {
    ImVec2 pt;
    if (!l->is_3d) {
        XMVECTOR p = XMVector3TransformCoord(XMVectorSet(0, 0, 0, 1), l->screen_matrix_with_parent(scene));
        float cx = XMVectorGetX(p), cy = XMVectorGetY(p);
        pt = ImVec2(img_min.x + cx / canvas_w * img_size.x, img_min.y + cy / canvas_h * img_size.y);
    } else {
        XMVECTOR c = l->geometry_center_with_parent(scene, z0);
        XMVECTOR clip = XMVector4Transform(c, cam.view_proj(aspect));
        float w = XMVectorGetW(clip);
        if (w > -1e-6f && w < 1e-6f) return;
        float nx = XMVectorGetX(clip) / w;
        float ny = XMVectorGetY(clip) / w;
        pt = ImVec2(img_min.x + (nx * 0.5f + 0.5f) * img_size.x,
                    img_min.y + (1.0f - (ny * 0.5f + 0.5f)) * img_size.y);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 col = IM_COL32(255, 120, 220, 255);   // 品红色，与普通高亮区分
    float s = 7.0f;
    dl->AddLine(ImVec2(pt.x - s, pt.y), ImVec2(pt.x + s, pt.y), col, 2.0f);
    dl->AddLine(ImVec2(pt.x, pt.y - s), ImVec2(pt.x, pt.y + s), col, 2.0f);
    dl->AddRect(ImVec2(pt.x - 3.0f, pt.y - 3.0f), ImVec2(pt.x + 3.0f, pt.y + 3.0f), col, 1.0f);
}

// 3D 音频图层标记：青色圆 + 声波弧线（仅 UI 覆盖层，净画面/录屏不可见）
static void draw_audio_marker(Layer* l, const Scene* scene, const SceneCamera& cam, float aspect,
                              const ScreenToWorldZ0& z0, const ImVec2& img_min, const ImVec2& img_size,
                              int canvas_w, int canvas_h) {
    if (!l->is_3d) return;
    XMVECTOR c = l->geometry_center_with_parent(scene, z0);
    XMVECTOR clip = XMVector4Transform(c, cam.view_proj(aspect));
    float w = XMVectorGetW(clip);
    if (w > -1e-6f && w < 1e-6f) return;
    float nx = XMVectorGetX(clip) / w, ny = XMVectorGetY(clip) / w;
    ImVec2 pt(img_min.x + (nx * 0.5f + 0.5f) * img_size.x,
              img_min.y + (1.0f - (ny * 0.5f + 0.5f)) * img_size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 col = IM_COL32(60, 200, 240, 255);
    dl->AddCircle(pt, 8.0f, col, 24, 2.0f);
    dl->AddCircle(pt, 12.0f, col, 24, 1.0f);
}

// 3D 音频图层点选（点击锚点附近）
static Layer* pick_audio(Scene& scene, float cx, float cy, const SceneCamera& cam, float aspect,
                         const ScreenToWorldZ0& z0, int canvas_w, int canvas_h) {
    for (auto& l : scene.layers()) {
        if (!l->is_audio || !l->is_3d || !l->visible || l->locked) continue;
        XMVECTOR c = l->geometry_center_with_parent(&scene, z0);
        XMVECTOR clip = XMVector4Transform(c, cam.view_proj(aspect));
        float w = XMVectorGetW(clip);
        if (w < 1e-6f) continue;
        float nx = XMVectorGetX(clip) / w, ny = XMVectorGetY(clip) / w;
        float ax = (nx * 0.5f + 0.5f) * canvas_w;
        float ay = (1.0f - (ny * 0.5f + 0.5f)) * canvas_h;
        float dx = ax - cx, dy = ay - cy;
        if (dx * dx + dy * dy <= 144.0f) return l.get();
    }
    return nullptr;
}

// 2D 拖动吸附：返回吸附后的 x/y，并记录本帧参考线（画布坐标）
static void snap_2d(Scene& scene, LayerId self_id, float& x, float& y, float w, float h, float cw, float ch, float TH) {
    std::vector<float> vlines = {0.0f, cw * 0.5f, cw};
    std::vector<float> hlines = {0.0f, ch * 0.5f, ch};
    for (auto& o : scene.layers()) {
        if (o->id == self_id || o->is_3d || o->is_null || o->is_audio || !o->visible) continue;
        vlines.push_back(o->x); vlines.push_back(o->x + o->w * 0.5f); vlines.push_back(o->x + o->w);
        hlines.push_back(o->y); hlines.push_back(o->y + o->h * 0.5f); hlines.push_back(o->y + o->h);
    }
    float best_dx = 0.0f; bool found_x = false; float guide_x = 0.0f;
    for (float key : {x, x + w * 0.5f, x + w}) {
        for (float line : vlines) {
            float d = line - key;
            if (!found_x || std::fabs(d) < std::fabs(best_dx)) { found_x = true; best_dx = d; guide_x = line; }
        }
    }
    if (found_x && std::fabs(best_dx) <= TH) { x += best_dx; g_snap_guides_x.push_back(guide_x); }
    float best_dy = 0.0f; bool found_y = false; float guide_y = 0.0f;
    for (float key : {y, y + h * 0.5f, y + h}) {
        for (float line : hlines) {
            float d = line - key;
            if (!found_y || std::fabs(d) < std::fabs(best_dy)) { found_y = true; best_dy = d; guide_y = line; }
        }
    }
    if (found_y && std::fabs(best_dy) <= TH) { y += best_dy; g_snap_guides_y.push_back(guide_y); }
}

// ---- 2D 8 点缩放手柄 ----
static const ImVec2 kHandleLocal[8] = {
    ImVec2(-0.5f, -0.5f), ImVec2(0.5f, -0.5f), ImVec2(0.5f, 0.5f), ImVec2(-0.5f, 0.5f), // TL, TR, BR, BL
    ImVec2(0.0f, -0.5f), ImVec2(0.5f, 0.0f), ImVec2(0.0f, 0.5f), ImVec2(-0.5f, 0.0f), // T, R, B, L
};
static const int kHandleDir[8][2] = {
    {-1, -1}, {1, -1}, {1, 1}, {-1, 1},
    {0, -1}, {1, 0}, {0, 1}, {-1, 0},
};

struct ResizeGesture {
    bool active = false;
    bool changed = false;
    LayerId layer = 0;
    int sx = 0, sy = 0;
    float x0 = 0, y0 = 0, w0 = 0, h0 = 0;
    float ux = 1, uy = 0, vx = 0, vy = 1;
    float ax = 0, ay = 0;   // 对侧锚点（画布坐标）
};
static ResizeGesture g_rz;

static void compute_resize_handles(Layer* l, const Scene* scene, float out[8][2]) {
    for (int i = 0; i < 8; ++i) {
        XMVECTOR p = XMVector3TransformCoord(XMVectorSet(kHandleLocal[i].x, kHandleLocal[i].y, 0, 1),
                                             l->screen_matrix_with_parent(scene));
        out[i][0] = XMVectorGetX(p);
        out[i][1] = XMVectorGetY(p);
    }
}

static int hit_resize_handle(const ImVec2& m, const ImVec2& img_min, const ImVec2& img_size,
                             int canvas_w, int canvas_h, const float h[8][2], float r) {
    for (int i = 0; i < 8; ++i) {
        float sx = img_min.x + h[i][0] / canvas_w * img_size.x;
        float sy = img_min.y + h[i][1] / canvas_h * img_size.y;
        float dx = m.x - sx, dy = m.y - sy;
        if (dx * dx + dy * dy <= r * r) return i;
    }
    return -1;
}

static ImGuiMouseCursor resize_cursor(int sx, int sy, float ux, float uy, float vx, float vy) {
    float dx = (float)sx * ux + (float)sy * vx;
    float dy = (float)sx * uy + (float)sy * vy;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) return ImGuiMouseCursor_ResizeAll;
    dx /= len; dy /= len;
    float ang = atan2f(dy, dx);
    const float pi = 3.14159265358979323846f;
    float a = fabsf(ang);
    if (a < pi / 8.0f || a > 7.0f * pi / 8.0f) return ImGuiMouseCursor_ResizeEW;
    if (a > 3.0f * pi / 8.0f && a < 5.0f * pi / 8.0f) return ImGuiMouseCursor_ResizeNS;
    return (ang > 0.0f) ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW;
}

static void start_resize(Layer* l, int h) {
    g_rz.active = true;
    g_rz.changed = false;
    g_rz.layer = l->id;
    g_rz.sx = kHandleDir[h][0];
    g_rz.sy = kHandleDir[h][1];
    g_rz.x0 = l->x; g_rz.y0 = l->y; g_rz.w0 = l->w; g_rz.h0 = l->h;
    float cx0 = l->x + l->w * 0.5f, cy0 = l->y + l->h * 0.5f;
    float th = XMConvertToRadians(l->rot_deg);
    g_rz.ux = cosf(th); g_rz.uy = sinf(th);
    g_rz.vx = -sinf(th); g_rz.vy = cosf(th);
    g_rz.ax = cx0 - g_rz.sx * (g_rz.w0 * 0.5f) * g_rz.ux - g_rz.sy * (g_rz.h0 * 0.5f) * g_rz.vx;
    g_rz.ay = cy0 - g_rz.sx * (g_rz.w0 * 0.5f) * g_rz.uy - g_rz.sy * (g_rz.h0 * 0.5f) * g_rz.vy;
    g_resize_active = true;
}

bool ui_process_chroma_eyedropper(UIState& st, Scene& scene, CompositionCommandQueue& queue, bool allow_confirm) {
    static uint64_t s_last_pick_frame = 0;
    static bool s_prev_lb = false, s_prev_rb = false, s_prev_esc = false;
    const uint64_t frame = ImGui::GetFrameCount();
    if (s_last_pick_frame == frame) return false;
    const bool had_gap = s_last_pick_frame != 0 && frame > s_last_pick_frame + 2;
    s_last_pick_frame = frame;

    // 全局屏幕取色沿用原 GetAsyncKeyState 源，但只取按下沿；悬停/长按绝不确认。
    const bool lb_now = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool rb_now = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const bool esc_now = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    const bool lb = !had_gap && lb_now && !s_prev_lb;
    const bool rb = !had_gap && rb_now && !s_prev_rb;
    const bool esc = !had_gap && esc_now && !s_prev_esc;
    s_prev_lb = lb_now; s_prev_rb = rb_now; s_prev_esc = esc_now;

    if (!st.chroma_pick_active) {
        compositor_clear_chroma_bypass();
        return false;
    }

    auto cancel = [&]() {
        st.chroma_pick_active = false;
        st.chroma_pick_skip_click = false;
        compositor_clear_chroma_bypass();
        return false;
    };
    if (st.camera_selected || st.selected != st.chroma_pick_layer || scene.id != st.chroma_pick_scene)
        return cancel();
    auto layer = scene.layer(st.chroma_pick_layer);
    if (!layer) return cancel();
    LayerEffect* effect = nullptr;
    for (auto& e : layer->effects) {
        if (e.type == EffectType::ChromaKey && e.instance_id == st.chroma_pick_effect) { effect = &e; break; }
    }
    if (!effect) return cancel();

    // 取色期始终旁路目标抠像，保证原始颜色留在预览画布。
    compositor_set_chroma_bypass(layer->id, effect->instance_id);

    // 悬停：只更新预览色，绝不写 effect->chroma_key.key_color。
    POINT pt{}; GetCursorPos(&pt);
    HDC hdc = GetDC(nullptr);
    COLORREF c = hdc ? GetPixel(hdc, pt.x, pt.y) : CLR_INVALID;
    if (hdc) ReleaseDC(nullptr, hdc);
    if (c != CLR_INVALID) {
        st.chroma_pick_cur[0] = (float)GetRValue(c) / 255.0f;
        st.chroma_pick_cur[1] = (float)GetGValue(c) / 255.0f;
        st.chroma_pick_cur[2] = (float)GetBValue(c) / 255.0f;
    }

    ImGui::BeginTooltip();
    ImGui::ColorButton("##ec", ImVec4(st.chroma_pick_cur[0], st.chroma_pick_cur[1], st.chroma_pick_cur[2], 1.0f),
                       0, ImVec2(18, 18));
    ImGui::SameLine();
    ImGui::Text("%s  RGB(%d, %d, %d)", tr("eyedropper.tip"),
                (int)(st.chroma_pick_cur[0] * 255.0f),
                (int)(st.chroma_pick_cur[1] * 255.0f),
                (int)(st.chroma_pick_cur[2] * 255.0f));
    ImGui::EndTooltip();

    if (st.chroma_pick_skip_click) {
        st.chroma_pick_skip_click = false;
        if (lb) return true;   // 启动按钮那一次左键按下沿，绝不误确认/点透
    }
    if (rb || esc) {
        cancel();
        return true;   // 取消的那次右键/Esc 不再触发预览区右键运镜或缩放取消
    }
    if (lb) {
        if (!allow_confirm) {
            // 点击落在其他 ImGui 面板/按钮：按“切换/删除/离开取色”处理，取消且不写入颜色。
            cancel();
            return true;
        }
        CompositionCommand cmd;
        cmd.type = CompositionCommand::Type::UpdateLayerEffect;
        cmd.layer = layer->id;
        cmd.effect_instance = effect->instance_id;
        cmd.effect_data = *effect;   // 原 key_color 未被悬停污染，撤销快照即为原色
        cmd.effect_data.chroma_key.key_color[0] = st.chroma_pick_cur[0];
        cmd.effect_data.chroma_key.key_color[1] = st.chroma_pick_cur[1];
        cmd.effect_data.chroma_key.key_color[2] = st.chroma_pick_cur[2];
        queue.push(cmd);
        st.chroma_pick_active = false;
        st.chroma_pick_skip_click = false;
        compositor_clear_chroma_bypass();
        return true;   // 本帧左键已消费，阻止预览区继续点选/拖拽
    }
    return false;
}

void build_preview_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                         ID3D11ShaderResourceView* scene_srv, int canvas_w, int canvas_h,
                         const AppSettings& settings) {
    ImGui::Begin(win_title("panel.preview", "PanelPreview").c_str(), &st.show_preview);
    ImGuiWindow* hovered_window = ImGui::GetCurrentContext()->HoveredWindow;
    const bool over_other_ui = hovered_window != nullptr && hovered_window != ImGui::GetCurrentWindow();
    const bool pick_consumed = ui_process_chroma_eyedropper(st, scene, queue, !over_other_ui);
    const bool pick_blocking = st.chroma_pick_active || pick_consumed;
    if (s_cam_scene != scene.id) {
        s_cam_scene = scene.id;
        s_cam_anim.active = false;
        s_cam_preset_idx = -1;
    }
    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x > 1.0f && avail.y > 1.0f) {
        const float aspect = (float)canvas_w / (float)canvas_h;
        float w = avail.x, h = w / aspect;
        if (h > avail.y) { h = avail.y; w = h * aspect; }
        ImVec2 cur = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(cur.x + (avail.x - w) * 0.5f, cur.y + (avail.y - h) * 0.5f));
        ImGui::Image((ImTextureID)scene_srv, ImVec2(w, h));

        ImVec2 img_min = ImGui::GetItemRectMin();
        ImVec2 img_size = ImGui::GetItemRectSize();
        bool hovering = ImGui::IsItemHovered();

        // 3D 相机运镜预设浮条：仅在选中主摄像机/轨道模式时出现
        bool preset_ui = false;
        if (st.camera_selected && !pick_blocking) {
            const char* names[5] = {
                tr("cam.preset_front"), tr("cam.preset_left34"), tr("cam.preset_right34"),
                tr("cam.preset_top"), tr("cam.preset_low")
            };
            const char* preview = (s_cam_preset_idx >= 0 && s_cam_preset_idx < 5)
                                ? names[s_cam_preset_idx] : tr("cam.preset_custom");
            ImGui::SetCursorScreenPos(ImVec2(img_min.x + img_size.x - 8.0f - 122.0f, img_min.y + 8.0f));
            ImGui::SetNextItemWidth(122.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.08f, 0.08f, 0.10f, 0.85f));
            const bool combo_open = ImGui::BeginCombo("##cam_preset", preview);
            if (combo_open) {
                for (int pi = 0; pi < 5; ++pi) {
                    if (ImGui::Selectable(names[pi], s_cam_preset_idx == pi)) {
                        s_cam_preset_idx = pi;
                        start_cam_preset(scene, pi);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopStyleColor();
            preset_ui = combo_open || ImGui::IsItemHovered() || ImGui::IsItemActive();
        }
        const ScreenToWorldZ0 z0 = reference_z0((float)canvas_w, (float)canvas_h);

        // 主摄像机世界位姿（父级合成后）：点选/描框与渲染共用同一世界摄像机
        SceneCamera wcam = scene.camera;
        XMStoreFloat3(&wcam.position, scene.camera.world_position(&scene, z0));
        XMStoreFloat3(&wcam.target,   scene.camera.world_target(&scene, z0));
        XMStoreFloat3(&wcam.up,       scene.camera.world_up(&scene, z0));
        wcam.parent_id = 0;

        // 计算当前选中 2D 图层的 8 个缩放手柄（画布坐标），供命中测试
        float cur_handles[8][2];
        int cur_handle_count = 0;
        std::shared_ptr<Layer> sel_before = (st.selected != 0 && !st.camera_selected) ? scene.layer(st.selected) : nullptr;
        if (sel_before && !sel_before->is_3d && !sel_before->locked && sel_before->visible &&
            sel_before->w > 0.01f && sel_before->h > 0.01f && !g_rz.active) {
            compute_resize_handles(sel_before.get(), &scene, cur_handles);
            cur_handle_count = 8;
        }

        // 左键点选：缩放手柄优先级最高，其次 WYSIWYG 命中
        if (hovering && !preset_ui && !pick_blocking && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImVec2 m = ImGui::GetMousePos();
            int hh = cur_handle_count > 0 ? hit_resize_handle(m, img_min, img_size, canvas_w, canvas_h, cur_handles, 7.5f) : -1;
            if (hh >= 0) {
                start_resize(sel_before.get(), hh);
            } else {
                float cx = (m.x - img_min.x) / img_size.x * canvas_w;
                float cy = (m.y - img_min.y) / img_size.y * canvas_h;
                float ndc_x = (cx / canvas_w) * 2.0f - 1.0f;
                float ndc_y = 1.0f - (cy / canvas_h) * 2.0f;
                Layer* hit = pick_layer(scene, cx, cy, ndc_x, ndc_y, wcam, aspect, z0);
                if (!hit) hit = pick_null(scene, cx, cy, wcam, aspect, z0, canvas_w, canvas_h);
                if (!hit) hit = pick_audio(scene, cx, cy, wcam, aspect, z0, canvas_w, canvas_h);
                if (hit) { st.selected = hit->id; st.camera_selected = false; g_drag_layer = hit->id; g_drag_has_prev = false; }
                else { st.selected = 0; st.camera_selected = false; g_drag_layer = 0; }
            }
        }

        // 左键拖拽移动图层
        if (hovering && !preset_ui && !pick_blocking && ImGui::IsMouseDragging(ImGuiMouseButton_Left) && g_drag_layer != 0) {
            ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            ImGui::ResetMouseDragDelta(ImGuiMouseButton_Left);
            auto l = scene.layer(g_drag_layer);
            if (l) {
                if (!l->is_3d) {
                    float scx = canvas_w / img_size.x;
                    float scy = canvas_h / img_size.y;
                    float nx = l->x + d.x * scx;
                    float ny = l->y + d.y * scy;
                    g_snap_guides_x.clear(); g_snap_guides_y.clear();
                    if (settings.snap_2d && !ImGui::GetIO().KeyAlt) {
                        snap_2d(scene, l->id, nx, ny, l->w, l->h, (float)canvas_w, (float)canvas_h, settings.snap_distance_px);
                    }
                    CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = l->id;
                    c.x = nx; c.y = ny;
                    c.w = l->w; c.h = l->h; c.rot = l->rot_deg;
                    queue.push(c);
                } else {
                    ImVec2 m = ImGui::GetMousePos();
                    float ndc_x = ((m.x - img_min.x) / img_size.x) * 2.0f - 1.0f;
                    float ndc_y = 1.0f - ((m.y - img_min.y) / img_size.y) * 2.0f;
                    XMVECTOR origin, dir;
                    make_pick_ray(wcam, aspect, ndc_x, ndc_y, origin, dir);
                    XMVECTOR lp = XMLoadFloat3(&l->position);
                    XMVECTOR n = XMVector3Normalize(XMLoadFloat3(&wcam.target) - XMLoadFloat3(&wcam.position));
                    XMVECTOR hit = ray_plane_intersect(origin, dir, lp, n);
                    if (!g_drag_has_prev) {
                        XMStoreFloat3(&g_drag_prev_world, hit);
                        g_drag_has_prev = true;
                    } else {
                        XMVECTOR delta = hit - XMLoadFloat3(&g_drag_prev_world);
                        CompositionCommand c; c.type = CompositionCommand::Type::Set3D; c.layer = l->id;
                        XMStoreFloat3(&c.pos, lp + delta);
                        c.rot3 = l->rotation_deg; c.scl = l->scale; c.anchor3 = l->anchor_point;
                        queue.push(c);
                        XMStoreFloat3(&g_drag_prev_world, hit);
                    }
                }
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (g_rz.active) { g_rz.active = false; g_resize_active = false; }
            g_drag_layer = 0; g_drag_has_prev = false; g_snap_guides_x.clear(); g_snap_guides_y.clear();
        }

        // ---- 2D 8 点缩放手柄拖拽（优先级高于移动；g_drag_layer 保持 0）----
        if (g_rz.active && hovering && !preset_ui && !pick_blocking && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            auto l = scene.layer(g_rz.layer);
            if (l) {
                ImVec2 m = ImGui::GetMousePos();
                float mx = (m.x - img_min.x) / img_size.x * canvas_w;
                float my = (m.y - img_min.y) / img_size.y * canvas_h;
                float rx = (mx - g_rz.ax) * g_rz.ux + (my - g_rz.ay) * g_rz.uy;
                float ry = (mx - g_rz.ax) * g_rz.vx + (my - g_rz.ay) * g_rz.vy;
                const float kMin = 8.0f;
                float new_w = g_rz.w0, new_h = g_rz.h0;
                if (g_rz.sx != 0) { float v = (float)g_rz.sx * rx; new_w = v > kMin ? v : kMin; }
                if (g_rz.sy != 0) { float v = (float)g_rz.sy * ry; new_h = v > kMin ? v : kMin; }
                // 等比修饰：仅四角手柄生效（lock_aspect ^ Shift）
                bool keep_aspect = st.lock_aspect ^ ImGui::GetIO().KeyShift;
                if (keep_aspect && g_rz.sx != 0 && g_rz.sy != 0 && g_rz.h0 > 0.001f) {
                    float s = (new_w / g_rz.w0) > (new_h / g_rz.h0) ? (new_w / g_rz.w0) : (new_h / g_rz.h0);
                    if (s * g_rz.w0 < kMin) s = kMin / g_rz.w0;
                    if (s * g_rz.h0 < kMin) s = kMin / g_rz.h0;
                    new_w = s * g_rz.w0;
                    new_h = s * g_rz.h0;
                }
                float ncx = g_rz.ax + g_rz.sx * (new_w * 0.5f) * g_rz.ux + g_rz.sy * (new_h * 0.5f) * g_rz.vx;
                float ncy = g_rz.ay + g_rz.sx * (new_w * 0.5f) * g_rz.uy + g_rz.sy * (new_h * 0.5f) * g_rz.vy;
                float nx = ncx - new_w * 0.5f;
                float ny = ncy - new_h * 0.5f;
                CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = g_rz.layer;
                c.x = nx; c.y = ny; c.w = new_w; c.h = new_h; c.rot = l->rot_deg;
                queue.push(c);
                g_rz.changed = true;
            }
        }

        // Esc 取消缩放：还原初始 x/y/w/h（手势已开，不再额外压栈）
        if (g_rz.active && !pick_blocking && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            if (g_rz.changed) {
                auto l = scene.layer(g_rz.layer);
                if (l) {
                    CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = g_rz.layer;
                    c.x = g_rz.x0; c.y = g_rz.y0; c.w = g_rz.w0; c.h = g_rz.h0; c.rot = l->rot_deg;
                    queue.push(c);
                }
            }
            g_rz.active = false; g_resize_active = false;
        }

        // 吸附参考线（仅 UI 覆盖层）
        ImDrawList* sdl = ImGui::GetWindowDrawList();
        for (float gx : g_snap_guides_x) {
            float sx = img_min.x + gx / canvas_w * img_size.x;
            sdl->AddLine(ImVec2(sx, img_min.y), ImVec2(sx, img_min.y + img_size.y), IM_COL32(0, 220, 255, 180), 1.0f);
        }
        for (float gy : g_snap_guides_y) {
            float sy = img_min.y + gy / canvas_h * img_size.y;
            sdl->AddLine(ImVec2(img_min.x, sy), ImVec2(img_min.x + img_size.x, sy), IM_COL32(0, 220, 255, 180), 1.0f);
        }

        // 选中高亮（空对象画十字，仅 3D 音频画青色声波标记，普通图层画边界框；2D 音频不画）
        if (st.selected != 0 && !st.camera_selected) {
            auto l = scene.layer(st.selected);
            if (l) {
                if (l->is_null) {
                    draw_null_marker(l.get(), &scene, wcam, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                } else if (l->is_audio) {
                    if (l->is_3d)
                        draw_audio_marker(l.get(), &scene, wcam, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                } else {
                    draw_layer_outline(l.get(), &scene, wcam, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                    // 8 点缩放手柄（可见、非 3D、非锁定、有效宽高的 2D 图层）
                    if (!l->is_3d && !l->locked && l->w > 0.01f && l->h > 0.01f) {
                        float hs[8][2];
                        compute_resize_handles(l.get(), &scene, hs);
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        ImVec2 m = ImGui::GetMousePos();
                        int hover_h = -1;
                        for (int i = 0; i < 8; ++i) {
                            ImVec2 p(img_min.x + hs[i][0] / canvas_w * img_size.x,
                                     img_min.y + hs[i][1] / canvas_h * img_size.y);
                            dl->AddRectFilled(ImVec2(p.x - 4.0f, p.y - 4.0f), ImVec2(p.x + 4.0f, p.y + 4.0f),
                                              IM_COL32(255, 200, 40, 255));
                            dl->AddRect(ImVec2(p.x - 4.0f, p.y - 4.0f), ImVec2(p.x + 4.0f, p.y + 4.0f),
                                        IM_COL32(20, 20, 20, 255), 1.0f);
                            float dx = m.x - p.x, dy = m.y - p.y;
                            if (dx * dx + dy * dy <= 7.5f * 7.5f) hover_h = i;
                        }
                        int sxx = 0, syy = 0;
                        if (g_rz.active && g_rz.layer == l->id) { sxx = g_rz.sx; syy = g_rz.sy; }
                        else if (hover_h >= 0) { sxx = kHandleDir[hover_h][0]; syy = kHandleDir[hover_h][1]; }
                        if (sxx != 0 || syy != 0) {
                            float th = XMConvertToRadians(l->rot_deg);
                            ImGui::SetMouseCursor(resize_cursor(sxx, syy, cosf(th), sinf(th), -sinf(th), cosf(th)));
                        }
                    }
                }
            }
        }

        // 右键轨道 + 滚轮缩放（仅选中主摄像机时启用）
        bool changed = false;
        XMFLOAT3 pos = scene.camera.position;
        XMFLOAT3 tgt = scene.camera.target;
        float fov = scene.camera.fov_deg;
        ImVec2 rd = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right);
        const float wheel = ImGui::GetIO().MouseWheel;
        const bool manual_camera = hovering && st.camera_selected && !preset_ui && !pick_blocking &&
            ((rd.x != 0.0f || rd.y != 0.0f) || wheel != 0.0f);
        if (manual_camera) {
            s_cam_anim.active = false;
            s_cam_preset_idx = -1;
        }
        bool animating = false;
        if (s_cam_anim.active && s_cam_anim.scene == scene.id) {
            const double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - s_cam_anim.start).count();
            float t = (float)(elapsed / 0.45);
            if (t < 0.0f) t = 0.0f;
            if (t >= 1.0f) { t = 1.0f; s_cam_anim.active = false; }
            const float e = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
            const XMFLOAT3 target = {
                s_cam_anim.target0.x + (s_cam_anim.target1.x - s_cam_anim.target0.x) * e,
                s_cam_anim.target0.y + (s_cam_anim.target1.y - s_cam_anim.target0.y) * e,
                s_cam_anim.target0.z + (s_cam_anim.target1.z - s_cam_anim.target0.z) * e
            };
            const float yaw = s_cam_anim.yaw0 + (s_cam_anim.yaw1 - s_cam_anim.yaw0) * e;
            const float pitch = s_cam_anim.pitch0 + (s_cam_anim.pitch1 - s_cam_anim.pitch0) * e;
            const float dist = s_cam_anim.dist0 + (s_cam_anim.dist1 - s_cam_anim.dist0) * e;
            const float cp = cosf(pitch);
            pos = XMFLOAT3{ target.x + sinf(yaw) * cp * dist,
                            target.y + sinf(pitch) * dist,
                            target.z - cosf(yaw) * cp * dist };
            tgt = target;
            fov = s_cam_anim.fov0 + (s_cam_anim.fov1 - s_cam_anim.fov0) * e;
            changed = true;
            animating = true;
        } else if (s_cam_anim.active) {
            s_cam_anim.active = false;
        }
        if (hovering && st.camera_selected && !preset_ui && !pick_blocking && (rd.x != 0.0f || rd.y != 0.0f)) {
            ImGui::ResetMouseDragDelta(ImGuiMouseButton_Right);
            XMVECTOR o = XMLoadFloat3(&pos) - XMLoadFloat3(&tgt);
            float dist = XMVectorGetX(XMVector3Length(o));
            XMMATRIX rot = XMMatrixRotationY(-rd.x * 0.01f) * XMMatrixRotationX(-rd.y * 0.01f);
            XMVECTOR no = XMVector3TransformNormal(o, rot);
            no = XMVector3Normalize(no) * dist;
            XMStoreFloat3(&pos, XMLoadFloat3(&tgt) + no);
            changed = true;
        }
        if (hovering && st.camera_selected && !preset_ui && !pick_blocking && wheel != 0.0f) {
            XMVECTOR o = XMLoadFloat3(&pos) - XMLoadFloat3(&tgt);
            float dist = XMVectorGetX(XMVector3Length(o));
            float nd = dist * (1.0f - wheel * 0.1f);
            if (nd < 0.3f) nd = 0.3f;
            if (nd > 50.0f) nd = 50.0f;
            XMStoreFloat3(&pos, XMLoadFloat3(&tgt) + XMVector3Normalize(o) * nd);
            changed = true;
        }
        if (changed) {
            CompositionCommand c;
            c.type = CompositionCommand::Type::SetCamera;
            c.cam_pos = pos; c.cam_tgt = tgt; c.fov = fov;
            queue.push(c);
        }
        g_cam_drag = animating || (hovering && st.camera_selected && !preset_ui && !pick_blocking &&
                                   ImGui::IsMouseDragging(ImGuiMouseButton_Right));

        // 摄像机操控激活提示（淡色叠加）
        if (st.camera_selected) {
            ImVec2 wp = ImGui::GetWindowPos();
            ImVec2 p(wp.x + 12.0f, wp.y + 12.0f);
            ImGui::GetWindowDrawList()->AddText(p, IM_COL32(200, 200, 200, 160),
                                                tr("cam.controls_hint"));
        }
    }
    ImGui::End();
}

} // namespace z2z
