#include "ui.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "image.h"
#include "project.h"
#include "output.h"
#include "capture.h"
#include "window_capture.h"
#include "i18n.h"
#include "version.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <ctime>
#include <cwchar>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace z2z {

static HWND g_hwnd = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;

// 中文字体范围 + 箭头符号（↑ U+2191 / ↓ U+2193 在 0x2190–21FF；× U+00D7 已在 Basic Latin 内）
static const ImWchar kFontRanges[] = {
    0x0020, 0x00FF, // Basic Latin + Latin Supplement
    0x2000, 0x206F, // General Punctuation
    0x2190, 0x21FF, // Arrows
    0x3000, 0x30FF, // CJK Symbols and Punctuations, Hiragana, Katakana
    0x31F0, 0x31FF, // Katakana Phonetic Extensions
    0xFF00, 0xFFEF, // Half-width characters
    0xFFFD, 0xFFFD, // Invalid
    0x4e00, 0x9FAF, // CJK Ideograms
    0,
};

static const ImGuiWindowFlags kFixedFlags =
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse;

bool ui_init(HWND hwnd, ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    ImGuiIO& io = ImGui::GetIO();
    const char* font_path = "C:\\Windows\\Fonts\\msyh.ttc";
    if (GetFileAttributesA(font_path) == INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontDefault();
    } else {
        ImFont* f = io.Fonts->AddFontFromFileTTF(font_path, 18.0f, nullptr, kFontRanges);
        if (!f) io.Fonts->AddFontDefault();
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(dev, ctx);
    g_hwnd = hwnd; g_dev = dev; g_ctx = ctx;
    return true;
}

void ui_shutdown() {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_hwnd = nullptr; g_dev = nullptr; g_ctx = nullptr;
}

void ui_new_frame() {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

void ui_render(ID3D11DeviceContext* ctx) {
    (void)ctx;
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

bool ui_handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp) != 0;
}

static std::string to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, 0);
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &out[0], len, nullptr, nullptr);
    return out;
}

// 确保 .z2z 后缀（修复 GetSaveFileNameW 未可靠追加默认扩展名的问题）
static std::wstring ensure_z2z_ext(const std::wstring& p) {
    if (p.size() >= 4 && p.compare(p.size() - 4, 4, L".z2z") == 0) return p;
    return p + L".z2z";
}

// 前置声明（定义在文件后部）
static void open_add_scene(UIState& st, const SceneCollection& collection);

// 文件夹选择（IFileOpenDialog + FOS_PICKFOLDERS）
static bool pick_folder(std::wstring& out) {
    IFileDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileDialog, (void**)&dlg))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

static bool source_combo(const char* label, int& idx,
                         const std::vector<std::shared_ptr<Z2ZSource>>& sources) {
    const char* preview = (idx >= 0 && idx < (int)sources.size()) ? sources[idx]->name.c_str() : "none";
    bool changed = false;
    if (ImGui::BeginCombo(label, preview)) {
        for (int s = 0; s < (int)sources.size(); ++s) {
            bool sel = (s == idx);
            if (ImGui::Selectable(sources[s]->name.c_str(), sel)) { idx = s; changed = true; }
        }
        ImGui::EndCombo();
    }
    return changed;
}

static SourceId import_image(std::vector<std::shared_ptr<Z2ZSource>>& sources,
                             SourceRegistry& registry,
                             std::vector<ID3D11ShaderResourceView*>& textures) {
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.bmp\0All Files\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return 0;

    int iw = 0, ih = 0;
    ID3D11ShaderResourceView* srv = load_image_srv(g_dev, path, &iw, &ih);
    if (!srv) { std::printf("[ui] load image failed\n"); return 0; }

    auto s = std::make_shared<StaticSource>();
    s->texture = srv; s->width = iw; s->height = ih;
    std::wstring ws(path);
    size_t slash = ws.find_last_of(L"\\/");
    std::wstring base = (slash == std::wstring::npos) ? ws : ws.substr(slash + 1);
    s->name = to_utf8(base); s->file_path = to_utf8(ws);
    registry.add(s); sources.push_back(s); textures.push_back(srv);
    std::printf("[ui] imported image: %s (%dx%d)\n", s->name.c_str(), iw, ih);
    return s->id;
}

// ---- Preview：16:9 净画面 + 右键轨道 / 滚轮缩放 ----
// ---- 视口拾取 / 投影辅助 ----

static LayerId g_drag_layer = 0;
static bool g_drag_has_prev = false;
static DirectX::XMFLOAT3 g_drag_prev_world{0, 0, 0};
static std::wstring g_last_project_path;

static float layer_view_z(const Layer& l, const Scene* scene, const DirectX::XMMATRIX& view, const ScreenToWorldZ0& z0) {
    using namespace DirectX;
    XMVECTOR c = l.geometry_center_with_parent(scene, z0);
    return XMVectorGetZ(XMVector3TransformCoord(c, view));
}

static void make_pick_ray(const SceneCamera& cam, float aspect, float ndc_x, float ndc_y,
                          DirectX::XMVECTOR& origin, DirectX::XMVECTOR& dir) {
    using namespace DirectX;
    XMMATRIX invVP = XMMatrixInverse(nullptr, cam.view_proj(aspect));
    XMVECTOR pf = XMVectorSet(ndc_x, ndc_y, 1.0f, 1.0f);
    XMVECTOR wf = XMVector4Transform(pf, invVP);
    XMVECTOR far_world = wf / XMVectorGetW(wf);
    origin = XMLoadFloat3(&cam.position);
    dir = XMVector3Normalize(far_world - origin);
}

static DirectX::XMVECTOR ray_plane_intersect(DirectX::XMVECTOR origin, DirectX::XMVECTOR dir,
                                             DirectX::XMVECTOR plane_point, DirectX::XMVECTOR plane_normal) {
    using namespace DirectX;
    float denom = XMVectorGetX(XMVector3Dot(dir, plane_normal));
    if (denom > -1e-6f && denom < 1e-6f) return plane_point;
    float t = XMVectorGetX(XMVector3Dot(plane_point - origin, plane_normal)) / denom;
    return origin + dir * t;
}

