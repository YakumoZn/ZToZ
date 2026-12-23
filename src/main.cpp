// Z2z 渲染层骨架 —— Win32 + D3D11 + Dear ImGui。
// 阶段 A–G+：多场景、全局设置、菜单栏 + OBS 风格三栏、FFmpeg 录制、净画面分离。
#include <Windows.h>
#include <objbase.h>
#include <d3d11.h>
#include <memory>
#include <vector>
#include <cstdio>
#include <cwchar>

#include "scene.h"
#include "compositor.h"
#include "texture.h"
#include "capture.h"
#include "command.h"
#include "ui.h"
#include "output.h"
#include "vcam_output.h"
#include "streamer.h"
#include "settings.h"
#include "i18n.h"
#include "project.h"
#include "effects/effect_interface.h"
#include "audio.h"
#include "version.h"
#include "updater.h"
#include "hotkey_manager.h"
#include "tray_icon.h"
#include "region_selector.h"
#include "mouse_highlight.h"

#include <gdiplus.h>
#include <mfapi.h>
#include <mmsystem.h>
#include <unordered_set>
#include "media_source.h"
#include "browser_source.h"
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "winmm.lib")

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "user32.lib")

using namespace z2z;
using namespace DirectX;

#define IDI_APP_ICON 101

static bool g_running = true;
static TrayIcon g_tray;
static AppSettings* g_settings_ptr = nullptr;
namespace z2z { HotkeyManager g_hotkeys; MouseHighlight g_mouse_highlight; }

