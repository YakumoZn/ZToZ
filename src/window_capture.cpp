#include "window_capture.h"
#include <cstring>
#include <cstdio>

#pragma comment(lib, "gdi32.lib")

namespace z2z {

namespace {
struct EnumCtx {
    HWND exclude;
    std::vector<WindowInfo>* list;
};
BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    EnumCtx* c = (EnumCtx*)lp;
    if (hwnd == c->exclude) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (IsIconic(hwnd)) return TRUE;
    LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, 256);
    if (title[0] == 0) return TRUE;
    c->list->push_back({hwnd, title});
    return TRUE;
}
} // namespace

std::vector<WindowInfo> enum_visible_windows(HWND exclude_hwnd) {
    std::vector<WindowInfo> list;
    EnumCtx c{exclude_hwnd, &list};
    EnumWindows(enum_proc, (LPARAM)&c);
    return list;
}

bool WindowCaptureSource::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd) {
    dev_ = dev; ctx_ = ctx; hwnd_ = hwnd;
    RECT wr{};
    if (hwnd_ && GetWindowRect(hwnd_, &wr)) {
        width = wr.right - wr.left;    // Z2ZSource 字段，用于新图层按宽高比
        height = wr.bottom - wr.top;
    }
    return hwnd_ != nullptr;
}

void WindowCaptureSource::shutdown() {
    if (srv_) { srv_->Release(); srv_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    hwnd_ = nullptr;
    dev_ = nullptr; ctx_ = nullptr;
}

bool WindowCaptureSource::capture_into_texture() {
    if (!hwnd_ || !IsWindow(hwnd_)) return false;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return false;
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;

    // 尺寸变化 → 重建纹理
    if (!tex_ || width != w || height != h) {
        if (srv_) { srv_->Release(); srv_ = nullptr; }
        if (tex_) { tex_->Release(); tex_ = nullptr; }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex_))) return false;
        dev_->CreateShaderResourceView(tex_, nullptr, &srv_);
        width = w; height = h;
    }

    HDC hdcWin = GetDC(hwnd_);
    HDC memDC = CreateCompatibleDC(hdcWin);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // 负值 = top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbmp = CreateDIBSection(memDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbmp) { DeleteDC(memDC); ReleaseDC(hwnd_, hdcWin); return false; }

    HGDIOBJ old = SelectObject(memDC, hbmp);
    BOOL ok = PrintWindow(hwnd_, memDC, PW_RENDERFULLCONTENT);
    SelectObject(memDC, old);

    if (ok && bits) {
        // 32bpp DIB 的 alpha 字节通常为 0，置 255 保证不透明（预乘混合）
        uint8_t* p = (uint8_t*)bits;
        for (int i = 0; i < w * h; ++i) p[i * 4 + 3] = 255;
        ctx_->UpdateSubresource(tex_, 0, nullptr, bits, w * 4, 0);
    }

    DeleteObject(hbmp);
    DeleteDC(memDC);
    ReleaseDC(hwnd_, hdcWin);
    return ok != FALSE;
}

HRESULT WindowCaptureSource::begin_read(ID3D11ShaderResourceView*& srv) {
    if (!hwnd_ || !IsWindow(hwnd_) || IsIconic(hwnd_)) {
        srv = srv_;   // 关闭/最小化：保持上一帧
        return srv_ ? S_OK : E_FAIL;
    }
    auto now = std::chrono::steady_clock::now();
    if (now - last_capture_ < std::chrono::milliseconds(33)) {
        srv = srv_;   // 节流到 ~30fps（PrintWindow 开销较大）
        return srv_ ? S_OK : E_FAIL;
    }
    if (capture_into_texture()) last_capture_ = now;
    srv = srv_;
    return srv_ ? S_OK : E_FAIL;
}

} // namespace z2z
