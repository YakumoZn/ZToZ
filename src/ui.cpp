#include "ui.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "image.h"
#include "project.h"
#include "output.h"
#include "capture.h"
#include "window_capture.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include "browser_installer.h"
#include "i18n.h"
#include "version.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>
#include <cmath>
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
static void open_comp_modal(UIState& st, const SceneCollection& collection, int edit_scene);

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
static bool g_cam_drag = false;   // 右键拖摄像机手势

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
            if (!l->visible || (!l->source && !l->is_comp)) continue;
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
                if (!l->visible || (!l->source && !l->is_comp)) continue;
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

static std::vector<float> g_snap_guides_x, g_snap_guides_y;

// 2D 拖动吸附：返回吸附后的 x/y，并记录本帧参考线（画布坐标）
static void snap_2d(Scene& scene, LayerId self_id, float& x, float& y, float w, float h, float cw, float ch) {
    const float TH = 8.0f;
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

static void build_preview_panel(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                                ID3D11ShaderResourceView* scene_srv, int canvas_w, int canvas_h,
                                const AppSettings& settings) {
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
                    draw_null_marker(l.get(), &scene, scene.camera, aspect, z0, img_min, img_size, canvas_w, canvas_h);
                } else if (l->is_audio) {
                    if (l->is_3d)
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
        g_cam_drag = hovering && ImGui::IsMouseDragging(ImGuiMouseButton_Right);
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
        // 右键上下文菜单
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem(tr("scene.comp_settings"))) {
                open_comp_modal(st, collection, i);
            }
            if (ImGui::MenuItem(tr("scene.rename"))) {
                st.rename_scene_index = i;
                snprintf(st.rename_scene_name, sizeof(st.rename_scene_name), "%s", collection.scenes[i].name.c_str());
                st.rename_scene_focus = true;
                st.show_rename_scene = true;
            }
            if (ImGui::MenuItem(tr("scene.duplicate"))) {
                CompositionCommand c; c.type = CompositionCommand::Type::DuplicateScene; c.index = i;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            bool last = ((int)collection.scenes.size() <= 1);
            if (ImGui::MenuItem(tr("scene.delete"), nullptr, false, !last)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = i;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }

    if (ImGui::Button(tr("scene.new"), ImVec2(-1.0f, 0.0f))) {
        open_comp_modal(st, collection, -1);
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
static void build_layers_panel(UIState& st, Scene& scene, SceneCollection& collection,
                               CompositionCommandQueue& queue,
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
        if (ImGui::MenuItem(tr("add.audio_capture"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddAudio;
            c.audio_kind = AudioCaptureKind::DesktopLoopback; c.name = tr("add.audio_capture");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.solid"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddSolid;
            c.name = tr("add.solid");
            c.solid_color[0] = 1.0f; c.solid_color[1] = 1.0f; c.solid_color[2] = 1.0f; c.solid_color[3] = 1.0f;
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.text"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddText;
            c.name = tr("add.text");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.media"))) {
            st.import_media_requested = true;
        }
        if (ImGui::MenuItem(tr("add.browser"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddBrowser;
            c.name = tr("add.browser");
            queue.push(c);
        }
        // 合成（嵌套场景）二级菜单：过滤当前场景自身与会导致循环嵌套的场景
        if (ImGui::BeginMenu(tr("add.comp"))) {
            bool any = false;
            SceneId cur_id = scene.id;
            for (auto& s : collection.scenes) {
                if (s.id == cur_id) continue;
                if (collection.would_create_scene_cycle(cur_id, s.id)) continue;
                any = true;
                if (ImGui::MenuItem(s.name.c_str())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddComp;
                    c.nested_scene = s.id; c.name = s.name;
                    queue.push(c);
                }
            }
            if (!any) ImGui::TextDisabled("%s", tr("add.comp_none"));
            ImGui::EndMenu();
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

    // 媒体源选择延后到弹窗关闭后执行
    if (st.import_media_requested) {
        st.import_media_requested = false;
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Media\0*.mp4;*.mkv;*.mov;*.avi;*.wmv;*.webm;*.mp3;*.wav;*.m4a;*.flac\0All Files\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            MediaProps mp;
            mp.file_path = to_utf8(path);
            CompositionCommand c; c.type = CompositionCommand::Type::AddMedia;
            c.media_props = mp;
            c.name = "Media";
            queue.push(c);
        }
    }
}

// ---- Properties ----
static void build_audio_panel(UIState& st, Layer* l, Scene& scene, CompositionCommandQueue& queue,
                              AudioMixer& mixer, int canvas_w, int canvas_h) {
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
            reference_z0((float)canvas_w, (float)canvas_h), &lg, &rg);
        ImGui::Text(tr("audio.gain"), lg, rg);
    }
}

// 文本图层属性面板（OBS 风格核心设置，走命令队列支持撤销）
static void build_text_panel(Layer* l, CompositionCommandQueue& queue) {
    static const char* kFonts[] = {
        "Microsoft YaHei", "SimSun", "SimHei", "KaiTi", "FangSong",
        "Arial", "Times New Roman", "Consolas", "Courier New"
    };
    static const int kFontCount = 9;

    TextProps p = l->text_props;
    bool changed = false;

    // 字体（常用快捷下拉 + 自定义输入）
    int font_sel = -1;
    for (int i = 0; i < kFontCount; ++i)
        if (p.font_name == kFonts[i]) { font_sel = i; break; }
    bool font_custom = (font_sel < 0);
    if (ImGui::BeginCombo(tr("text.font"), p.font_name.c_str())) {
        if (ImGui::Selectable(tr("text.font_custom"), font_custom)) { font_custom = true; changed = true; }
        for (int i = 0; i < kFontCount; ++i) {
            if (ImGui::Selectable(kFonts[i], font_sel == i)) { p.font_name = kFonts[i]; font_custom = false; changed = true; }
        }
        ImGui::EndCombo();
    }
    if (font_custom) {
        char fbuf[128];
        memset(fbuf, 0, sizeof(fbuf));
        strncpy(fbuf, p.font_name.c_str(), sizeof(fbuf) - 1);
        if (ImGui::InputText(tr("text.font_name"), fbuf, sizeof(fbuf))) { p.font_name = fbuf; changed = true; }
    }

    if (ImGui::SliderInt(tr("text.size"), &p.font_size, 12, 256)) changed = true;
    if (ImGui::Checkbox(tr("text.bold"), &p.bold)) changed = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("text.italic"), &p.italic)) changed = true;

    // 内容：多行文本，或「从文件读取」每秒热更新
    if (ImGui::Checkbox(tr("text.read_file"), &p.read_from_file)) changed = true;
    if (p.read_from_file) {
        char fbuf[512];
        memset(fbuf, 0, sizeof(fbuf));
        strncpy(fbuf, p.file_path.c_str(), sizeof(fbuf) - 1);
        if (ImGui::InputText(tr("text.file"), fbuf, sizeof(fbuf))) { p.file_path = fbuf; changed = true; }
        ImGui::SameLine();
        if (ImGui::Button(tr("text.browse"))) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) { p.file_path = to_utf8(path); changed = true; }
        }
    } else {
        // 标签单独放上方，文本框占满整行宽度，避免右侧标签被截断
        ImGui::Text("%s", tr("text.content"));
        std::string buf = p.text;
        size_t cap = buf.size() + 64;
        if (cap < 1024) cap = 1024;
        buf.resize(cap);
        if (ImGui::InputTextMultiline("##text_body", &buf[0], buf.size(), ImVec2(-1.0f, 90.0f))) {
            p.text = buf.c_str();
            changed = true;
        }
    }

    // 自定义文本区（默认关闭：画布随文字自动撑开）
    if (ImGui::Checkbox(tr("text.custom_extents"), &p.custom_extents)) changed = true;
    if (p.custom_extents) {
        if (ImGui::DragInt(tr("text.extents_w"), &p.extents_w, 1.0f, 1, 16384)) changed = true;
        if (ImGui::DragInt(tr("text.extents_h"), &p.extents_h, 1.0f, 1, 16384)) changed = true;
        if (ImGui::Checkbox(tr("text.word_wrap"), &p.word_wrap)) changed = true;
    }

    if (ImGui::ColorEdit4(tr("text.color"), p.color)) changed = true;
    if (ImGui::Checkbox(tr("text.antialias"), &p.antialias)) changed = true;

    const char* aligns[] = {tr("text.align_left"), tr("text.align_center"), tr("text.align_right")};
    if (ImGui::Combo(tr("text.align"), &p.align, aligns, 3)) changed = true;

    if (ImGui::Checkbox(tr("text.outline"), &p.outline)) changed = true;
    if (p.outline) {
        if (ImGui::SliderInt(tr("text.outline_size"), &p.outline_size, 1, 20)) changed = true;
        if (ImGui::ColorEdit4(tr("text.outline_color"), p.outline_color)) changed = true;
    }

    if (ImGui::ColorEdit4(tr("text.background_color"), p.bg_color)) changed = true;

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetText; c.layer = l->id;
        c.text_props = p;
        queue.push(c);
    }
}