// 严格按渲染逆序命中测试：scene.segments() 顶→底，Group3D 段内近→远
static Layer* pick_layer(Scene& scene, float cx, float cy, float ndc_x, float ndc_y,
                         const SceneCamera& cam, float aspect, const ScreenToWorldZ0& z0) {
    using namespace DirectX;
    XMVECTOR origin, dir;
    make_pick_ray(cam, aspect, ndc_x, ndc_y, origin, dir);
    XMMATRIX view = cam.view();

    const auto& segs = scene.segments();
    for (const auto& seg : segs) {
        if (seg.type == Segment::Type::Single2D) {
            Layer* l = seg.single.get();
            if (!l->visible || !l->source) continue;
            XMMATRIX inv = XMMatrixInverse(nullptr, l->screen_matrix_with_parent(&scene));
            XMVECTOR local = XMVector3TransformCoord(XMVectorSet(cx, cy, 0, 1), inv);
            float lx = XMVectorGetX(local), ly = XMVectorGetY(local);
            if (lx >= -0.5f && lx <= 0.5f && ly >= -0.5f && ly <= 0.5f) return l;
        } else {
            auto group = seg.group;
            std::sort(group.begin(), group.end(),
                [&](const std::shared_ptr<Layer>& a, const std::shared_ptr<Layer>& b) {
                    return layer_view_z(*a, &scene, view, z0) < layer_view_z(*b, &scene, view, z0);
                });
            for (auto& l : group) {
                if (!l->visible || !l->source) continue;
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
                if (lx >= -0.5f && lx <= 0.5f && ly >= -0.5f && ly <= 0.5f) return l.get();
            }
        }
    }
    return nullptr;
}

