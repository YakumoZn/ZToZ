#include "window_capture.h"
#include "settings.h"
#include <dwmapi.h>
#include <cstring>
#include <cstdio>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")

namespace z2z {

namespace {
struct EnumCtx { HWND exclude; bool include_minimized; std::vector<WindowInfo>* list; };
BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    EnumCtx* c = (EnumCtx*)lp;
    if (hwnd == c->exclude) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    // 过滤自身进程（杜绝 z2z_render.exe 出现在列表）
    DWORD pid = 0; GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    bool iconic = IsIconic(hwnd) != 0;
    if (iconic && !c->include_minimized) return TRUE;
    LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    if (!_wcsicmp(cls, L"Progman") || !_wcsicmp(cls, L"WorkerW") || !_wcsicmp(cls, L"Shell_TrayWnd")) return TRUE;
    // 隐身 UWP 壳窗（如 TextInputHost.exe）：仅非最小化时检查 CLOAKED
    if (!iconic) {
        DWORD cloaked = 0;
        if (DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)) == S_OK && cloaked) return TRUE;
    }
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, 256);
    if (title[0] == 0) return TRUE;
    c->list->push_back({hwnd, title});
    return TRUE;
}

std::wstring window_exe(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        std::wstring p(path);
        size_t slash = p.find_last_of(L"\\/");
        out = (slash == std::wstring::npos) ? p : p.substr(slash + 1);
    }
    CloseHandle(h);
    return out;
}

std::wstring window_class_name(HWND hwnd) {
    wchar_t cls[256] = {};
    GetClassNameW(hwnd, cls, 256);
    return cls;
}

struct MatchCtx {
    HWND exclude;
    std::wstring exe, cls, title;
    HWND best = nullptr; int best_score = 0;
};
BOOL CALLBACK match_proc(HWND hwnd, LPARAM lp) {
    MatchCtx* c = (MatchCtx*)lp;
    if (hwnd == c->exclude) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    bool exe_ok = (!c->exe.empty() && window_exe(hwnd) == c->exe);
    if (!exe_ok) return TRUE;
    bool cls_ok = (!c->cls.empty() && window_class_name(hwnd) == c->cls);
    wchar_t t[256] = {}; GetWindowTextW(hwnd, t, 256);
    bool title_ok = (!c->title.empty() && std::wstring(t) == c->title);
    int score = (cls_ok && title_ok) ? 3 : (cls_ok ? 2 : 1);
    if (score > c->best_score) { c->best = hwnd; c->best_score = score; }
    return TRUE;
}
} // namespace

std::vector<WindowInfo> enum_visible_windows(HWND exclude_hwnd, bool include_minimized) {
    std::vector<WindowInfo> list;
    EnumCtx c{exclude_hwnd, include_minimized, &list};
    EnumWindows(enum_proc, (LPARAM)&c);
    return list;
}

HWND find_window_by_match(const std::string& exe_name, const std::string& window_class,
                          const std::string& title, HWND exclude_hwnd) {
    MatchCtx c;
    c.exclude = exclude_hwnd;
    c.exe = wide_from_utf8(exe_name);
    c.cls = wide_from_utf8(window_class);
    c.title = wide_from_utf8(title);
    EnumWindows(match_proc, (LPARAM)&c);
    return c.best;
}

bool WindowCaptureSource::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd) {
    dev_ = dev; ctx_ = ctx;
    if (!ctx_ && dev_) dev_->GetImmediateContext(&ctx_);
    hwnd_ = hwnd;
    if (hwnd_) {
        props_.exe_name = utf8_from_wide(window_exe(hwnd_));
        props_.window_class = utf8_from_wide(window_class_name(hwnd_));
        wchar_t t[256] = {}; GetWindowTextW(hwnd_, t, 256);
        props_.title = utf8_from_wide(t);
        RECT wr{};
        if (GetWindowRect(hwnd_, &wr)) { width = wr.right - wr.left; height = wr.bottom - wr.top; }
    }
    return true;
}

