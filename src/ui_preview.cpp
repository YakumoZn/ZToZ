#include "ui_internal.h"
#include "imgui.h"

namespace z2z {

using namespace DirectX;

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
static void snap_2d(Scene& scene, LayerId self_id, float& x, float& y, float w, float h, float cw, float ch) {
    const float TH = 4.0f;   // 2D 吸附阈值（原 8.0f 减半）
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

void build_preview_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                         ID3D11ShaderResourceView* scene_srv, int canvas_w, int canvas_h,
                         const AppSettings& settings) {
    ImGui::Begin(win_title("panel.preview", "PanelPreview").c_str(), &st.show_preview);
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
        const ScreenToWorldZ0 z0 = reference_z0((float)canvas_w, (float)canvas_h);

        // 主摄像机世界位姿（父级合成后）：点选/描框与渲染共用同一世界摄像机
        SceneCamera wcam = scene.camera;
        XMStoreFloat3(&wcam.position, scene.camera.world_position(&scene, z0));
        XMStoreFloat3(&wcam.target,   scene.camera.world_target(&scene, z0));
        XMStoreFloat3(&wcam.up,       scene.camera.world_up(&scene, z0));
        wcam.parent_id = 0;

        // 左键点选（WYSIWYG 命中测试）
        if (hovering && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImVec2 m = ImGui::GetMousePos();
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

        // 左键拖拽移动图层
        if (hovering && ImGui::IsMouseDragging(ImGuiMouseButton_Left) && g_drag_layer != 0) {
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
                        snap_2d(scene, l->id, nx, ny, l->w, l->h, (float)canvas_w, (float)canvas_h);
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
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) { g_drag_layer = 0; g_drag_has_prev = false; g_snap_guides_x.clear(); g_snap_guides_y.clear(); }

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
                }
            }
        }

        // 右键轨道 + 滚轮缩放（仅选中主摄像机时启用）
        bool changed = false;
        XMFLOAT3 pos = scene.camera.position;
        XMFLOAT3 tgt = scene.camera.target;
        ImVec2 rd = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right);
        if (hovering && st.camera_selected && (rd.x != 0.0f || rd.y != 0.0f)) {
            ImGui::ResetMouseDragDelta(ImGuiMouseButton_Right);
            XMVECTOR o = XMLoadFloat3(&pos) - XMLoadFloat3(&tgt);
            float dist = XMVectorGetX(XMVector3Length(o));
            XMMATRIX rot = XMMatrixRotationY(-rd.x * 0.01f) * XMMatrixRotationX(-rd.y * 0.01f);
            XMVECTOR no = XMVector3TransformNormal(o, rot);
            no = XMVector3Normalize(no) * dist;
            XMStoreFloat3(&pos, XMLoadFloat3(&tgt) + no);
            changed = true;
        }
        float wheel = ImGui::GetIO().MouseWheel;
        if (hovering && st.camera_selected && wheel != 0.0f) {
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
            c.cam_pos = pos; c.cam_tgt = tgt; c.fov = scene.camera.fov_deg;
            queue.push(c);
        }
        g_cam_drag = hovering && st.camera_selected && ImGui::IsMouseDragging(ImGuiMouseButton_Right);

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