// 空对象命中：点击锚点附近（约 12px 半径）即可选中/拖拽
static Layer* pick_null(Scene& scene, float cx, float cy, const SceneCamera& cam, float aspect,
                        const ScreenToWorldZ0& z0, int canvas_w, int canvas_h) {
    using namespace DirectX;
    for (auto& l : scene.layers()) {
        if (!l->is_null || !l->visible) continue;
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
    using namespace DirectX;
    const float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    ImVec2 pts[4];
    for (int i = 0; i < 4; ++i) {
        float sx, sy;
        if (!l->is_3d) {
            XMVECTOR p = XMVector3TransformCoord(XMVectorSet(corners[i][0], corners[i][1], 0, 1), l->screen_matrix_with_parent(scene));
            float cx = XMVectorGetX(p), cy = XMVectorGetY(p);
            sx = img_min.x + cx / canvas_w * img_size.x;
            sy = img_min.y + cy / canvas_h * img_size.y;
        } else {
            XMMATRIX wvp = l->world_matrix_with_parent(scene, z0) * cam.view_proj(aspect);
            XMVECTOR clip = XMVector4Transform(XMVectorSet(corners[i][0], corners[i][1], 0, 1), wvp);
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
    using namespace DirectX;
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
    using namespace DirectX;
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
    using namespace DirectX;
    for (auto& l : scene.layers()) {
        if (!l->is_audio || !l->is_3d || !l->visible) continue;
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

static void build_preview_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                                ID3D11ShaderResourceView* scene_srv, int canvas_w, int canvas_h) {
    using namespace DirectX;
    ImGui::Begin(tr("panel.preview"), nullptr, kFixedFlags);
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

        // 左键点选（WYSIWYG 命中测试）
        if (hovering && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImVec2 m = ImGui::GetMousePos();
            float cx = (m.x - img_min.x) / img_size.x * canvas_w;
            float cy = (m.y - img_min.y) / img_size.y * canvas_h;
            float ndc_x = (cx / canvas_w) * 2.0f - 1.0f;
            float ndc_y = 1.0f - (cy / canvas_h) * 2.0f;
            Layer* hit = pick_layer(scene, cx, cy, ndc_x, ndc_y, scene.camera, aspect, z0);
            if (!hit) hit = pick_null(scene, cx, cy, scene.camera, aspect, z0, canvas_w, canvas_h);
            if (!hit) hit = pick_audio(scene, cx, cy, scene.camera, aspect, z0, canvas_w, canvas_h);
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
                    CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = l->id;
                    c.x = l->x + d.x * scx; c.y = l->y + d.y * scy;
                    c.w = l->w; c.h = l->h; c.rot = l->rot_deg;
                    queue.push(c);
                } else {
                    ImVec2 m = ImGui::GetMousePos();
                    float ndc_x = ((m.x - img_min.x) / img_size.x) * 2.0f - 1.0f;
                    float ndc_y = 1.0f - ((m.y - img_min.y) / img_size.y) * 2.0f;
                    XMVECTOR origin, dir;
                    make_pick_ray(scene.camera, aspect, ndc_x, ndc_y, origin, dir);
                    XMVECTOR lp = XMLoadFloat3(&l->position);
                    XMVECTOR n = XMVector3Normalize(XMLoadFloat3(&scene.camera.target) - XMLoadFloat3(&scene.camera.position));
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
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) { g_drag_layer = 0; g_drag_has_prev = false; }

        // 选中高亮（空对象画十字，3D 音频画青色标记，普通图层画边界框）
        if (st.selected != 0 && !st.camera_selected) {
            auto l = scene.layer(st.selected);
            if (l) {
                if (l->is_null) {
                    draw_null_marker(l.get(), &scene, scene.camera, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                } else if (l->is_audio && l->is_3d) {
                    draw_audio_marker(l.get(), &scene, scene.camera, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                } else {
                    draw_layer_outline(l.get(), &scene, scene.camera, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                }
            }
        }

        // 右键轨道 + 滚轮缩放
        bool changed = false;
        XMFLOAT3 pos = scene.camera.position;
        XMFLOAT3 tgt = scene.camera.target;
        ImVec2 rd = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right);
        if (hovering && (rd.x != 0.0f || rd.y != 0.0f)) {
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
        if (hovering && wheel != 0.0f) {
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
    }
    ImGui::End();
}

// ---- Scenes ----
static void build_scenes_panel(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                               SourceRegistry& registry,
                               std::vector<std::shared_ptr<Z2ZSource>>& sources,
                               std::vector<ID3D11ShaderResourceView*>& textures) {
    ImGui::Begin(tr("panel.scenes"), nullptr, kFixedFlags);

    for (int i = 0; i < (int)collection.scenes.size(); ++i) {
        bool active = (i == collection.active_index);
        ImGui::PushID(i);
        if (ImGui::Selectable(collection.scenes[i].name.c_str(), active)) {
            if (i != collection.active_index) {
                CompositionCommand c; c.type = CompositionCommand::Type::SwitchScene; c.index = i;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
        }
        ImGui::PopID();
    }

    char buf[128];
    memset(buf, 0, sizeof(buf));
    strncpy(buf, collection.scenes[collection.active_index].name.c_str(), sizeof(buf) - 1);
    if (ImGui::InputText(tr("scene.rename"), buf, sizeof(buf))) {
        CompositionCommand c; c.type = CompositionCommand::Type::RenameScene;
        c.index = collection.active_index; c.name = buf;
        queue.push(c);
    }

    if (ImGui::Button(tr("scene.new"))) {
        open_add_scene(st, collection);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("scene.delete"))) {
        CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = collection.active_index;
        queue.push(c); st.selected = 0; st.camera_selected = false;
    }

    // 场景集合导出/导入（.z2z 工程）
    ImGui::Separator();
    if (ImGui::Button(tr("project.save"))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
        ofn.lpstrDefExt = L"z2z";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
        if (GetSaveFileNameW(&ofn)) {
            std::wstring sp = ensure_z2z_ext(path);
            g_last_project_path = sp;
            if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
            else std::printf("[ui] save project failed\n");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("project.load"))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            g_last_project_path = path;
            if (load_project(path, collection, registry, sources, textures, g_dev)) {
                queue.clear(); st.selected = 0; st.camera_selected = false;
                std::printf("[ui] loaded project\n");
            } else {
                std::printf("[ui] load project failed\n");
            }
        }
    }
    ImGui::End();
}

// ---- Layers ----
static void build_layers_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                               std::vector<std::shared_ptr<Z2ZSource>>& sources,
                               SourceRegistry& registry,
                               std::vector<ID3D11ShaderResourceView*>& textures) {
    ImGui::Begin(tr("panel.layers"), nullptr, kFixedFlags);

    bool cam_sel = st.camera_selected;
    if (ImGui::Selectable(tr("camera.main"), cam_sel)) {
        st.camera_selected = true; st.selected = 0;
    }

    const auto& layers = scene.layers();
    for (size_t i = 0; i < layers.size(); ++i) {
        auto& l = layers[i];
        ImGui::PushID((int)l->id);
        bool selected = (l->id == st.selected && !st.camera_selected);
        std::string label = std::to_string(l->id) + ": " + l->name;
        float name_w = ImGui::GetContentRegionAvail().x - 235.0f;
        if (name_w < 40.0f) name_w = 40.0f;
        if (ImGui::Selectable(label.c_str(), selected, 0, ImVec2(name_w, 0.0f))) {
            st.selected = l->id; st.camera_selected = false;
        }
        ImGui::SameLine();
        bool is3d = l->is_3d;
        if (ImGui::Checkbox(tr("layer.3d"), &is3d)) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetIs3D; c.layer = l->id; c.flag = is3d;
            queue.push(c);
        }
        ImGui::SameLine();
        bool vis = l->visible;
        if (ImGui::Checkbox(tr("layer.vis"), &vis)) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetVisible; c.layer = l->id; c.flag = vis;
            queue.push(c);
        }
        ImGui::SetItemTooltip("%s", tr("layer.vis.tip"));
        ImGui::SameLine();
        float btn_sz = ImGui::GetFrameHeight() + 2.0f;
        if (ImGui::Button(tr("layer.up"), ImVec2(btn_sz, 0))) {
            CompositionCommand c; c.type = CompositionCommand::Type::MoveLayer; c.layer = l->id; c.dir = -1;
            queue.push(c);
        }
        ImGui::SetItemTooltip("%s", tr("layer.up.tip"));
        ImGui::SameLine();
        if (ImGui::Button(tr("layer.down"), ImVec2(btn_sz, 0))) {
            CompositionCommand c; c.type = CompositionCommand::Type::MoveLayer; c.layer = l->id; c.dir = +1;
            queue.push(c);
        }
        ImGui::SetItemTooltip("%s", tr("layer.down.tip"));
        ImGui::SameLine();
        if (ImGui::Button(tr("layer.delete"), ImVec2(btn_sz, 0))) {
            CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayer; c.layer = l->id;
            queue.push(c);
            if (st.selected == l->id) st.selected = 0;
        }
        ImGui::SetItemTooltip("%s", tr("layer.delete.tip"));
        ImGui::PopID();
    }

    ImGui::Separator();
    if (ImGui::Button(tr("btn.add"), ImVec2(-1.0f, 0.0f))) {
        ImGui::OpenPopup("AddLayerPopup");
    }
    if (ImGui::BeginPopup("AddLayerPopup")) {
        if (ImGui::MenuItem(tr("add.display_capture"))) {
            for (auto& s : sources) {
                if (dynamic_cast<DxgiCaptureSource*>(s.get())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = s->id;
                    queue.push(c);
                    break;
                }
            }
        }
        if (ImGui::MenuItem(tr("add.window_capture"))) {
            st.show_window_picker = true;
        }
        if (ImGui::MenuItem(tr("add.image"))) {
            st.import_image_requested = true;
        }
        if (ImGui::MenuItem(tr("add.null"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddNull; c.name = tr("null.default_name");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.audio_loopback"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddAudio;
            c.audio_kind = AudioCaptureKind::DesktopLoopback; c.name = tr("audio.loopback");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.audio_microphone"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddAudio;
            c.audio_kind = AudioCaptureKind::Microphone; c.name = tr("audio.microphone");
            queue.push(c);
        }
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("add.existing_sources"))) {
            for (auto& s : sources) {
                if (ImGui::MenuItem(s->name.c_str())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = s->id;
                    queue.push(c);
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    ImGui::End();

    // 图像导入延后到弹窗关闭后执行（避免在 Popup 菜单内打开原生文件框）
    if (st.import_image_requested) {
        st.import_image_requested = false;
        SourceId id = import_image(sources, registry, textures);
        if (id != 0) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = id;
            queue.push(c);
        }
    }
}

// ---- Properties ----
static void build_audio_panel(UIState& st, Layer* l, Scene& scene, CompositionCommandQueue& queue,
                              AudioMixer& mixer, const AppSettings& settings) {
    // 采集类型
    const char* kinds[] = {tr("audio.loopback"), tr("audio.microphone")};
    int kidx = (l->audio_kind == AudioCaptureKind::Microphone) ? 1 : 0;
    if (ImGui::Combo(tr("audio.kind"), &kidx, kinds, 2)) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = (kidx == 0) ? AudioCaptureKind::DesktopLoopback : AudioCaptureKind::Microphone;
        c.audio_device_id = ""; c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
        st.audio_devices_stale = true;   // 类型切换 → 缓存失效
    }

    // 设备选择（缓存列表，仅打开下拉时刷新；预览显示友好名称）
    bool loopback = (l->audio_kind == AudioCaptureKind::DesktopLoopback);
    std::string preview = l->audio_device_id.empty() ? tr("audio.default_device") : l->audio_device_id;
    if (!st.audio_devices_stale && st.audio_devices_kind == l->audio_kind) {
        for (auto& d : st.audio_devices)
            if (d.id == l->audio_device_id) { preview = d.name; break; }
    }
    if (ImGui::BeginCombo(tr("audio.device"), preview.c_str())) {
        if (st.audio_devices_stale || st.audio_devices_kind != l->audio_kind) {
            st.audio_devices = enum_audio_devices(loopback);
            st.audio_devices_kind = l->audio_kind;
            st.audio_devices_stale = false;
        }
        if (ImGui::Selectable(tr("audio.default_device"), l->audio_device_id.empty())) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
            c.audio_kind = l->audio_kind; c.audio_device_id = "";
            c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
            c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
            queue.push(c);
        }
        for (auto& d : st.audio_devices) {
            if (ImGui::Selectable(d.name.c_str(), l->audio_device_id == d.id)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
                c.audio_kind = l->audio_kind; c.audio_device_id = d.id;
                c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
                c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
                queue.push(c);
            }
        }
        ImGui::EndCombo();
    }

    // 音量 0%–200%
    float vol = l->audio_volume * 100.0f;
    if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
        c.audio_volume = vol / 100.0f; c.audio_muted = l->audio_muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
    }

    // 静音
    bool muted = l->audio_muted;
    if (ImGui::Checkbox(tr("audio.muted"), &muted)) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
        c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
        c.audio_volume = l->audio_volume; c.audio_muted = muted;
        c.audio_ref_dist = l->audio_ref_dist; c.audio_max_dist = l->audio_max_dist;
        queue.push(c);
    }

    // 实时 L/R 电平（内部平滑衰减，供电平表）
    auto lvl = mixer.get_level(l->id);
    ImGui::Text("L"); ImGui::SameLine();
    ImGui::ProgressBar(lvl.first, ImVec2(-1.0f, 12.0f), "");
    ImGui::Text("R"); ImGui::SameLine();
    ImGui::ProgressBar(lvl.second, ImVec2(-1.0f, 12.0f), "");

    // 3D 空间音频参数
    if (l->is_3d) {
        float refd = l->audio_ref_dist, maxd = l->audio_max_dist;
        bool c1 = ImGui::DragFloat(tr("audio.ref_dist"), &refd, 0.1f, 0.1f, 100.0f);
        bool c2 = ImGui::DragFloat(tr("audio.max_dist"), &maxd, 0.1f, refd + 0.1f, 200.0f);
        if (c1 || c2) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetAudio; c.layer = l->id;
            c.audio_kind = l->audio_kind; c.audio_device_id = l->audio_device_id;
            c.audio_volume = l->audio_volume; c.audio_muted = l->audio_muted;
            c.audio_ref_dist = refd; c.audio_max_dist = maxd;
            queue.push(c);
        }
        float lg, rg;
        AudioMixer::spatial_gain(l, &scene,
            reference_z0((float)settings.canvas_width, (float)settings.canvas_height), &lg, &rg);
        ImGui::Text(tr("audio.gain"), lg, rg);
    }
}

static void build_properties_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                                   const std::vector<std::shared_ptr<Z2ZSource>>& sources,
                                   AudioMixer& mixer, const AppSettings& settings) {
    ImGui::Begin(tr("panel.properties"), nullptr, kFixedFlags);

    if (st.camera_selected) {
        DirectX::XMFLOAT3 pos = scene.camera.position;
        DirectX::XMFLOAT3 tgt = scene.camera.target;
        float fov = scene.camera.fov_deg;
        bool changed = false;
        changed |= ImGui::DragFloat3(tr("prop.position"), &pos.x, 0.05f);
        changed |= ImGui::DragFloat3("Target", &tgt.x, 0.05f);
        changed |= ImGui::DragFloat("FOV", &fov, 1.0f, 10.0f, 120.0f);
        if (changed) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
            c.cam_pos = pos; c.cam_tgt = tgt; c.fov = fov;
            queue.push(c);
        }
        if (ImGui::Button(tr("menu.reset_camera"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
            c.cam_pos = DirectX::XMFLOAT3{0, 0, -5}; c.cam_tgt = DirectX::XMFLOAT3{0, 0, 0}; c.fov = 60;
            queue.push(c);
        }
        ImGui::End();
        return;
    }

    auto l = scene.layer(st.selected);
    if (!l) { ImGui::Text("%s", tr("prop.no_selection")); ImGui::End(); return; }

    char buf[128];
    memset(buf, 0, sizeof(buf));
    strncpy(buf, l->name.c_str(), sizeof(buf) - 1);
    if (ImGui::InputText(tr("prop.name"), buf, sizeof(buf))) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetName; c.layer = l->id; c.name = buf;
        queue.push(c);
    }

    if (l->is_null) {
        ImGui::TextDisabled("%s", tr("prop.null"));
    } else if (l->is_audio) {
        ImGui::TextDisabled("%s", tr("audio.layer"));
    } else {
        int src_idx = -1;
        for (int s = 0; s < (int)sources.size(); ++s) if (sources[s] == l->source) { src_idx = s; break; }
        if (source_combo(tr("source"), src_idx, sources)) {
            if (src_idx >= 0 && src_idx < (int)sources.size()) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetSource; c.layer = l->id; c.source = sources[src_idx]->id;
                queue.push(c);
            }
        }
    }

    // 音频面板（设备/音量/静音/电平/空间参数）
    if (l->is_audio) build_audio_panel(st, l.get(), scene, queue, mixer, settings);

    bool is3d = l->is_3d;
    if (ImGui::Checkbox(tr("prop.is_3d"), &is3d)) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetIs3D; c.layer = l->id; c.flag = is3d;
        queue.push(c);
    }

    // 父级（Parent）下拉：列出「无」+ 所有合法父级（过滤自身与子孙）
    std::string parent_label = tr("prop.parent_none");
    if (l->parent_id != 0) {
        auto p = scene.layer(l->parent_id);
        if (p) parent_label = std::to_string(p->id) + ": " + p->name;
    }
    if (ImGui::BeginCombo(tr("prop.parent"), parent_label.c_str())) {
        if (ImGui::Selectable(tr("prop.parent_none"), l->parent_id == 0)) {
            if (l->parent_id != 0) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetParent; c.layer = l->id; c.parent = 0;
                queue.push(c);
            }
        }
        for (auto& other : scene.layers()) {
            if (other->id == l->id) continue;
            if (scene.would_create_cycle(l->id, other->id)) continue;
            std::string label = std::to_string(other->id) + ": " + other->name;
            if (ImGui::Selectable(label.c_str(), l->parent_id == other->id)) {
                if (l->parent_id != other->id) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetParent; c.layer = l->id; c.parent = other->id;
                    queue.push(c);
                }
            }
        }
        ImGui::EndCombo();
    }

    if (l->is_3d) {
        DirectX::XMFLOAT3 pos = l->position, rot = l->rotation_deg, scl = l->scale, anc = l->anchor_point;
        bool changed = false;
        changed |= ImGui::DragFloat3(tr("prop.position"), &pos.x, 0.05f);
        changed |= ImGui::DragFloat3(tr("prop.rotation"), &rot.x, 1.0f);
        changed |= ImGui::DragFloat3(tr("prop.scale"), &scl.x, 0.05f, 0.01f, 100.0f);
        float uni = scl.x;
        if (ImGui::DragFloat(tr("prop.uniform_scale"), &uni, 0.05f, 0.01f, 100.0f)) {
            float f = scl.x > 0.0001f ? uni / scl.x : 1.0f;
            scl.x *= f; scl.y *= f; scl.z *= f;
            changed = true;
        }
        changed |= ImGui::DragFloat3(tr("prop.anchor"), &anc.x, 0.01f);
        if (changed) {
            CompositionCommand c; c.type = CompositionCommand::Type::Set3D; c.layer = l->id;
            c.pos = pos; c.rot3 = rot; c.scl = scl; c.anchor3 = anc;
            queue.push(c);
        }
    } else {
        float x = l->x, y = l->y, w = l->w, h = l->h, rot = l->rot_deg;
        bool anchor = l->anchor_to_world;
        bool changed = false;
        ImGui::Checkbox(tr("prop.lock_aspect"), &st.lock_aspect);
        changed |= ImGui::DragFloat(tr("prop.x"), &x, 1.0f);
        changed |= ImGui::DragFloat(tr("prop.y"), &y, 1.0f);
        float bw = w, bh = h;
        if (ImGui::DragFloat(tr("prop.w"), &w, 1.0f, 1.0f, 10000.0f)) {
            changed = true;
            if (st.lock_aspect && bh > 0.0f) h = w * (bh / bw);
        }
        if (ImGui::DragFloat(tr("prop.h"), &h, 1.0f, 1.0f, 10000.0f)) {
            changed = true;
            if (st.lock_aspect && bw > 0.0f) w = h * (bw / bh);
        }
        changed |= ImGui::DragFloat(tr("prop.rot"), &rot, 1.0f, -180.0f, 180.0f);
        changed |= ImGui::Checkbox(tr("prop.anchor_to_world"), &anchor);
        if (changed) {
            CompositionCommand c; c.type = CompositionCommand::Type::Set2D; c.layer = l->id;
            c.x = x; c.y = y; c.w = w; c.h = h; c.rot = rot;
            queue.push(c);
            if (anchor != l->anchor_to_world) {
                CompositionCommand ca; ca.type = CompositionCommand::Type::SetAnchor; ca.layer = l->id; ca.flag = anchor;
                queue.push(ca);
            }
        }
    }
    ImGui::End();
}