// 媒体源属性面板（OBS 风格核心设置，走命令队列支持撤销）
static void build_media_panel(Layer* l, CompositionCommandQueue& queue) {
    MediaProps p = l->media_props;
    bool changed = false;
    MediaSource* ms = dynamic_cast<MediaSource*>(l->source.get());

    char fbuf[512];
    memset(fbuf, 0, sizeof(fbuf));
    strncpy(fbuf, p.file_path.c_str(), sizeof(fbuf) - 1);
    if (ImGui::InputText(tr("media.file"), fbuf, sizeof(fbuf))) { p.file_path = fbuf; changed = true; }
    ImGui::SameLine();
    if (ImGui::Button(tr("text.browse"))) {
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Media\0*.mp4;*.mkv;*.mov;*.avi;*.wmv;*.webm;*.mp3;*.wav;*.m4a;*.flac\0All Files\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) { p.file_path = to_utf8(path); changed = true; }
    }

    if (ImGui::Checkbox(tr("media.loop"), &p.loop)) changed = true;
    if (ImGui::Checkbox(tr("media.restart"), &p.restart_on_activate)) changed = true;
    if (ImGui::Checkbox(tr("media.hw"), &p.hardware_decode)) changed = true;
    if (ImGui::Checkbox(tr("media.clear_on_end"), &p.clear_on_end)) changed = true;
    if (ImGui::Checkbox(tr("media.close_when_inactive"), &p.close_when_inactive)) changed = true;

    float speed = p.speed * 100.0f;
    if (ImGui::SliderFloat(tr("media.speed"), &speed, 25.0f, 200.0f, "%.0f%%")) { p.speed = speed / 100.0f; changed = true; }

    if (ms) {
        if (ImGui::Button(ms->playing() ? tr("media.pause") : tr("media.play"))) ms->toggle_play();
        ImGui::SameLine();
        if (ImGui::Button(tr("media.replay"))) ms->restart();

        double dur = ms->duration();
        double pos = ms->position();
        if (dur > 0.0) {
            float seek = (float)pos;
            if (ImGui::SliderFloat(tr("media.position"), &seek, 0.0f, (float)dur, "%.1f")) {
                ms->seek((double)seek);
            }
        } else {
            ImGui::Text("%.1fs", pos);
        }
    }

    float vol = p.volume * 100.0f;
    if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) { p.volume = vol / 100.0f; changed = true; }
    if (ImGui::Checkbox(tr("audio.muted"), &p.muted)) changed = true;

    if (ms) {
        float ml = 0.0f, mr = 0.0f;
        ms->get_level(ml, mr);
        ImGui::Text("L"); ImGui::SameLine();
        ImGui::ProgressBar(ml, ImVec2(-1.0f, 12.0f), "");
        ImGui::Text("R"); ImGui::SameLine();
        ImGui::ProgressBar(mr, ImVec2(-1.0f, 12.0f), "");
    }

    if (changed) {
        CompositionCommand c; c.type = CompositionCommand::Type::SetMedia; c.layer = l->id;
        c.media_props = p;
        queue.push(c);
    }
}