static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain* g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static ID3D11Texture2D* g_back_tex = nullptr;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (z2z::ui_handle_message(h, m, w, l)) return 0;
    if (g_tray.handle_message(h, m, w, l)) return 0;   // 托盘消息（含 TaskbarCreated 重建）
    if (m == WM_HOTKEY) {
        int i = (int)w - 0x1000;
        if (i >= 0 && i < 4) g_pending_action = i + 1;
        return 0;
    }
    if (m == WM_CLOSE) {
        if (g_settings_ptr && g_settings_ptr->close_to_tray) { ShowWindow(h, SW_HIDE); return 0; }
    }
    if (m == WM_SETICON) {
        HINSTANCE hi = GetModuleHandleW(nullptr);
        if (w == ICON_BIG)
            SetClassLongPtrW(h, GCLP_HICON, (LONG_PTR)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        else
            SetClassLongPtrW(h, GCLP_HICONSM, (LONG_PTR)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        return 0;
    }
    if (m == WM_DESTROY) { g_running = false; PostQuitMessage(0); return 0; }
    if (m == WM_SIZE) {
        UINT cw = LOWORD(l), ch = HIWORD(l);
        if (g_dev && g_swap && g_rtv && cw > 0 && ch > 0) {
            g_rtv->Release(); g_rtv = nullptr;
            if (g_back_tex) { g_back_tex->Release(); g_back_tex = nullptr; }
            if (SUCCEEDED(g_swap->ResizeBuffers(0, cw, ch, DXGI_FORMAT_UNKNOWN, 0))) {
                ID3D11Texture2D* back = nullptr;
                g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
                if (back) {
                    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
                    g_back_tex = back;
                }
            }
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool create_window_device(HWND& hwnd, int w, int h,
                                 ID3D11Device*& dev, ID3D11DeviceContext*& ctx,
                                 IDXGISwapChain*& swap, ID3D11RenderTargetView*& rtv,
                                 ID3D11Texture2D*& back_tex) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    wc.lpszClassName = L"Z2zRender";
    RegisterClassExW(&wc);

    RECT rc{0, 0, w, h};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowW(L"Z2zRender", L"Z2z D3D11 + ImGui",
                         WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                         rc.right - rc.left, rc.bottom - rc.top,
                         nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return false;
    ShowWindow(hwnd, SW_SHOW);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = w; sd.BufferDesc.Height = h;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;

    D3D_FEATURE_LEVEL fl{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &sd, &swap, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &sd, &swap, &dev, &fl, &ctx);
        if (FAILED(hr)) return false;
    }

    ID3D11Texture2D* back = nullptr;
    swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    dev->CreateRenderTargetView(back, nullptr, &rtv);
    back_tex = back;
    return true;
}

int main() {
    // 静默注册/卸载入口：自提权后由 ShellExecuteEx(runas) 调用自身，不经 cmd.exe。
    // 在创建窗口/D3D11/ImGui 之前拦截并直接返回。
    {
        const wchar_t* cl = GetCommandLineW();
        if (wcsstr(cl, L"--vcam-register")) return vcam_exec_regsvr_direct(false) ? 0 : 1;
        if (wcsstr(cl, L"--vcam-unregister")) return vcam_exec_regsvr_direct(true) ? 0 : 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    setvbuf(stdout, nullptr, _IONBF, 0);

    // GDI+ 生命周期（文本图层源离线渲染用）
    Gdiplus::GdiplusStartupInput gdiplus_input;
    ULONG_PTR gdiplus_token = 0;
    Gdiplus::GdiplusStartup(&gdiplus_token, &gdiplus_input, nullptr);

    // Media Foundation 生命周期（媒体源解码用）
    MFStartup(MF_VERSION);
    timeBeginPeriod(1);   // 1ms 系统时钟精度（媒体源高精度计时）

    const int WIN_W = 1280, WIN_H = 800;
    HWND hwnd = nullptr;
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain* swap = nullptr; ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* back_tex = nullptr;
    if (!create_window_device(hwnd, WIN_W, WIN_H, dev, ctx, swap, rtv, back_tex)) {
        std::puts("device init failed"); return 1;
    }
    g_dev = dev; g_ctx = ctx; g_swap = swap; g_rtv = rtv; g_back_tex = back_tex;

    // 加载设置（失败则用默认值）；recording_dir 为空时由 recordings_dir() 取默认
    AppSettings settings;
    load_settings(settings, settings_path().c_str());
    i18n_load(settings.language);
    register_builtin_effects();   // 显式注册内置效果（幂等）
    SetWindowTextW(hwnd, wide_from_utf8(app_window_title()).c_str());
    SetWindowDisplayAffinity(hwnd, settings.hide_from_capture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);

    g_settings_ptr = &settings;
    g_hotkeys.init(hwnd);
    g_hotkeys.register_hotkey("core.record.toggle", "hotkey.cat_record", "hotkey.record", MOD_CONTROL | MOD_ALT, 'R', (int)HotkeyAction::ToggleRecord);
    g_hotkeys.register_hotkey("core.record.pause", "hotkey.cat_record", "hotkey.pause", MOD_CONTROL | MOD_ALT, 'P', (int)HotkeyAction::TogglePause);
    g_hotkeys.register_hotkey("core.capture.screenshot", "hotkey.cat_record", "hotkey.screenshot", MOD_CONTROL | MOD_ALT, 'S', (int)HotkeyAction::Screenshot);
    g_hotkeys.register_hotkey("core.stream.toggle", "hotkey.cat_stream", "hotkey.stream", MOD_CONTROL | MOD_ALT, 'L', (int)HotkeyAction::ToggleStream);
    g_hotkeys.apply(settings);
    g_tray.init(hwnd);
    g_tray.on_show_window = [hwnd]() { ShowWindow(hwnd, SW_RESTORE); SetForegroundWindow(hwnd); };
    g_tray.on_quit = [hwnd]() { g_running = false; PostMessageW(hwnd, WM_QUIT, 0, 0); };

    Compositor comp;
    if (!comp.init(dev)) return 2;
    ui_init(hwnd, dev, ctx);

    // 离屏净画面（画布尺寸来自设置）
    int canvas_w = settings.canvas_width, canvas_h = settings.canvas_height;
    ID3D11Texture2D* scene_tex = nullptr;
    ID3D11RenderTargetView* scene_rtv = nullptr;
    ID3D11ShaderResourceView* scene_srv = nullptr;
    auto create_canvas = [&](int w, int h) {
        if (scene_srv) { scene_srv->Release(); scene_srv = nullptr; }
        if (scene_rtv) { scene_rtv->Release(); scene_rtv = nullptr; }
        if (scene_tex) { scene_tex->Release(); scene_tex = nullptr; }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        dev->CreateTexture2D(&td, nullptr, &scene_tex);
        dev->CreateRenderTargetView(scene_tex, nullptr, &scene_rtv);
        dev->CreateShaderResourceView(scene_tex, nullptr, &scene_srv);
        canvas_w = w; canvas_h = h;
    };
    create_canvas(settings.canvas_width, settings.canvas_height);

    Recorder recorder;
    recorder.init(dev);

    VcamOutput vcam;
    vcam.init(dev);

    Streamer streamer;
    streamer.init(dev);

    // 托盘动态菜单回调（依赖 recorder/streamer 实例）
    g_tray.on_toggle_record = [&]() { g_pending_action = (int)HotkeyAction::ToggleRecord; };
    g_tray.on_toggle_stream = [&]() { g_pending_action = (int)HotkeyAction::ToggleStream; };
    g_tray.query_recording = [&]() { return recorder.recording(); };
    g_tray.query_streaming = [&]() { return streamer.streaming(); };

    // 源注册
    SourceRegistry sources;
    std::vector<std::shared_ptr<Z2ZSource>> source_list;
    std::vector<ID3D11ShaderResourceView*> all_textures;

    auto capture = std::make_shared<DxgiCaptureSource>();
    capture->init(dev);
    capture->name = "Desktop"; capture->width = 1920; capture->height = 1080;
    sources.add(capture);
    source_list.push_back(capture);

    auto add_static = [&](const char* name, ID3D11ShaderResourceView* tex, int tw, int th) {
        auto s = std::make_shared<StaticSource>();
        s->texture = tex; s->name = name; s->width = tw; s->height = th;
        sources.add(s); source_list.push_back(s); all_textures.push_back(tex);
        return s;
    };
    auto greenMask     = add_static("Green mask",     make_solid(dev, 0x80008000), 16, 16);
    auto orangeChecker = add_static("Orange checker", make_checkerboard(dev, 256, 0xFF0066FF, 0xFF222222), 256, 256);
    add_static("Magenta solid", make_solid(dev, 0xFFFF00FF), 16, 16);
    add_static("Blue checker", make_checkerboard(dev, 256, 0xFFFF6020, 0xFFDDDDDD), 256, 256);

    // 初始场景集合
    SceneCollection collection;
    collection.clear_to_single();
    {
        Scene& sc = collection.scenes[0];
        sc.name = "Scene";
        int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
        sc.width = (mw > 0) ? mw : 1920;
        sc.height = (mh > 0) ? mh : 1080;
        sc.fps = 60;
        sc.camera.position = XMFLOAT3{0, 0, -5};
        sc.camera.target = XMFLOAT3{0, 0, 0};
        sc.camera.fov_deg = 60;

        auto planeA = std::make_shared<Layer>();
        planeA->name = "Desktop Plane A"; planeA->is_3d = true; planeA->init_3d = true;
        planeA->position = XMFLOAT3{0, 0, 0}; planeA->rotation_deg = XMFLOAT3{0, 25, 0};
        planeA->scale = XMFLOAT3{3, 2, 1}; planeA->source = capture;
        sc.add_layer(planeA);

        auto mask = std::make_shared<Layer>();
        mask->name = "Green mask";
        mask->x = canvas_w / 2 - 200; mask->y = canvas_h / 2 - 100; mask->w = 400; mask->h = 200;
        mask->source = greenMask;
        sc.add_layer(mask);

        auto planeB = std::make_shared<Layer>();
        planeB->name = "Orange checker B"; planeB->is_3d = true; planeB->init_3d = true;
        planeB->position = XMFLOAT3{0.6f, 0.3f, 1.5f}; planeB->scale = XMFLOAT3{3, 2, 1};
        planeB->source = orangeChecker;
        sc.add_layer(planeB);
    }

    // 工作区自动加载 / 关闭自动保存
    std::wstring workspace_path = exe_dir() + L"\\workspace.z2z";
    if (GetFileAttributesW(workspace_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        load_project(workspace_path.c_str(), collection, sources, source_list, all_textures, dev);
        std::printf("[main] loaded workspace.z2z\n");
    } else {
        // 首次启动：加载便携默认展示场景，并保存为 workspace.z2z
        std::wstring demo = exe_dir() + L"\\assets\\once.z2z";
        if (GetFileAttributesW(demo.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (load_project(demo.c_str(), collection, sources, source_list, all_textures, dev)) {
                save_project(workspace_path.c_str(), collection);
                std::printf("[main] loaded demo scene assets\\once.z2z -> workspace.z2z\n");
            }
        }
    }

    // 异步检查更新（后台线程，静默容错）
    std::shared_ptr<UpdateInfo> update_info = std::make_shared<UpdateInfo>();
    if (settings.auto_check_updates) {
        check_for_updates_async(update_info, kAppVersion, settings.ignored_update_version, false);
    } else {
        update_info->checked = true;
    }

    UIState ui_state;
    CompositionCommandQueue queue;
    History history;
    AudioMixer mixer;
    MSG msg{};
    while (g_running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_running = false; break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!g_running) break;

        Scene* scene = collection.active();

        // 有效画布尺寸与帧率（跟随合成分辨率时取场景，否则取设置）
        int eff_w = settings.canvas_width, eff_h = settings.canvas_height, eff_fps = settings.fps;
        if (scene && settings.follow_scene_resolution) {
            eff_w = scene->width; eff_h = scene->height; eff_fps = scene->fps;
        }

        // 画布尺寸变化（录制中禁止）
        if (!recorder.recording() && (eff_w != canvas_w || eff_h != canvas_h)) {
            create_canvas(eff_w, eff_h);
        }

        ui_new_frame();
        ui_build(ui_state, collection, queue, source_list, sources, all_textures, recorder, vcam, streamer, scene_srv, scene_tex, eff_w, eff_h, eff_fps, settings, history, mixer, update_info);

        queue.drain_into(collection, sources, (float)canvas_w, (float)canvas_h, &history, ui_state.ui_gesture_active, dev);

        // 新建图层自动选中（add_layer 置顶后读 last_added）
        if (Scene* s = collection.active()) {
            if (s->last_added()) {
                ui_state.selected = s->last_added();
                ui_state.camera_selected = false;
                s->clear_last_added();
            }
        }

        // 热键/托盘挂起动作分发（复用 ui_action_*，与按钮行为 100% 一致）
        {
            int action = g_pending_action.exchange(0);
            if (action != 0) {
                Scene* sc = collection.active();
                switch (action) {
                case 1: ui_action_toggle_record(ui_state, settings, recorder, sc); break;
                case 2: ui_action_toggle_pause(recorder); break;
                case 3: ui_action_screenshot(ui_state, settings, scene_tex, canvas_w, canvas_h); break;
                case 4: ui_action_toggle_stream(ui_state, settings, streamer, sc); break;
                default: break;
                }
            }
        }

        // 热键录入期间临时注销 + 配置变更重注册
        {
            static bool prev_cap = false;
            bool cap = g_hotkeys_capture.load();
            if (cap != prev_cap) { if (cap) g_hotkeys.shutdown(); else g_hotkeys.apply(settings); prev_cap = cap; }
            if (g_hotkeys_dirty.exchange(false)) g_hotkeys.apply(settings);
        }

        // 托盘 tooltip 动态更新（空闲 / 录制中 / 推流中）
        {
            std::wstring tip = L"Z2z";
            if (recorder.recording()) tip = L"Z2z - REC";
            if (streamer.streaming()) tip += L" + LIVE";
            static std::wstring last_tip;
            if (tip != last_tip) { g_tray.update_tooltip(tip); last_tip = tip; }
        }

        // 框选区域：选择阶段（阻塞式框选后保留草稿并重开弹窗）
        if (ui_state.region_pending) {
            ui_state.region_pending = false;
            RegionResult rr = select_region();
            if (rr.valid) { ui_state.region_draft = rr; ui_state.region_draft_valid = true; }
            ui_state.create_layer_type = 15;
            ui_state.create_modal_open_pending = true;
        }

        // 框选区域：确定阶段（始终新建桌面采集图层 + 裁剪，不改场景分辨率）
        if (ui_state.region_confirm) {
            ui_state.region_confirm = false;
            if (ui_state.region_draft_valid && collection.active()) {
                const RegionResult& rr = ui_state.region_draft;
                auto l = std::make_shared<Layer>();
                l->source = capture;
                l->name = ui_state.create_layer_name[0] ? ui_state.create_layer_name : tr("region.capture_name");
                l->visible = ui_state.create_layer_visible;
                CropEffectParams cp;
                cp.left = rr.left - rr.mon_left;
                cp.top = rr.top - rr.mon_top;
                cp.right = (rr.mon_left + rr.mon_w) - rr.right;
                cp.bottom = (rr.mon_top + rr.mon_h) - rr.bottom;
                LayerEffect e; e.type = EffectType::Crop; e.enabled = true; e.crop = cp;
                l->effects.push_back(e);
                l->w = (float)(rr.right - rr.left);
                l->h = (float)(rr.bottom - rr.top);
                if (l->w > canvas_w || l->h > canvas_h) {
                    const float sa = (float)canvas_w / l->w, sb = (float)canvas_h / l->h;
                    const float s = (sa < sb) ? sa : sb;
                    l->w *= s; l->h *= s;
                }
                l->x = (canvas_w - l->w) * 0.5f;
                l->y = (canvas_h - l->h) * 0.5f;
                collection.active()->add_layer(l);
            }
            ui_state.region_draft_valid = false;
        }

        // 鼠标点击高亮（无钩子边沿检测，涟漪队列供合成器叠加）
        g_mouse_highlight.enabled = settings.mouse_highlight_enabled;
        g_mouse_highlight.update();

        // 每帧精确结算一次媒体/浏览器源活动状态：收集活动场景及其可见嵌套合成中的所有可见源
        std::unordered_set<MediaSource*> visible_media;
        std::unordered_set<BrowserSource*> visible_browser;
        {
            Scene* root = collection.active();
            if (root) {
                std::vector<std::pair<Scene*, int>> stack;
                stack.push_back({root, 0});
                std::unordered_set<SceneId> visited;
                while (!stack.empty()) {
                    auto p = stack.back(); stack.pop_back();
                    Scene* sc = p.first; int depth = p.second;
                    if (depth > kMaxNestDepth) continue;
                    if (!visited.insert(sc->id).second) continue;
                    for (auto& l : sc->layers()) {
                        if (!l->visible) continue;
                        if (l->is_media && l->source) visible_media.insert(static_cast<MediaSource*>(l->source.get()));
                        if (l->is_browser && l->source) visible_browser.insert(static_cast<BrowserSource*>(l->source.get()));
                        if (l->is_comp && l->nested_scene_id != 0) {
                            Scene* t = collection.find_scene(l->nested_scene_id);
                            if (t) stack.push_back({t, depth + 1});
                        }
                    }
                }
            }
        }
        for (auto& s : collection.scenes)
            for (auto& l : s.layers())
                if (l->source) {
                    if (l->is_media) static_cast<MediaSource*>(l->source.get())->set_active(visible_media.count(static_cast<MediaSource*>(l->source.get())) > 0);
                    else if (l->is_browser) static_cast<BrowserSource*>(l->source.get())->set_active(visible_browser.count(static_cast<BrowserSource*>(l->source.get())) > 0);
                }

        if (scene) {
            ScreenToWorldZ0 z0 = reference_z0((float)canvas_w, (float)canvas_h);
            comp.render(ctx, scene_rtv, collection, (float)canvas_w, (float)canvas_h);
            recorder.capture_frame(ctx, scene_tex);
            vcam.capture_frame(ctx, scene_tex, canvas_w, canvas_h, eff_fps);
            streamer.capture_frame(ctx, scene_tex, canvas_w, canvas_h, eff_fps);

            // 统一音频：每帧按真实 dt 混音一次，同时喂给录屏 + 推流（互不抢占），并保持电平表实时
            {
                static std::chrono::steady_clock::time_point last_audio = std::chrono::steady_clock::now();
                auto now_a = std::chrono::steady_clock::now();
                double dt = std::chrono::duration<double>(now_a - last_audio).count();
                last_audio = now_a;
                size_t af = (size_t)(48000.0 * dt);
                if (af < 1) af = 1;
                if (af > 4800) af = 4800;
                std::vector<float> abuf(af * 2);
                mixer.mix(scene, &collection, z0, af, abuf.data(), nullptr);
                if (recorder.recording() && !recorder.paused())
                    recorder.push_audio(abuf.data(), af);
                if (streamer.streaming())
                    streamer.push_audio_pcm(abuf.data(), af);
            }
        }

        RECT rc{};
        GetClientRect(hwnd, &rc);
        float cw = (float)(rc.right - rc.left), chh = (float)(rc.bottom - rc.top);
        if (cw < 1.0f) cw = 1.0f;
        if (chh < 1.0f) chh = 1.0f;
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        D3D11_VIEWPORT vp{0, 0, cw, chh, 0.0f, 1.0f};
        g_ctx->RSSetViewports(1, &vp);
        float bg[4] = {0.12f, 0.12f, 0.14f, 1.0f};
        g_ctx->ClearRenderTargetView(g_rtv, bg);
        ui_render(ctx);

        g_swap->Present(1, 0);
    }

    // 关闭前自动保存工作区
    save_project(workspace_path.c_str(), collection);

    recorder.shutdown();
    vcam.shutdown();
    streamer.shutdown();
    g_hotkeys.shutdown();
    g_tray.shutdown();
    capture->shutdown();
    ui_shutdown();
    for (auto* t : all_textures) t->Release();
    comp.shutdown();
    scene_srv->Release(); scene_rtv->Release(); scene_tex->Release();
    g_rtv->Release(); g_back_tex->Release(); g_swap->Release(); g_ctx->Release(); g_dev->Release();
    DestroyWindow(hwnd);
    Gdiplus::GdiplusShutdown(gdiplus_token);
    timeEndPeriod(1);
    MFShutdown();
    CoUninitialize();
    return 0;
}