// ---- Controls ----
static void build_controls_panel(Recorder& recorder, AppSettings& settings, UIState& st, ID3D11Texture2D* scene_tex) {
    ImGui::Begin(tr("panel.controls"), nullptr, kFixedFlags);

    if (!recorder.recording()) {
        if (ImGui::Button(tr("rec.start"), ImVec2(-1.0f, 0.0f))) {
            std::wstring path = make_recording_path(settings);
            recorder.start(path.c_str(), settings);
        }
    } else {
        if (recorder.paused()) {
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.3f, 1.0f), "%s  %.1fs",
                               tr("rec.paused"), recorder.elapsed_seconds());
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.2f, 0.2f, 1.0f), tr("rec.frames"),
                               recorder.elapsed_seconds(), (unsigned long long)recorder.frame_count());
        }
        std::wstring wp = recorder.current_path();
        size_t slash = wp.find_last_of(L"\\/");
        std::wstring base = (slash == std::wstring::npos) ? wp : wp.substr(slash + 1);
        ImGui::Text(tr("rec.file"), to_utf8(base).c_str());

        // OBS 风格：约 78% 蓝色停止 + 右侧方形暂停/恢复
        float avail = ImGui::GetContentRegionAvail().x;
        float stop_w = avail * 0.78f;
        float btn_w = avail - stop_w - ImGui::GetStyle().ItemSpacing.x;
        if (btn_w < 24.0f) btn_w = 24.0f;
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.42f, 0.90f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.52f, 1.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.32f, 0.80f, 1.0f));
        if (ImGui::Button(tr("rec.stop"), ImVec2(stop_w, 0.0f))) recorder.stop();
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button("##pause", ImVec2(btn_w, 0.0f))) recorder.toggle_pause();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", recorder.paused() ? tr("rec.resume") : tr("rec.pause"));
        // 在方形按钮中心画矢量符号：暂停双竖条 || / 恢复实心右三角 ▶
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pmin = ImGui::GetItemRectMin(), pmax = ImGui::GetItemRectMax();
        ImVec2 c((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
        float s = 5.0f, gap = 2.5f;
        if (recorder.paused()) {
            dl->AddTriangleFilled(ImVec2(c.x - s * 0.6f, c.y - s), ImVec2(c.x - s * 0.6f, c.y + s), ImVec2(c.x + s, c.y), IM_COL32(255, 255, 255, 255));
        } else {
            dl->AddRectFilled(ImVec2(c.x - gap - s, c.y - s), ImVec2(c.x - gap, c.y + s), IM_COL32(255, 255, 255, 255));
            dl->AddRectFilled(ImVec2(c.x + gap, c.y - s), ImVec2(c.x + gap + s, c.y + s), IM_COL32(255, 255, 255, 255));
        }
    }

    // 截屏
    if (ImGui::Button(tr("rec.screenshot"), ImVec2(-1.0f, 0.0f))) {
        std::wstring dir = recordings_dir(settings);
        std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &t);
        wchar_t ts[64] = {};
        swprintf(ts, 64, L"%04d-%02d-%02d_%02d-%02d-%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        std::wstring path = dir + L"\\screenshot_" + ts + L".png";
        if (save_screenshot_png(g_ctx, scene_tex, (UINT)settings.canvas_width, (UINT)settings.canvas_height, path.c_str())) {
            snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("rec.screenshot_saved"));
            st.status_msg_until = ImGui::GetTime() + 3.0;
            std::printf("[ui] screenshot saved: %ls\n", path.c_str());
        }
    }

    if (ImGui::Button(tr("menu.open_recordings"), ImVec2(-1.0f, 0.0f))) {
        std::wstring dir = recordings_dir(settings);
        HINSTANCE r = ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32) std::printf("[ui] open recordings failed (%ld), path: %ls\n", (long)(INT_PTR)r, dir.c_str());
    }
    if (ImGui::Button(tr("menu.settings"), ImVec2(-1.0f, 0.0f))) {
        st.settings_backup = settings;
        st.show_settings = true;
    }
    ImGui::End();
}

