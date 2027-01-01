// Z2z 渲染层骨架 —— Win32 + D3D11 + Dear ImGui。
// 阶段 A–G+：多场景、全局设置、菜单栏 + OBS 风格三栏、FFmpeg 录制、净画面分离。
#include <Windows.h>
#include <objbase.h>
#include <d3d11.h>
#include <shellapi.h>
#include <memory>
#include <vector>
#include <mutex>
#include <atomic>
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
#include "replay_buffer.h"
#include "settings.h"
#include "i18n.h"
#include "project.h"
#include "effects/effect_interface.h"
#include "audio.h"
#include "version.h"
#include "diagnostics.h"
#include "updater.h"
#include "hotkey_manager.h"
#include "tray_icon.h"
#include "region_selector.h"
#include "mouse_highlight.h"
#include "plugin_manager.h"
#include "plugin_ui.h"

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
static std::atomic<int> g_pending_plugin_hotkey{0};
static TrayIcon g_tray;
static AppSettings* g_settings_ptr = nullptr;
namespace z2z { HotkeyManager g_hotkeys; MouseHighlight g_mouse_highlight; }

static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain* g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static ID3D11Texture2D* g_back_tex = nullptr;

static std::mutex g_drop_mutex;
static std::vector<std::wstring> g_drop_files;

static bool command_line_has_flag(const wchar_t* flag) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], flag) == 0) { found = true; break; }
    }
    LocalFree(argv);
    return found;
}

static std::wstring lower_extension(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    std::wstring ext = path.substr(dot + 1);
    for (auto& c : ext) {
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    }
    return ext;
}

static std::wstring file_stem(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos) name = name.substr(0, dot);
    return name;
}

static bool is_image_ext(const std::wstring& ext) {
    return ext == L"png" || ext == L"jpg" || ext == L"jpeg" || ext == L"bmp" || ext == L"webp" || ext == L"gif";
}

static bool is_media_ext(const std::wstring& ext) {
    return ext == L"mp4" || ext == L"mov" || ext == L"mkv" || ext == L"webm" ||
           ext == L"avi" || ext == L"mp3" || ext == L"wav" || ext == L"flac" ||
           ext == L"ogg" || ext == L"m4a";
}

struct MonitorHitTest {
    const RECT* rect = nullptr;
    bool hit = false;
};

static BOOL CALLBACK monitor_work_area_proc(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
    auto* test = reinterpret_cast<MonitorHitTest*>(lp);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!test || !test->rect || !GetMonitorInfoW(mon, &mi)) return TRUE;
    RECT inter{};
    if (IntersectRect(&inter, test->rect, &mi.rcWork) &&
        inter.right > inter.left && inter.bottom > inter.top) {
        test->hit = true;
        return FALSE;
    }
    return TRUE;
}

static bool rect_intersects_work_area(const RECT& r) {
    MonitorHitTest test{ &r, false };
    EnumDisplayMonitors(nullptr, nullptr, monitor_work_area_proc, reinterpret_cast<LPARAM>(&test));
    return test.hit;
}