void WindowCaptureSource::shutdown() {
    wgc_.shutdown();
    if (srv_) { srv_->Release(); srv_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    hwnd_ = nullptr; dev_ = nullptr; ctx_ = nullptr;
    using_wgc_ = false;
}

void WindowCaptureSource::apply_props(const WindowCaptureProps& p) {
    bool target_changed = (p.exe_name != props_.exe_name || p.window_class != props_.window_class ||
                           p.title != props_.title);
    bool method_changed = (p.method != props_.method);
    bool cursor_changed = (p.capture_cursor != props_.capture_cursor);
    bool border_changed = (p.hide_border != props_.hide_border);
    props_ = p;
    wgc_.client_area = p.client_area;
    wgc_.capture_cursor = p.capture_cursor;
    wgc_.hide_border = p.hide_border;
    if (target_changed || method_changed) {
        wgc_.shutdown();
        using_wgc_ = false;
        if (target_changed) { hwnd_ = nullptr; resolve_target(); }
    } else if (cursor_changed || border_changed) {
        wgc_.apply_session_options();   // 热切换光标/黄框，无需重建会话
    }
}

void WindowCaptureSource::resolve_target() {
    if (hwnd_ && IsWindow(hwnd_)) return;
    if (!props_.exe_name.empty() || !props_.title.empty()) {
        hwnd_ = find_window_by_match(props_.exe_name, props_.window_class, props_.title, nullptr);
        status_ = hwnd_ ? "reconnecting" : "target lost";
    }
}

bool WindowCaptureSource::try_wgc() {
    if (!hwnd_ || !IsWindow(hwnd_)) return false;
    return wgc_.init(dev_, ctx_, hwnd_);
}

void WindowCaptureSource::rebuild_texture(int w, int h) {
    if (tex_ && w_ == w && h_ == h) return;
    if (srv_) { srv_->Release(); srv_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex_))) return;
    dev_->CreateShaderResourceView(tex_, nullptr, &srv_);
    w_ = w; h_ = h;
}

bool WindowCaptureSource::capture_gdi() {
    if (!hwnd_ || !IsWindow(hwnd_)) return false;
    auto now = std::chrono::steady_clock::now();
    if (now - last_gdi_ < std::chrono::milliseconds(33)) return srv_ != nullptr;

    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return false;
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
    rebuild_texture(w, h);
    if (!tex_) return false;

    HDC hdcWin = GetDC(hwnd_);
    HDC memDC = CreateCompatibleDC(hdcWin);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbmp = CreateDIBSection(memDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbmp) { DeleteDC(memDC); ReleaseDC(hwnd_, hdcWin); return false; }
    HGDIOBJ old = SelectObject(memDC, hbmp);
    BOOL ok = PrintWindow(hwnd_, memDC, PW_RENDERFULLCONTENT);
    SelectObject(memDC, old);
    if (ok && bits) {
        uint8_t* p = (uint8_t*)bits;
        for (int i = 0; i < w * h; ++i) p[i * 4 + 3] = 255;   // GDI 兼容模式仍洗 Alpha
        ctx_->UpdateSubresource(tex_, 0, nullptr, bits, w * 4, 0);
    }
    DeleteObject(hbmp); DeleteDC(memDC); ReleaseDC(hwnd_, hdcWin);
    last_gdi_ = now;
    return ok != FALSE;
}

HRESULT WindowCaptureSource::begin_read(ID3D11ShaderResourceView*& srv) {
    srv = srv_;
    if (!hwnd_ || !IsWindow(hwnd_)) { resolve_target(); }
    if (!hwnd_) return srv_ ? S_OK : E_FAIL;

    if (props_.method == 2) {   // 强制 GDI
        capture_gdi();
        status_ = "GDI";
        srv = srv_; return srv_ ? S_OK : E_FAIL;
    }

    if (!using_wgc_) {
        if (try_wgc()) using_wgc_ = true;
        else if (props_.method == 1) { srv = srv_; return srv_ ? S_OK : E_FAIL; }
    }
    if (using_wgc_) {
        ID3D11ShaderResourceView* wsrv = nullptr;
        int w = 0, h = 0;
        if (SUCCEEDED(wgc_.acquire_frame(wsrv, w, h))) {
            width = w; height = h; status_ = "WGC";
            srv = wsrv; return S_OK;
        }
        // 首帧未到 / 获取失败：非阻塞返回上一帧，等后续帧自然更新（不切 GDI 造成抖动）
        srv = srv_; return srv_ ? S_OK : E_FAIL;
    }

    capture_gdi();
    srv = srv_;
    return srv_ ? S_OK : E_FAIL;
}

} // namespace z2z