static void build_browser_panel(Layer* l, CompositionCommandQueue& queue) {
    BrowserProps p = l->browser_props;
    bool changed = false;
    BrowserSource* bs = dynamic_cast<BrowserSource*>(l->source.get());

    if (bs && !bs->available()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImVec4(1, 0.9f, 0.2f, 1), "%s", tr("browser.not_installed"));
        ImGui::PopTextWrapPos();

        BrowserInstallState ist = browser_install_snapshot();
        if (ist.status == BrowserInstallStatus::Idle || ist.status == BrowserInstallStatus::Failed) {
            if (ImGui::Button(tr("browser.download"))) browser_install_start();
            ImGui::SameLine();
            if (ImGui::Button(tr("browser.manual_download"))) {
                std::wstring page(kBrowserModuleReleasePage, kBrowserModuleReleasePage + strlen(kBrowserModuleReleasePage));
                ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ist.status == BrowserInstallStatus::Failed && !ist.error.empty())
                ImGui::TextWrapped("%s %s", tr("browser.install_failed"), ist.error.c_str());
        } else if (ist.status == BrowserInstallStatus::Downloading) {
            float frac = ist.total_bytes > 0 ? (float)((double)ist.downloaded_bytes / (double)ist.total_bytes) : 0.0f;
            ImGui::ProgressBar(frac, ImVec2(-1, 0));
            if (ist.total_bytes > 0)
                ImGui::Text("%.1f / %.1f MB", ist.downloaded_bytes / 1048576.0, ist.total_bytes / 1048576.0);
            else
                ImGui::Text("%.1f MB", ist.downloaded_bytes / 1048576.0);
            if (ImGui::Button(tr("browser.cancel"))) browser_install_cancel();
        } else if (ist.status == BrowserInstallStatus::Extracting) {
            ImGui::Text("%s", tr("browser.extracting"));
        }
    }

    if (ImGui::Checkbox(tr("browser.local_file"), &p.local_file)) changed = true;
    char buf[1024];
    if (p.local_file) {
        memset(buf, 0, sizeof(buf)); strncpy(buf, p.url.c_str(), sizeof(buf) - 1);
        if (ImGui::InputText(tr("browser.file"), buf, sizeof(buf))) { p.url = buf; changed = true; }
        ImGui::SameLine();
        if (ImGui::Button(tr("text.browse"))) {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
            ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"HTML\0*.html;*.htm\0All Files\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) { p.url = to_utf8(path); changed = true; }
        }
    } else {
        memset(buf, 0, sizeof(buf)); strncpy(buf, p.url.c_str(), sizeof(buf) - 1);
        if (ImGui::InputText(tr("browser.url"), buf, sizeof(buf))) { p.url = buf; changed = true; }
    }

    if (ImGui::DragInt(tr("browser.width"), &p.width, 1.0f, 64, 4096)) changed = true;
    if (ImGui::DragInt(tr("browser.height"), &p.height, 1.0f, 64, 4096)) changed = true;

    if (ImGui::Checkbox(tr("browser.control_audio"), &p.control_audio)) changed = true;
    if (p.control_audio) {
        float vol = p.volume * 100.0f;
        if (ImGui::SliderFloat(tr("audio.volume"), &vol, 0.0f, 200.0f, "%.0f%%")) { p.volume = vol / 100.0f; changed = true; }
        if (ImGui::Checkbox(tr("audio.muted"), &p.muted)) changed = true;
        if (bs) { float ml = 0, mr = 0; bs->get_level(ml, mr);
            ImGui::Text("L"); ImGui::SameLine(); ImGui::ProgressBar(ml, ImVec2(-1, 12), "");
            ImGui::Text("R"); ImGui::SameLine(); ImGui::ProgressBar(mr, ImVec2(-1, 12), ""); }
    }

    if (ImGui::Checkbox(tr("browser.custom_fps"), &p.use_custom_fps)) changed = true;
    if (p.use_custom_fps) { if (ImGui::DragInt(tr("browser.fps"), &p.fps, 1.0f, 1, 60)) changed = true; }

    ImGui::Text("%s", tr("browser.custom_css"));
    std::string css = p.custom_css; size_t cap = css.size() + 64; if (cap < 2048) cap = 2048; css.resize(cap);
    if (ImGui::InputTextMultiline("##css", &css[0], css.size(), ImVec2(-1, 70))) { p.custom_css = css.c_str(); changed = true; }

    if (ImGui::Checkbox(tr("browser.shutdown_inactive"), &p.shutdown_when_inactive)) changed = true;
    if (ImGui::Checkbox(tr("browser.refresh_on_activate"), &p.refresh_on_activate)) changed = true;

    if (changed) { CompositionCommand c; c.type = CompositionCommand::Type::SetBrowser; c.layer = l->id; c.browser_props = p; queue.push(c); }
    if (bs && ImGui::Button(tr("browser.reload"))) bs->reload();
}