// ---- 菜单栏 ----
static void build_menu_bar(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                           SourceRegistry& registry, std::vector<std::shared_ptr<Z2ZSource>>& sources,
                           std::vector<ID3D11ShaderResourceView*>& textures,
                           AppSettings& settings) {
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu(tr("menu.file"))) {
            if (ImGui::MenuItem(tr("menu.new_project"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::NewProject;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            if (ImGui::MenuItem(tr("menu.open_project"))) {
                wchar_t path[MAX_PATH] = {};
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) {
                    g_last_project_path = path;
                    if (load_project(path, collection, registry, sources, textures, g_dev)) {
                        queue.clear(); st.selected = 0; st.camera_selected = false;
                        std::printf("[ui] loaded project\n");
                    }
                }
            }
            if (ImGui::MenuItem(tr("menu.save_project"))) {
                wchar_t path[MAX_PATH] = {};
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
                ofn.lpstrDefExt = L"z2z";
                ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
                if (GetSaveFileNameW(&ofn)) {
                    std::wstring sp = ensure_z2z_ext(path);
                    g_last_project_path = sp;
                    if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("menu.open_recordings"))) {
                std::wstring dir = recordings_dir(settings);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::MenuItem(tr("menu.settings"))) { st.settings_backup = settings; st.show_settings = true; }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("menu.exit"))) PostQuitMessage(0);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.edit"))) {
            bool can_copy = !st.camera_selected && st.selected != 0;
            if (ImGui::MenuItem(tr("menu.copy_layer"), nullptr, false, can_copy)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DuplicateLayer; c.layer = st.selected;
                queue.push(c);
            }
            if (ImGui::MenuItem(tr("menu.reset_camera"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetCamera;
                c.cam_pos = DirectX::XMFLOAT3{0, 0, -5}; c.cam_tgt = DirectX::XMFLOAT3{0, 0, 0}; c.fov = 60;
                queue.push(c);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.scene"))) {
            if (ImGui::MenuItem(tr("menu.new_scene"))) {
                open_add_scene(st, collection);
            }
            if (ImGui::MenuItem(tr("menu.delete_scene"), nullptr, false, collection.scenes.size() > 1)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = collection.active_index;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.view"))) {
            ImGui::MenuItem(tr("menu.status_bar"), nullptr, &st.show_status_bar);
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
}

// ---- Settings 弹窗 ----
static void apply_settings(const AppSettings& s) {
    SetWindowDisplayAffinity(g_hwnd, s.hide_from_capture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
}

static void build_settings_modal(UIState& st, AppSettings& settings, Recorder& recorder) {
    if (!st.show_settings) return;
    ImGui::OpenPopup(tr("settings.title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("settings.title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        bool recording = recorder.recording();

        ImGui::BeginChild("##nav", ImVec2(110, 220));
        if (ImGui::Selectable(tr("settings.general"), st.settings_page == 0)) st.settings_page = 0;
        if (ImGui::Selectable(tr("settings.video"), st.settings_page == 1)) st.settings_page = 1;
        if (ImGui::Selectable(tr("settings.output"), st.settings_page == 2)) st.settings_page = 2;
        if (ImGui::Selectable(tr("settings.audio"), st.settings_page == 3)) st.settings_page = 3;
        ImGui::EndChild();
        ImGui::SameLine();

        ImGui::BeginChild("##content", ImVec2(360, 220));
        if (st.settings_page == 0) {
            ImGui::Checkbox(tr("settings.hide_from_capture"), &settings.hide_from_capture);
            ImGui::Checkbox(tr("settings.check_updates"), &settings.check_updates);
            const char* langs[] = {"中文", "English"};
            int lidx = (settings.language == "en-US") ? 1 : 0;
            if (ImGui::Combo(tr("settings.language"), &lidx, langs, 2)) {
                settings.language = (lidx == 0) ? "zh-CN" : "en-US";
                i18n_load(settings.language);
                SetWindowTextW(g_hwnd, wide_from_utf8(app_window_title()).c_str());
            }
        } else if (st.settings_page == 1) {
            if (recording) {
                ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s", tr("settings.recording_locked"));
            } else {
                const char* presets[] = {"1280x720", "1920x1080", "2560x1440"};
                int pidx = 0;
                if (settings.canvas_width == 1920 && settings.canvas_height == 1080) pidx = 1;
                else if (settings.canvas_width == 2560 && settings.canvas_height == 1440) pidx = 2;
                if (ImGui::Combo(tr("settings.canvas"), &pidx, presets, 3)) {
                    if (pidx == 0) { settings.canvas_width = 1280; settings.canvas_height = 720; }
                    else if (pidx == 1) { settings.canvas_width = 1920; settings.canvas_height = 1080; }
                    else { settings.canvas_width = 2560; settings.canvas_height = 1440; }
                }
                const char* fpsv[] = {"30", "60"};
                int fidx = (settings.fps == 30) ? 0 : 1;
                if (ImGui::Combo(tr("settings.fps"), &fidx, fpsv, 2)) settings.fps = (fidx == 0) ? 30 : 60;
            }
        } else if (st.settings_page == 2) {
            if (recording) {
                ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s", tr("settings.recording_locked"));
            } else {
                char dirbuf[512];
                memset(dirbuf, 0, sizeof(dirbuf));
                strncpy(dirbuf, settings.recording_dir.c_str(), sizeof(dirbuf) - 1);
                if (ImGui::InputText(tr("settings.recording_dir"), dirbuf, sizeof(dirbuf))) settings.recording_dir = dirbuf;
                ImGui::SameLine();
                if (ImGui::Button(tr("settings.browse"))) {
                    std::wstring dir;
                    if (pick_folder(dir)) settings.recording_dir = utf8_from_wide(dir);
                }

                const char* encoders[] = {"libx264", "h264_nvenc", "h264_amf", "h264_qsv"};
                int eidx = 0;
                for (int i = 0; i < 4; ++i) if (settings.encoder == encoders[i]) { eidx = i; break; }
                if (ImGui::Combo(tr("settings.encoder"), &eidx, encoders, 4)) settings.encoder = encoders[eidx];

                const char* rc[] = {"CRF", "CBR"};
                int ridx = (settings.rate_control == "CBR") ? 1 : 0;
                if (ImGui::Combo(tr("settings.rate_control"), &ridx, rc, 2)) settings.rate_control = (ridx == 0) ? "CRF" : "CBR";

                ImGui::SliderInt(tr("settings.crf"), &settings.crf, 0, 51);
                ImGui::SliderInt(tr("settings.bitrate"), &settings.bitrate_kbps, 500, 50000);

                const char* cont[] = {"mp4", "mkv"};
                int cidx = (settings.container == "mkv") ? 1 : 0;
                if (ImGui::Combo(tr("settings.container"), &cidx, cont, 2)) settings.container = (cidx == 0) ? "mp4" : "mkv";
            }
        } else if (st.settings_page == 3) {
            ImGui::TextDisabled("48 kHz, 2ch (stereo)");
            const char* abr[] = {"128", "192", "320"};
            int aidx = (settings.audio_bitrate_kbps == 128) ? 0 : (settings.audio_bitrate_kbps == 320 ? 2 : 1);
            if (ImGui::Combo(tr("settings.audio_bitrate"), &aidx, abr, 3))
                settings.audio_bitrate_kbps = (aidx == 0) ? 128 : (aidx == 2 ? 320 : 192);
            ImGui::Checkbox(tr("settings.audio_recording"), &settings.enable_audio_recording);
        }
        ImGui::EndChild();

        if (ImGui::Button(tr("settings.ok"))) {
            save_settings(settings, settings_path().c_str());
            apply_settings(settings);
            st.show_settings = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("settings.cancel"))) {
            settings = st.settings_backup;
            st.show_settings = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("settings.apply"))) {
            save_settings(settings, settings_path().c_str());
            apply_settings(settings);
        }
        ImGui::EndPopup();
    }
    if (!open) { settings = st.settings_backup; st.show_settings = false; }
}

// ---- 状态栏 ----
static void build_status_bar(const SceneCollection& collection, const AppSettings& settings, const Recorder& recorder, UIState& st) {
    ImGui::Begin("##status", nullptr, kFixedFlags | ImGuiWindowFlags_NoTitleBar);
    if (st.status_msg[0] != '\0' && ImGui::GetTime() < st.status_msg_until) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", st.status_msg);
    } else {
        const char* scn = collection.active() ? collection.active()->name.c_str() : "?";
        const char* rstate = recorder.paused() ? tr("status.paused")
                          : (recorder.recording() ? tr("status.rec") : tr("status.idle"));
        ImGui::Text(tr("status.fmt"), scn, settings.canvas_width, settings.canvas_height,
                    settings.fps, rstate);
    }
    ImGui::End();
}

// ---- 快捷键 ----
static void handle_shortcuts(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                             const std::vector<std::shared_ptr<Z2ZSource>>& source_list, History& history) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || st.show_settings || st.show_window_picker || st.show_add_scene) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayer; c.layer = st.selected;
        queue.push(c); st.selected = 0;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::DuplicateLayer; c.layer = st.selected;
        queue.push(c);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (g_last_project_path.empty()) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"Z2z Project (*.z2z)\0*.z2z\0All Files (*.*)\0*.*\0";
            ofn.lpstrDefExt = L"z2z";
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            if (GetSaveFileNameW(&ofn)) {
                std::wstring sp = ensure_z2z_ext(path);
                g_last_project_path = sp;
                if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
            }
        } else {
            std::wstring sp = ensure_z2z_ext(g_last_project_path);
            if (save_project(sp.c_str(), collection)) std::printf("[ui] saved project\n");
        }
    }
    // Ctrl+Z 撤销 / Ctrl+Y 重做
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        std::string snap;
        if (history.undo(serialize_collection(collection), snap)) {
            deserialize_collection(snap, collection, source_list);
            st.selected = 0; st.camera_selected = false;
        }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        std::string snap;
        if (history.redo(serialize_collection(collection), snap)) {
            deserialize_collection(snap, collection, source_list);
            st.selected = 0; st.camera_selected = false;
        }
    }
}