// 窗口被 DPI/最小化/显示器移除/异常坐标弄到屏外时，拉回主显示器工作区。
static void ensure_window_on_screen(HWND h) {
    if (!h || !IsWindow(h) || IsIconic(h)) return;
    RECT wr{};
    if (!GetWindowRect(h, &wr)) return;
    if (rect_intersects_work_area(wr)) return;

    HMONITOR primary = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(primary, &mi)) return;
    const int work_w = mi.rcWork.right - mi.rcWork.left;
    const int work_h = mi.rcWork.bottom - mi.rcWork.top;
    int w = wr.right - wr.left;
    int hgt = wr.bottom - wr.top;
    if (w <= 0 || w > work_w) w = work_w;
    if (hgt <= 0 || hgt > work_h) hgt = work_h;
    const int x = mi.rcWork.left + (work_w - w) / 2;
    const int y = mi.rcWork.top + (work_h - hgt) / 2;
    SetWindowPos(h, nullptr, x, y, w, hgt, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void restore_main_window(HWND h) {
    if (!h || !IsWindow(h)) return;
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    if (!IsWindowVisible(h)) ShowWindow(h, SW_SHOW);
    ensure_window_on_screen(h);
    SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(h);
    SetActiveWindow(h);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // 先于 ImGui/托盘处理激活/系统恢复：确保任务栏/Alt+Tab 恢复后有可见落点。
    if (m == WM_ACTIVATE && LOWORD(w) != WA_INACTIVE) ensure_window_on_screen(h);
    if (m == WM_SYSCOMMAND && (w & 0xFFF0) == SC_RESTORE) {
        LRESULT r = DefWindowProcW(h, m, w, l);
        ensure_window_on_screen(h);
        return r;
    }
    if (z2z::ui_handle_message(h, m, w, l)) return 0;
    if (g_tray.handle_message(h, m, w, l)) return 0;   // 托盘消息（含 TaskbarCreated 重建）
    if (m == WM_DROPFILES) {
        HDROP hDrop = (HDROP)w;
        UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
        std::vector<std::wstring> files;
        files.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
            if (len == 0) continue;
            std::wstring path(len + 1, L'\0');
            UINT got = DragQueryFileW(hDrop, i, path.data(), len + 1);
            if (got == 0) continue;
            path.resize(got);
            files.push_back(std::move(path));
        }
        DragFinish(hDrop);
        if (!files.empty()) {
            std::lock_guard<std::mutex> lk(g_drop_mutex);
            for (auto& f : files) g_drop_files.push_back(std::move(f));
        }
        return 0;
    }
    if (m == WM_DPICHANGED) {
        const RECT* suggested = reinterpret_cast<const RECT*>(l);
        if (suggested) {
            SetWindowPos(h, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ensure_window_on_screen(h);
        }
        return 0;
    }
    if (m == WM_HOTKEY) {
        const int i = (int)w - 0x1000;
        const auto& entries = g_hotkeys.entries();
        if (i >= 0 && i < (int)entries.size()) {
            const int action = entries[(size_t)i].action;
            if (action >= kPluginHotkeyActionBase) g_pending_plugin_hotkey.store(action);
            else if (action >= 1 && action <= 5) g_pending_action = action;
        }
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

// ---- 崩溃遗留未封口 fMP4 修复（哨兵精准定位）----
static uint32_t rv_rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t rv_rd64(const uint8_t* p) { return ((uint64_t)rv_rd32(p) << 32) | rv_rd32(p + 4); }
static void rv_wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void rv_wr64(uint8_t* p, uint64_t v) { rv_wr32(p, (uint32_t)(v >> 32)); rv_wr32(p + 4, (uint32_t)v); }

static const char* g_startup_notice = nullptr;

static void recover_unfinalized_fmp4() {
    std::wstring sent = exe_dir() + L"\\.z2z_rec_active";
    std::wstring path;
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, sent.c_str(), L"rb") != 0 || !f) return;
        char buf[1024] = {};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        if (n > 0) path = wide_from_utf8(std::string(buf, n));
    }
    DeleteFileW(sent.c_str());   // 无论成功与否删哨兵，防启动死循环
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    if (sz.QuadPart <= 64) { CloseHandle(h); return; }

    std::vector<uint8_t> d((size_t)sz.QuadPart);
    DWORD rd = 0;
    ReadFile(h, d.data(), (DWORD)d.size(), &rd, nullptr);
    if (rd != d.size()) { CloseHandle(h); return; }

    // 顶层 box 扫描：valid_end（最后一个完整 box 结束）+ 统计 moof
    size_t off = 0, n = d.size();
    uint64_t valid_end = 0;
    uint32_t moof_count = 0;
    bool has_moov = false;
    while (off + 8 <= n) {
        uint64_t size = rv_rd32(d.data() + off);
        uint32_t cc = rv_rd32(d.data() + off + 4);
        uint64_t hdr = 8;
        if (size == 1) { if (off + 16 > n) break; size = rv_rd64(d.data() + off + 8); hdr = 16; }
        else if (size == 0) size = n - off;
        if (size < hdr || off + size > n) break;   // 半截 box
        if (cc == 0x6D6F6F76) has_moov = true;
        else if (cc == 0x6D6F6F66) ++moof_count;
        valid_end = off + size;
        off += size;
    }
    if (!has_moov) { CloseHandle(h); return; }

    // 截断半截残留
    bool truncated = false;
    uint64_t trunc_bytes = 0;
    if (off < n) {
        trunc_bytes = (uint64_t)n - valid_end;
        LARGE_INTEGER np{}; np.QuadPart = (LONGLONG)valid_end;
        SetFilePointerEx(h, np, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
        d.resize((size_t)valid_end);
        truncated = true;
    }

    // 若 mvhd.duration == 0，按分片数（GOP≈1s）回填
    bool patched = false;
    double dur_sec = 0.0;
    size_t o2 = 0;
    while (o2 + 8 <= d.size()) {
        uint64_t size = rv_rd32(d.data() + o2); uint32_t cc = rv_rd32(d.data() + o2 + 4);
        uint64_t hdr = 8;
        if (size == 1) { if (o2 + 16 > d.size()) break; size = rv_rd64(d.data() + o2 + 8); hdr = 16; }
        else if (size == 0) size = d.size() - o2;
        if (size < hdr || o2 + size > d.size()) break;
        if (cc == 0x6D6F6F76) {
            size_t p = o2 + hdr, end = o2 + size;
            while (p + 8 <= end) {
                uint64_t s2 = rv_rd32(d.data() + p); uint32_t c2 = rv_rd32(d.data() + p + 4);
                size_t h2 = 8;
                if (s2 == 1) { if (p + 16 > end) break; s2 = rv_rd64(d.data() + p + 8); h2 = 16; }
                else if (s2 == 0) break;
                if (s2 < h2 || p + s2 > end) break;
                if (c2 == 0x6D766864 /*mvhd*/) {
                    uint8_t ver = d[p + h2];
                    uint32_t ts = 0; uint64_t dur = 0;
                    if (ver == 1 && s2 >= h2 + 32) { ts = rv_rd32(d.data() + p + h2 + 20); dur = rv_rd64(d.data() + p + h2 + 24); }
                    else if (ver == 0 && s2 >= h2 + 20) { ts = rv_rd32(d.data() + p + h2 + 12); dur = rv_rd32(d.data() + p + h2 + 16); }
                    if (dur == 0 && ts > 0 && moof_count > 0) {
                        dur_sec = (double)(moof_count - 1) + 0.5;
                        if (dur_sec < 0.1) dur_sec = 0.1;
                        if (ver == 1) rv_wr64(d.data() + p + h2 + 24, (uint64_t)(dur_sec * ts));
                        else rv_wr32(d.data() + p + h2 + 16, (uint32_t)(dur_sec * ts));
                        patched = true;
                    }
                }
                p += s2;
            }
        }
        o2 += size;
    }

    if (truncated || patched) {
        SetFilePointerEx(h, { 0 }, nullptr, FILE_BEGIN);
        DWORD wr = 0;
        WriteFile(h, d.data(), (DWORD)d.size(), &wr, nullptr);
        FlushFileBuffers(h);
        std::printf("[recovery] repaired %ls (truncated %llu bytes, dur=%.2fs)\n",
                    path.c_str(), (unsigned long long)trunc_bytes, dur_sec);
        fflush(stdout);
        g_startup_notice = tr("recovery.repaired");
    }
    CloseHandle(h);
}

int main() {
    // 静默注册/卸载入口：自提权后由 ShellExecuteEx(runas) 调用自身，不经 cmd.exe。
    // 在创建窗口/D3D11/ImGui 之前拦截并直接返回。
    {
        const wchar_t* cl = GetCommandLineW();
        if (wcsstr(cl, L"--vcam-register")) return vcam_exec_regsvr_direct(false) ? 0 : 1;
        if (wcsstr(cl, L"--vcam-unregister")) return vcam_exec_regsvr_direct(true) ? 0 : 1;
    }

    // 自动更新极早拦截：此时尚未初始化 D3D11 / ImGui / 插件。
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            if (argc > 1 && wcscmp(argv[1], L"--apply-update") == 0) {
                const int rc = run_update_apply_cli(argc, argv);
                LocalFree(argv);
                return rc;
            }
            bool cleanup = false;
            for (int i = 1; i < argc; ++i) {
                if (wcscmp(argv[i], L"--cleanup-update") == 0) { cleanup = true; break; }
            }
            LocalFree(argv);
            if (cleanup) run_update_cleanup_cli();
        }
    }

    const bool safe_mode = command_line_has_flag(L"--safe-mode");

    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    diag_init_capture(exe_dir());

    // Per-Monitor V2 DPI 感知；API 不可用或已被外部设置时回退到系统 DPI 感知
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();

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
        std::puts("device init failed");
        diag_shutdown_capture();
        return 1;
    }
    g_dev = dev; g_ctx = ctx; g_swap = swap; g_rtv = rtv; g_back_tex = back_tex;
    DragAcceptFiles(hwnd, TRUE);

    // 加载设置（失败则用默认值）；recording_dir 为空时由 recordings_dir() 取默认
    AppSettings settings;
    load_settings(settings, settings_path().c_str());
    diag_set_redact_secret(settings.rtmp_key);
    i18n_load(settings.language);
    recover_unfinalized_fmp4();   // 修复崩溃遗留的未封口 fMP4
    register_builtin_effects();   // 显式注册内置效果（幂等）
    SetWindowTextW(hwnd, wide_from_utf8(app_window_title()).c_str());
    SetWindowDisplayAffinity(hwnd, settings.hide_from_capture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);

    g_settings_ptr = &settings;
    g_hotkeys.init(hwnd);
    g_hotkeys.register_hotkey("core.record.toggle", "hotkey.cat_record", "hotkey.record", MOD_CONTROL | MOD_ALT, 'R', (int)HotkeyAction::ToggleRecord);
    g_hotkeys.register_hotkey("core.record.pause", "hotkey.cat_record", "hotkey.pause", MOD_CONTROL | MOD_ALT, 'P', (int)HotkeyAction::TogglePause);
    g_hotkeys.register_hotkey("core.capture.screenshot", "hotkey.cat_record", "hotkey.screenshot", MOD_CONTROL | MOD_ALT, 'S', (int)HotkeyAction::Screenshot);
    g_hotkeys.register_hotkey("core.stream.toggle", "hotkey.cat_stream", "hotkey.stream", MOD_CONTROL | MOD_ALT, 'L', (int)HotkeyAction::ToggleStream);
    g_hotkeys.register_hotkey("core.replay.save", "hotkey.cat_record", "hotkey.save_replay", MOD_CONTROL | MOD_ALT, 'B', (int)HotkeyAction::SaveReplay);
    g_hotkeys.apply(settings);
    g_tray.on_show_window = [hwnd]() { restore_main_window(hwnd); };
    g_tray.on_quit = [hwnd]() { g_running = false; PostMessageW(hwnd, WM_QUIT, 0, 0); };

    Compositor comp;
    if (!comp.init(dev)) {
        diag_shutdown_capture();
        return 2;
    }
    ui_init(hwnd, dev, ctx);
    plugin_ui_init(dev, ctx);
    diag_log("env", "ZToZ %s | Windows %s | GPU %s",
             kAppVersion, diag_windows_version().c_str(), diag_gpu_name(dev).c_str());
    plugin_manager_instance().initialize(hwnd, &settings, safe_mode);

    // 离屏净画面（画布尺寸来自设置）
    int canvas_w = settings.canvas_width, canvas_h = settings.canvas_height;
    int canvas_fps = settings.fps;
    ID3D11Texture2D* scene_tex = nullptr;
    ID3D11RenderTargetView* scene_rtv = nullptr;
    ID3D11ShaderResourceView* scene_srv = nullptr;
    auto create_canvas = [&](int w, int h) {
        comp.cancel_transition();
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

    ReplayBuffer replay;
    replay.init(dev);

    VcamOutput vcam;
    vcam.init(dev);

    Streamer streamer;
    streamer.init(dev);

    // 托盘动态菜单回调（依赖 recorder/streamer 实例）
    g_tray.on_toggle_record = [&]() { g_pending_action = (int)HotkeyAction::ToggleRecord; };
    g_tray.on_toggle_stream = [&]() { g_pending_action = (int)HotkeyAction::ToggleStream; };
    g_tray.query_recording = [&]() { return recorder.recording(); };
    g_tray.query_streaming = [&]() { return streamer.streaming(); };
    g_tray.init(hwnd);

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
        bool ok = load_project(workspace_path.c_str(), collection, sources, source_list, all_textures, dev);
        if (ok) {
            std::printf("[main] loaded workspace.z2z\n");
        } else {
            // 主工程损坏/截断 → 尝试 .bak 备份恢复
            std::wstring bak = workspace_path + L".bak";
            if (GetFileAttributesW(bak.c_str()) != INVALID_FILE_ATTRIBUTES &&
                load_project(bak.c_str(), collection, sources, source_list, all_textures, dev)) {
                std::printf("[project] workspace.z2z corrupted, restored from workspace.z2z.bak\n");
                g_startup_notice = tr("project.restored_bak");
            }
        }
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
    if (g_startup_notice) {
        snprintf(ui_state.status_msg, sizeof(ui_state.status_msg), "%s", g_startup_notice);
        ui_state.status_msg_until = 5.0;   // 首帧后约 5 秒（ImGui::GetTime 起点）
        g_startup_notice = nullptr;
    }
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

        // 主循环安全消费 WM_DROPFILES 入队文件（WndProc 内不触碰场景/D3D）
        {
            std::vector<std::wstring> dropped;
            {
                std::lock_guard<std::mutex> lk(g_drop_mutex);
                dropped.swap(g_drop_files);
            }
            if (!dropped.empty()) {
                std::wstring project_file;
                for (const auto& p : dropped) {
                    if (lower_extension(p) == L"z2z") { project_file = p; break; }
                }
                if (!project_file.empty()) {
                    if (ui_load_project_file(project_file, ui_state, collection, sources, source_list, all_textures, history, queue))
                        diag_log("import", "project loaded: %s", utf8_from_wide(project_file).c_str());
                    else
                        diag_log("import", "project load failed: %s", utf8_from_wide(project_file).c_str());
                }
                if (collection.active()) {
                    for (const auto& p : dropped) {
                        const std::wstring ext = lower_extension(p);
                        if (ext == L"z2z") continue;
                        if (is_image_ext(ext)) {
                            SourceId sid = ui_import_image_file(p, source_list, sources, all_textures);
                            if (sid) {
                                CompositionCommand c;
                                c.type = CompositionCommand::Type::AddLayer;
                                c.source = sid;
                                c.name = utf8_from_wide(file_stem(p));
                                c.visible = true;
                                queue.push(c);
                                diag_log("import", "image: %s", utf8_from_wide(p).c_str());
                            } else {
                                diag_log("import", "image failed: %s", utf8_from_wide(p).c_str());
                            }
                        } else if (is_media_ext(ext)) {
                            MediaProps mp;
                            mp.file_path = utf8_from_wide(p);
                            CompositionCommand c;
                            c.type = CompositionCommand::Type::AddMedia;
                            c.media_props = mp;
                            c.name = utf8_from_wide(file_stem(p));
                            c.visible = true;
                            queue.push(c);
                            diag_log("import", "media: %s", utf8_from_wide(p).c_str());
                        }
                    }
                }
            }
        }

        Scene* scene = collection.active();
        const int scene_index_before = collection.active_index;

        // 有效画布尺寸与帧率（跟随合成分辨率时取场景，否则取设置）
        int eff_w = settings.canvas_width, eff_h = settings.canvas_height, eff_fps = settings.fps;
        if (scene && settings.follow_scene_resolution) {
            eff_w = scene->width; eff_h = scene->height; eff_fps = scene->fps;
        }

        // 任一输出运行中冻结画布：禁止重建 scene_tex，并把有效 W/H/FPS 锁到当前实际画布，防止四路 staging 尺寸突变。
        const bool outputs_running = recorder.recording() || replay.running() || vcam.running() || streamer.streaming();
        if (!outputs_running) {
            canvas_fps = eff_fps;
            if (eff_w != canvas_w || eff_h != canvas_h) create_canvas(eff_w, eff_h);
        } else {
            eff_w = canvas_w;
            eff_h = canvas_h;
            eff_fps = canvas_fps;
        }

        {
            Z2zRuntimeState rs{};
            rs.struct_size = (uint32_t)sizeof(Z2zRuntimeState);
            rs.api_version = Z2Z_PLUGIN_API_VERSION;
            rs.app_version = kAppVersion;
            rs.canvas_width = (uint32_t)eff_w;
            rs.canvas_height = (uint32_t)eff_h;
            rs.canvas_fps = (uint32_t)eff_fps;
            rs.scene_count = (uint32_t)collection.scenes.size();
            Scene* active_scene = collection.active();
            rs.active_scene_id = active_scene ? active_scene->id : 0u;
            if (active_scene) {
                std::snprintf(rs.active_scene, sizeof(rs.active_scene), "%s",
                              active_scene->name.c_str());
            }
            rs.recording = !recorder.recording() ? 0u : (recorder.paused() ? 2u : 1u);
            rs.streaming = static_cast<uint32_t>(streamer.state());
            rs.virtual_camera = vcam.running() ? 1u : 0u;
            rs.multi_track_audio = settings.record_multitrack_audio ? 1u : 0u;
            plugin_manager_instance().update_runtime_state(rs);
        }
        {
            const int plugin_hotkey = g_pending_plugin_hotkey.exchange(0);
            if (plugin_hotkey != 0)
                plugin_manager_instance().dispatch_hotkey_action(plugin_hotkey);
        }

        ui_new_frame();
        ui_build(ui_state, collection, queue, source_list, sources, all_textures, recorder, vcam, streamer, replay, scene_srv, scene_tex, eff_w, eff_h, eff_fps, settings, history, mixer, update_info);

        // 自动更新器已完成下载/校验/解压并启动 z2z_updater.exe：本进程优雅退出，
        // 让 updater 等待旧进程释放 exe/插件 DLL 后完成原地替换。
        if (update_info && update_info->take_restart_request()) {
            g_running = false;
            break;
        }

        // 设置中关闭回放缓冲时，安全停止正在运行的实例
        if (replay.running() && !settings.replay_buffer_enabled) replay.stop();

        // 插件宿主 API 的启停/切场景请求统一在本帧边界落地，复用现有 UI 动作与过渡逻辑。
        {
            const PluginPendingActions actions = plugin_manager_instance().take_pending_actions();
            Scene* action_scene = collection.active();
            if (actions.stream > 0) {
                if (!streamer.streaming()) {
                    AppSettings eff = settings;
                    plugin_manager_instance().apply_session_stream_target(eff);
                    ui_action_toggle_stream(ui_state, eff, streamer, action_scene);
                }
            } else if (actions.stream < 0) {
                if (streamer.state() != StreamState::Idle) streamer.stop();
            }
            if (actions.recording > 0) {
                if (!recorder.recording())
                    ui_action_toggle_record(ui_state, settings, recorder, action_scene);
            } else if (actions.recording < 0) {
                if (recorder.recording())
                    ui_action_toggle_record(ui_state, settings, recorder, action_scene);
            }
            for (const auto& scene_name : actions.switch_scenes) {
                bool found = false;
                for (int si = 0; si < (int)collection.scenes.size(); ++si) {
                    if (collection.scenes[(size_t)si].name == scene_name) {
                        ui_switch_scene(ui_state, collection, queue, si);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    diag_log("plugin", "switch_scene: scene '%s' not found", scene_name.c_str());
                }
            }
        }

        // 场景列表/热键切场景：先对当前 scene_tex 保存上一帧快照，再让命令队列切换
        bool transition_started = false;
        if (ui_state.scene_switch_pending) {
            if (settings.scene_transition_type == 1 && settings.scene_transition_ms > 0)
                comp.begin_transition(dev, ctx, scene_tex, settings.scene_transition_ms);
            transition_started = true;
            ui_state.scene_switch_pending = false;
        }

        queue.drain_into(collection, sources, (float)canvas_w, (float)canvas_h, &history, ui_state.ui_gesture_active, dev);

        // 其它使 active_index 变化的路径（工程加载/撤销等）也统一补触发过渡
        if (!transition_started && settings.scene_transition_type == 1 && settings.scene_transition_ms > 0 &&
            scene_index_before != collection.active_index) {
            comp.begin_transition(dev, ctx, scene_tex, settings.scene_transition_ms);
        }
        scene = collection.active();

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
                case 5: replay.save_replay(); break;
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
            replay.capture_frame(ctx, scene_tex);
            streamer.capture_frame(ctx, scene_tex, canvas_w, canvas_h, eff_fps);

            // 统一音频：按真实 dt 的采样小数余数累加，必要时分块混音并喂给录屏 + 推流（互不抢占）
            {
                static std::chrono::steady_clock::time_point last_audio = std::chrono::steady_clock::now();
                static double audio_frac_acc = 0.0;
                auto now_a = std::chrono::steady_clock::now();
                double dt = std::chrono::duration<double>(now_a - last_audio).count();
                last_audio = now_a;
                if (dt < 0.0) dt = 0.0;
                if (dt > 0.25) dt = 0.25;
                audio_frac_acc += 48000.0 * dt;
                size_t total_af = (size_t)audio_frac_acc;
                audio_frac_acc -= (double)total_af;
                if (total_af > 0) {
                    AudioBusParams bp;
                    bp.mic_gate_enabled = settings.mic_gate_enabled;
                    bp.mic_gate_threshold_db = settings.mic_gate_threshold_db;
                    bp.audio_ducking_enabled = settings.audio_ducking_enabled;
                    bp.ducking_threshold_db = settings.ducking_threshold_db;
                    bp.ducking_amount_db = settings.ducking_amount_db;
                    while (total_af > 0) {
                        size_t af = total_af > 4800 ? 4800 : total_af;
                        std::vector<float> abuf(af * 2);
                        std::vector<float> desktop_buf(af * 2), mic_buf(af * 2);
                        mixer.mix(scene, &collection, z0, af, abuf.data(), nullptr,
                                  desktop_buf.data(), mic_buf.data(), &bp);
                        if (recorder.recording() && !recorder.paused())
                            recorder.push_audio(abuf.data(), desktop_buf.data(), mic_buf.data(), af);
                        replay.push_audio(abuf.data(), af);
                        if (streamer.streaming())
                            streamer.push_audio_pcm(abuf.data(), af);
                        total_af -= af;
                    }
                }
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

    // 插件关闭顺序：广播 APP_CLOSING -> 释放插件 UI 纹理 -> 逆序 shutdown/FreeLibrary。
    // 必须在 D3D11 设备与 ImGui 上下文销毁前完成。
    plugin_manager_instance().broadcast_app_closing();
    plugin_ui_release_all_textures();
    plugin_manager_instance().shutdown();
    plugin_ui_shutdown();

    recorder.shutdown();
    replay.shutdown();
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
    diag_shutdown_capture();
    return 0;
}