static void build_properties_panel(UIState& st, Scene& scene, SceneCollection& collection,
                                   CompositionCommandQueue& queue,
                                   const std::vector<std::shared_ptr<Z2ZSource>>& sources,
                                   AudioMixer& mixer, int canvas_w, int canvas_h) {
    ImGui::Begin(tr("panel.properties"), nullptr, kFixedFlags);

    // 浏览器模块安装完成 → 免重启热生效：重新初始化所有 !available() 的 BrowserSource
    if (browser_install_consume_done()) {
        for (auto& s : collection.scenes)
            for (auto& lay : s.layers())
                if (lay->is_browser && lay->source) {
                    auto* bs = static_cast<BrowserSource*>(lay->source.get());
                    if (!bs->available()) bs->init(g_dev, lay->browser_props);
                }
    }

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
    } else if (l->is_solid) {
        // 纯色：ColorEdit4 修改颜色与透明度（走命令队列，支持撤销）
        float col[4] = {l->solid_color[0], l->solid_color[1], l->solid_color[2], l->solid_color[3]};
        if (ImGui::ColorEdit4(tr("solid.color"), col)) {
            CompositionCommand c; c.type = CompositionCommand::Type::SetSolidColor; c.layer = l->id;
            for (int i = 0; i < 4; ++i) c.solid_color[i] = col[i];
            queue.push(c);
        }
    } else if (l->is_comp) {
        // 嵌套合成：目标合成下拉（过滤当前场景自身与成环场景）
        std::string label = tr("prop.comp_none");
        Scene* target = collection.find_scene(l->nested_scene_id);
        if (target) label = target->name;
        if (ImGui::BeginCombo(tr("prop.comp_target"), label.c_str())) {
            if (ImGui::Selectable(tr("prop.comp_none"), l->nested_scene_id == 0)) {
                if (l->nested_scene_id != 0) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetCompTarget; c.layer = l->id;
                    c.nested_scene = 0;
                    queue.push(c);
                }
            }
            for (auto& s : collection.scenes) {
                if (s.id == scene.id) continue;
                if (collection.would_create_scene_cycle(scene.id, s.id)) continue;
                if (ImGui::Selectable(s.name.c_str(), l->nested_scene_id == s.id)) {
                    if (l->nested_scene_id != s.id) {
                        CompositionCommand c; c.type = CompositionCommand::Type::SetCompTarget; c.layer = l->id;
                        c.nested_scene = s.id;
                        queue.push(c);
                    }
                }
            }
            ImGui::EndCombo();
        }
    } else if (l->is_text) {
        build_text_panel(l.get(), queue);
    } else if (l->is_media) {
        build_media_panel(l.get(), queue);
    } else if (l->is_browser) {
        build_browser_panel(l.get(), queue);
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
    if (l->is_audio) build_audio_panel(st, l.get(), scene, queue, mixer, canvas_w, canvas_h);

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
    } else if (!l->is_audio) {
        // 2D 音频图层不显示无意义的 2D 变换控件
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
static void build_controls_panel(Recorder& recorder, AppSettings& settings, UIState& st, ID3D11Texture2D* scene_tex,
                                 const Scene* scene, int canvas_w, int canvas_h) {
    ImGui::Begin(tr("panel.controls"), nullptr, kFixedFlags);

    if (!recorder.recording()) {
        if (ImGui::Button(tr("rec.start"), ImVec2(-1.0f, 0.0f))) {
            AppSettings eff = settings;
            if (settings.follow_scene_resolution && scene) {
                eff.canvas_width = scene->width;
                eff.canvas_height = scene->height;
                eff.fps = scene->fps;
            }
            std::wstring path = make_recording_path(eff);
            if (!recorder.start(path.c_str(), eff)) {
                // 状态栏提示 + 前台模态框明确展示 last_error()
                const std::string& err = recorder.last_error();
                if (err == "ffmpeg.exe not found")
                    snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("rec.err_no_ffmpeg"));
                else
                    snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("rec.err_start"));
                st.status_msg_until = ImGui::GetTime() + 4.0;
                st.rec_error_msg = err;
                st.show_rec_error = true;
            }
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
        if (save_screenshot_png(g_ctx, scene_tex, (UINT)canvas_w, (UINT)canvas_h, path.c_str())) {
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
            if (ImGui::MenuItem(tr("menu.fit_canvas"), "Ctrl+F", false, !st.camera_selected && st.selected != 0)) {
                CompositionCommand c; c.type = CompositionCommand::Type::FitToCanvas; c.layer = st.selected;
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
                open_comp_modal(st, collection, -1);
            }
            if (ImGui::MenuItem(tr("menu.delete_scene"), nullptr, false, collection.scenes.size() > 1)) {
                CompositionCommand c; c.type = CompositionCommand::Type::DeleteScene; c.index = collection.active_index;
                queue.push(c); st.selected = 0; st.camera_selected = false;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("menu.view"))) {
            ImGui::MenuItem(tr("menu.status_bar"), nullptr, &st.show_status_bar);
            if (ImGui::MenuItem(tr("menu.snap_2d"), nullptr, &settings.snap_2d)) {
                save_settings(settings, settings_path().c_str());
            }
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
}

// ---- Settings 弹窗 ----
static void apply_settings(const AppSettings& s) {
    SetWindowDisplayAffinity(g_hwnd, s.hide_from_capture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
}

static void build_settings_modal(UIState& st, AppSettings& settings, Recorder& recorder, const Scene* scene) {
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
                ImGui::Checkbox(tr("settings.follow_scene"), &settings.follow_scene_resolution);
                bool follow = settings.follow_scene_resolution;
                if (follow) ImGui::BeginDisabled();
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
                if (follow) ImGui::EndDisabled();
                if (follow && scene)
                    ImGui::TextDisabled("%s: %dx%d @ %d fps", tr("settings.current_scene"),
                                        scene->width, scene->height, scene->fps);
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
static void build_status_bar(const SceneCollection& collection, const Recorder& recorder, UIState& st,
                             int canvas_w, int canvas_h, int canvas_fps) {
    ImGui::Begin("##status", nullptr, kFixedFlags | ImGuiWindowFlags_NoTitleBar);
    if (st.status_msg[0] != '\0' && ImGui::GetTime() < st.status_msg_until) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", st.status_msg);
    } else {
        const char* scn = collection.active() ? collection.active()->name.c_str() : "?";
        const char* rstate = recorder.paused() ? tr("status.paused")
                          : (recorder.recording() ? tr("status.rec") : tr("status.idle"));
        ImGui::Text(tr("status.fmt"), scn, canvas_w, canvas_h,
                    canvas_fps, rstate);
    }
    ImGui::End();
}

// ---- 快捷键 ----
static void handle_shortcuts(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                             const std::vector<std::shared_ptr<Z2ZSource>>& source_list, History& history) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || st.show_settings || st.show_window_picker || st.show_comp_modal || st.show_rename_scene) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayer; c.layer = st.selected;
        queue.push(c); st.selected = 0;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::DuplicateLayer; c.layer = st.selected;
        queue.push(c);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false) && st.selected != 0 && !st.camera_selected) {
        CompositionCommand c; c.type = CompositionCommand::Type::FitToCanvas; c.layer = st.selected;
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
            deserialize_collection(snap, collection, source_list, g_dev);
            st.selected = 0; st.camera_selected = false;
        }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        std::string snap;
        if (history.redo(serialize_collection(collection), snap)) {
            deserialize_collection(snap, collection, source_list, g_dev);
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
static void open_comp_modal(UIState& st, const SceneCollection& collection, int edit_scene) {
    st.comp_edit_scene = edit_scene;
    st.comp_focus = true;
    int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
    if (edit_scene < 0) {
        int n = (int)collection.scenes.size() + 1;
        snprintf(st.comp_name, sizeof(st.comp_name), "%s %d", tr("scene.default_name"), n);
        st.comp_width = (mw > 0) ? mw : 1920;
        st.comp_height = (mh > 0) ? mh : 1080;
        st.comp_fps = 60;
        st.comp_preset = 0;
        st.comp_bg[0] = 0.10f; st.comp_bg[1] = 0.10f; st.comp_bg[2] = 0.12f; st.comp_bg[3] = 1.0f;
    } else if (edit_scene < (int)collection.scenes.size()) {
        const Scene& s = collection.scenes[edit_scene];
        snprintf(st.comp_name, sizeof(st.comp_name), "%s", s.name.c_str());
        st.comp_width = s.width; st.comp_height = s.height; st.comp_fps = s.fps;
        for (int i = 0; i < 4; ++i) st.comp_bg[i] = s.bg_color[i];
        st.comp_preset = 5;
    }
    st.show_comp_modal = true;
}

static void build_comp_modal(UIState& st, SceneCollection& collection, CompositionCommandQueue& queue,
                             const Recorder& recorder) {
    if (!st.show_comp_modal) return;
    const char* title = (st.comp_edit_scene < 0) ? tr("scene.new_comp") : tr("scene.comp_settings");
    ImGui::OpenPopup(title);
    bool open = true;
    if (ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        bool recording = recorder.recording();
        ImGui::SetNextItemWidth(240.0f);
        if (st.comp_focus) { ImGui::SetKeyboardFocusHere(-1); st.comp_focus = false; }
        ImGui::InputText(tr("scene.name"), st.comp_name, sizeof(st.comp_name));

        if (recording)
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "%s", tr("comp.locked_recording"));

        if (recording) ImGui::BeginDisabled();
        const char* presets[] = {tr("comp.preset_monitor"), "1920x1080", "2560x1440", "1280x720", "1080x1920", tr("comp.preset_custom")};
        if (ImGui::Combo(tr("comp.preset"), &st.comp_preset, presets, 6)) {
            int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
            switch (st.comp_preset) {
                case 0: st.comp_width = (mw > 0) ? mw : 1920; st.comp_height = (mh > 0) ? mh : 1080; break;
                case 1: st.comp_width = 1920; st.comp_height = 1080; break;
                case 2: st.comp_width = 2560; st.comp_height = 1440; break;
                case 3: st.comp_width = 1280; st.comp_height = 720; break;
                case 4: st.comp_width = 1080; st.comp_height = 1920; break;
                default: break;
            }
        }
        if (st.comp_preset == 5) {
            ImGui::InputInt(tr("comp.width"), &st.comp_width);
            ImGui::InputInt(tr("comp.height"), &st.comp_height);
        } else {
            ImGui::TextDisabled("%s: %d x %d", tr("comp.resolution"), st.comp_width, st.comp_height);
        }

        const char* fpsv[] = {"30", "60", tr("comp.preset_custom")};
        int fidx = (st.comp_fps == 30) ? 0 : (st.comp_fps == 60 ? 1 : 2);
        if (ImGui::Combo(tr("comp.fps"), &fidx, fpsv, 3)) {
            if (fidx == 0) st.comp_fps = 30; else if (fidx == 1) st.comp_fps = 60;
        }
        if (fidx == 2) ImGui::InputInt("##comp_fps_custom", &st.comp_fps);
        if (recording) ImGui::EndDisabled();

        ImGui::ColorEdit3(tr("comp.bg"), st.comp_bg);

        bool name_empty = (st.comp_name[0] == '\0');
        bool confirm = false;
        if (name_empty) ImGui::BeginDisabled();
        if (ImGui::Button(tr("scene.add_ok"))) confirm = true;
        if (name_empty) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("scene.add_cancel"))) st.show_comp_modal = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) st.show_comp_modal = false;
        if (confirm && !name_empty) {
            CompositionCommand c;
            if (st.comp_edit_scene < 0) {
                c.type = CompositionCommand::Type::NewScene;
                c.name = st.comp_name;
            } else {
                c.type = CompositionCommand::Type::SetComp;
                c.index = st.comp_edit_scene;
                if (collection.scenes[st.comp_edit_scene].name != st.comp_name) {
                    CompositionCommand rn; rn.type = CompositionCommand::Type::RenameScene;
                    rn.index = st.comp_edit_scene; rn.name = st.comp_name;
                    queue.push(rn);
                }
            }
            c.comp_width = st.comp_width; c.comp_height = st.comp_height; c.comp_fps = st.comp_fps;
            for (int i = 0; i < 4; ++i) c.comp_bg[i] = st.comp_bg[i];
            queue.push(c);
            st.show_comp_modal = false;
            st.selected = 0; st.camera_selected = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_comp_modal = false;
}