// ---- 可拖拽分割条 ----
static bool splitter(const char* id, const ImVec2& pos, const ImVec2& size,
                     ImGuiMouseCursor cursor, float* value, float min_v, float max_v) {
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::Begin(id, nullptr, kFixedFlags | ImGuiWindowFlags_NoTitleBar |
                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    ImGui::InvisibleButton(id, size);
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();
    if (hovered || active) ImGui::SetMouseCursor(cursor);
    if (active) {
        float delta = (cursor == ImGuiMouseCursor_ResizeNS) ? ImGui::GetIO().MouseDelta.y : ImGui::GetIO().MouseDelta.x;
        float nv = *value + delta;
        if (nv < min_v) nv = min_v;
        if (nv > max_v) nv = max_v;
        *value = nv;
    }
    ImU32 col = (hovered || active) ? IM_COL32(255, 200, 40, 170) : IM_COL32(70, 70, 82, 130);
    ImGui::GetWindowDrawList()->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), col);
    ImGui::End();
    return active;
}

// ---- 「添加场景」模态弹窗 ----
static void open_add_scene(UIState& st, const SceneCollection& collection) {
    int n = (int)collection.scenes.size() + 1;
    snprintf(st.add_scene_name, sizeof(st.add_scene_name), "%s %d", tr("scene.default_name"), n);
    st.add_scene_focus = true;
    st.show_add_scene = true;
}