static void build_rename_scene_modal(UIState& st, CompositionCommandQueue& queue) {
    if (!st.show_rename_scene) return;
    ImGui::OpenPopup(tr("scene.rename_title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("scene.rename_title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetNextItemWidth(240.0f);
        if (st.rename_scene_focus) { ImGui::SetKeyboardFocusHere(-1); st.rename_scene_focus = false; }
        bool enter = ImGui::InputText("##rename", st.rename_scene_name, sizeof(st.rename_scene_name), ImGuiInputTextFlags_EnterReturnsTrue);
        bool name_empty = (st.rename_scene_name[0] == '\0');
        bool confirm = false;
        if (name_empty) ImGui::BeginDisabled();
        if (ImGui::Button(tr("scene.add_ok"))) confirm = true;
        if (name_empty) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("scene.add_cancel"))) st.show_rename_scene = false;
        if (enter && !name_empty) confirm = true;
        if (confirm && !name_empty) {
            CompositionCommand c; c.type = CompositionCommand::Type::RenameScene;
            c.index = st.rename_scene_index; c.name = st.rename_scene_name;
            queue.push(c);
            st.show_rename_scene = false;
        }
        ImGui::EndPopup();
    }
    if (!open) st.show_rename_scene = false;
}

// ---- 录制失败模态提示 ----
static void build_rec_error_modal(UIState& st) {
    if (!st.show_rec_error) return;
    ImGui::OpenPopup(tr("rec.error_title"));
    bool open = true;
    if (ImGui::BeginPopupModal(tr("rec.error_title"), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", st.rec_error_msg.c_str());
        ImGui::Separator();
        if (ImGui::Button(tr("rec.error_ok"), ImVec2(120.0f, 0.0f))) st.show_rec_error = false;
        ImGui::EndPopup();
    }
    if (!open) st.show_rec_error = false;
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
              int canvas_w, int canvas_h, int canvas_fps,
              AppSettings& settings,
              History& history,
              AudioMixer& mixer,
              const std::shared_ptr<UpdateInfo>& update_info) {
    st.ui_gesture_active = false;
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
    float controls_w = settings.ui_controls_w;

    // 夹取到合理范围（防拖没）
    if (props_w < 200.0f) props_w = 200.0f;
    if (props_w > cw - 300.0f) props_w = cw - 300.0f;
    if (bottom_h < 120.0f) bottom_h = 120.0f;
    float bottom_max = ch - menu_h - status_h - 150.0f;
    if (bottom_h > bottom_max) bottom_h = bottom_max;
    if (scenes_w < 100.0f) scenes_w = 100.0f;
    float scenes_max = cw - 420.0f;                 // 留出图层面板(≥220) + 控制栏(≥200)
    if (scenes_max < 100.0f) scenes_max = 100.0f;
    if (scenes_w > scenes_max) scenes_w = scenes_max;
    if (controls_w < 200.0f) controls_w = 200.0f;
    float controls_max = cw - scenes_w - 220.0f;    // 保证图层面板 ≥ 220
    if (controls_max < 200.0f) controls_max = 200.0f;
    if (controls_w > controls_max) controls_w = controls_max;
    float layers_w = cw - scenes_w - controls_w;    // 弹性中间图层面板
    if (layers_w < 220.0f) layers_w = 220.0f;

    const float main_h = ch - menu_h - bottom_h - status_h;
    const float bottom_y = ch - bottom_h - status_h;

    ImGui::SetNextWindowPos(ImVec2(0, menu_h), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(cw - props_w, main_h), ImGuiCond_Always);
    build_preview_panel(st, *scene, queue, scene_srv, canvas_w, canvas_h, settings);

    ImGui::SetNextWindowPos(ImVec2(cw - props_w, menu_h), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(props_w, main_h), ImGuiCond_Always);
    build_properties_panel(st, *scene, collection, queue, source_list, mixer, canvas_w, canvas_h);

    ImGui::SetNextWindowPos(ImVec2(0, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(scenes_w, bottom_h), ImGuiCond_Always);
    build_scenes_panel(st, collection, queue, registry, source_list, textures);

    ImGui::SetNextWindowPos(ImVec2(scenes_w, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(layers_w, bottom_h), ImGuiCond_Always);
    build_layers_panel(st, *scene, collection, queue, source_list, registry, textures);

    ImGui::SetNextWindowPos(ImVec2(scenes_w + layers_w, bottom_y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(cw - scenes_w - layers_w, bottom_h), ImGuiCond_Always);
    build_controls_panel(recorder, settings, st, scene_tex, scene, canvas_w, canvas_h);

    if (st.show_status_bar) {
        ImGui::SetNextWindowPos(ImVec2(0, ch - status_h), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(cw, status_h), ImGuiCond_Always);
        build_status_bar(collection, recorder, st, canvas_w, canvas_h, canvas_fps);
    }

    // 4 条分割条（最后绘制，置于顶层）；拖拽结束后持久化到 config.json
    static bool s_layout_active = false;
    bool any_active = false;
    any_active |= splitter("##sp_h", ImVec2(0, bottom_y - 3.0f), ImVec2(cw, 6.0f), ImGuiMouseCursor_ResizeNS, &settings.ui_bottom_h, 120.0f, bottom_max);
    any_active |= splitter("##sp_v", ImVec2(cw - props_w - 3.0f, menu_h), ImVec2(6.0f, main_h), ImGuiMouseCursor_ResizeEW, &settings.ui_props_w, 200.0f, cw - 300.0f);
    any_active |= splitter("##sp_b1", ImVec2(scenes_w - 3.0f, bottom_y), ImVec2(6.0f, bottom_h), ImGuiMouseCursor_ResizeEW, &settings.ui_scenes_w, 100.0f, scenes_max);
    any_active |= splitter("##sp_b2", ImVec2(scenes_w + layers_w - 3.0f, bottom_y), ImVec2(6.0f, bottom_h), ImGuiMouseCursor_ResizeEW, &settings.ui_controls_w, 200.0f, controls_max);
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

    build_settings_modal(st, settings, recorder, scene);
    build_comp_modal(st, collection, queue, recorder);
    build_rename_scene_modal(st, queue);
    build_update_modal(st, settings, update_info);
    build_rec_error_modal(st);

    // 显式手势状态：任一 ImGui 控件激活、视口左键拖拽、或右键拖摄像机
    st.ui_gesture_active = ImGui::IsAnyItemActive() || g_drag_layer != 0 || g_cam_drag;
}

} // namespace z2z