static void build_add_scene_modal(UIState& st, CompositionCommandQueue& queue) {
    if (!st.show_add_scene) return;
    ImGui::OpenPopup(tr("scene.add_title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("scene.add_title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s", tr("scene.add_prompt"));
        ImGui::SetNextItemWidth(260.0f);
        if (st.add_scene_focus) {
            ImGui::SetKeyboardFocusHere(-1);   // 自动聚焦并全选
            st.add_scene_focus = false;
        }
        bool enter = ImGui::InputText("##add_scene_name", st.add_scene_name, sizeof(st.add_scene_name),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        bool name_empty = (st.add_scene_name[0] == '\0');
        bool confirm = false;
        if (name_empty) ImGui::BeginDisabled();
        if (ImGui::Button(tr("scene.add_ok"))) confirm = true;
        if (name_empty) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("scene.add_cancel"))) st.show_add_scene = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) st.show_add_scene = false;
        if (enter && !name_empty) confirm = true;
        if (confirm && !name_empty) {
            CompositionCommand c; c.type = CompositionCommand::Type::NewScene; c.name = st.add_scene_name;
            queue.push(c);
            st.show_add_scene = false;
            st.selected = 0; st.camera_selected = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_add_scene = false;
}

// ---- 更新提示弹窗 ----
static void build_update_modal(UIState& st, AppSettings& settings, const std::shared_ptr<UpdateInfo>& update_info) {
    if (!update_info) return;
    bool avail = false, chk = false;
    std::string ver, url, body;
    update_info->snapshot(avail, chk, ver, url, body);
    if (!avail) return;

    if (!st.update_seen) {   // 本会话首次检测到 → 打开
        st.update_seen = true;
        st.show_update = true;
    }
    if (!st.show_update) return;

    ImGui::OpenPopup(tr("update.title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("update.title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s", tr("update.current"), kAppVersion);
        ImGui::Text("%s", tr("update.new"), ver.c_str());
        ImGui::BeginChild("##update_body", ImVec2(420.0f, 180.0f), true);
        ImGui::TextWrapped("%s", body.c_str());
        ImGui::EndChild();

        if (ImGui::Button(tr("update.open"))) {
            ShellExecuteW(nullptr, L"open", wide_from_utf8(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            st.show_update = false;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("update.close"))) st.show_update = false;
        ImGui::SameLine();
        if (ImGui::Button(tr("update.ignore"))) {
            settings.ignored_update_version = ver;
            save_settings(settings, settings_path().c_str());
            st.show_update = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_update = false;
}

void ui_build(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
              std::vector<std::shared_ptr<Z2ZSource>>& source_list,
              SourceRegistry& registry,
              std::vector<ID3D11ShaderResourceView*>& textures,
              Recorder& recorder,
              ID3D11ShaderResourceView* scene_srv,
              ID3D11Texture2D* scene_tex,
              AppSettings& settings,
              History& history,
              AudioMixer& mixer,
              const std::shared_ptr<UpdateInfo>& update_info) {
    build_menu_bar(st, collection, queue, registry, source_list, textures, settings);
    handle_shortcuts(st, collection, queue, source_list, history);

    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    float cw = (float)(rc.right - rc.left), ch = (float)(rc.bottom - rc.top);
    if (cw < 400.0f || ch < 300.0f) return;

    Scene* scene = collection.active();
    if (!scene) return;

    const float menu_h = 26.0f;
    const float status_h = st.show_status_bar ? 28.0f : 0.0f;

    float props_w = settings.ui_props_w;
    float bottom_h = settings.ui_bottom_h;
    float scenes_w = settings.ui_scenes_w;
    float layers_w = settings.ui_layers_w;

    // 夹取到合理范围（防拖没）
    if (props_w < 200.0f) props_w = 200.0f;
    if (props_w > cw - 300.0f) props_w = cw - 300.0f;
    if (bottom_h < 120.0f) bottom_h = 120.0f;
    float bottom_max = ch - menu_h - status_h - 150.0f;
    if (bottom_h > bottom_max) bottom_h = bottom_max;
    if (scenes_w < 100.0f) scenes_w = 100.0f;
    float scenes_max = cw - 200.0f;
    if (scenes_w > scenes_max) scenes_w = scenes_max;
    if (layers_w < 100.0f) layers_w = 100.0f;
    float layers_max = cw - scenes_w - 100.0f;
    if (layers_w > layers_max) layers_w = layers_max;

    const float main_h = ch - menu_h - bottom_h - status_h;
    const float bottom_y = ch - bottom_h - status_h;

    ImGui::SetNextWindowPos(ImVec2(0, menu_h), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(cw - props_w, main_h), ImGuiCond_Always);
    build_preview_panel(st, *scene, queue, scene_srv, settings.canvas_width, settings.canvas_height);

    ImGui::SetNextWindowPos(ImVec2(cw - props_w, menu_h), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(props_w, main_h), ImGuiCond_Always);
    build_properties_panel(st, *scene, queue, source_list, mixer, settings);

    ImGui::SetNextWindowPos(ImVec2(0, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(scenes_w, bottom_h), ImGuiCond_Always);
    build_scenes_panel(st, collection, queue, registry, source_list, textures);

    ImGui::SetNextWindowPos(ImVec2(scenes_w, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(layers_w, bottom_h), ImGuiCond_Always);
    build_layers_panel(st, *scene, queue, source_list, registry, textures);

    ImGui::SetNextWindowPos(ImVec2(scenes_w + layers_w, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(cw - scenes_w - layers_w, bottom_h), ImGuiCond_Always);
    build_controls_panel(recorder, settings, st, scene_tex);

    if (st.show_status_bar) {
        ImGui::SetNextWindowPos(ImVec2(0, ch - status_h), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(cw, status_h), ImGuiCond_Always);
        build_status_bar(collection, settings, recorder, st);
    }

    // 4 条分割条（最后绘制，置于顶层）；拖拽结束后持久化到 config.json
    static bool s_layout_active = false;
    bool any_active = false;
    any_active |= splitter("##sp_h", ImVec2(0, bottom_y - 3.0f), ImVec2(cw, 6.0f), ImGuiMouseCursor_ResizeNS, &settings.ui_bottom_h, 120.0f, bottom_max);
    any_active |= splitter("##sp_v", ImVec2(cw - props_w - 3.0f, menu_h), ImVec2(6.0f, main_h), ImGuiMouseCursor_ResizeEW, &settings.ui_props_w, 200.0f, cw - 300.0f);
    any_active |= splitter("##sp_b1", ImVec2(scenes_w - 3.0f, bottom_y), ImVec2(6.0f, bottom_h), ImGuiMouseCursor_ResizeEW, &settings.ui_scenes_w, 100.0f, scenes_max);
    any_active |= splitter("##sp_b2", ImVec2(scenes_w + layers_w - 3.0f, bottom_y), ImVec2(6.0f, bottom_h), ImGuiMouseCursor_ResizeEW, &settings.ui_layers_w, 100.0f, layers_max);
    if (s_layout_active && !any_active) {
        save_settings(settings, settings_path().c_str());
    }
    s_layout_active = any_active;

    if (st.show_window_picker) {
        ImGui::Begin("Add Window", &st.show_window_picker);
        auto wins = enum_visible_windows(g_hwnd);
        for (auto& w : wins) {
            std::string t = to_utf8(w.title);
            if (ImGui::Selectable(t.c_str())) {
                auto src = std::make_shared<WindowCaptureSource>();
                src->name = t;
                if (src->init(g_dev, g_ctx, w.hwnd)) {
                    registry.add(src);
                    source_list.push_back(src);
                    CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = src->id;
                    queue.push(c);
                }
                st.show_window_picker = false;
            }
        }
        if (wins.empty()) ImGui::Text("%s", tr("no_windows"));
        ImGui::End();
    }

    build_settings_modal(st, settings, recorder);
    build_add_scene_modal(st, queue);
    build_update_modal(st, settings, update_info);
}

} // namespace z2z
