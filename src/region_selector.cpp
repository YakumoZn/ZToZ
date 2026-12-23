// Z2z v0.4.2 —— 区域框选实现：半透明暗遮罩 + 十字光标 + 拖拽高亮 + 实时尺寸标签。
#define NOMINMAX
#include "region_selector.h"
#include <algorithm>
#include <cstdio>

namespace z2z {

namespace {
const wchar_t* kCls = L"Z2zRegionSelector";
HINSTANCE g_hinst = nullptr;
RegionResult g_result;
RECT g_sel{};
POINT g_start{};
bool g_dragging = false;
struct MonState { int found = -1; int counter = 0; int target_l = 0; int target_t = 0; };
}

static LRESULT CALLBACK RegionWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_LBUTTONDOWN: {
        g_start.x = (short)LOWORD(l); g_start.y = (short)HIWORD(l);
        g_dragging = true;
        SetCapture(h);
        SetRect(&g_sel, g_start.x, g_start.y, g_start.x, g_start.y);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_dragging) {
            const LONG x = (LONG)(short)LOWORD(l), y = (LONG)(short)HIWORD(l);
            g_sel.left = std::min(g_start.x, x); g_sel.top = std::min(g_start.y, y);
            g_sel.right = std::max(g_start.x, x); g_sel.bottom = std::max(g_start.y, y);
            InvalidateRect(h, nullptr, TRUE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_dragging) {
            g_dragging = false;
            if (GetCapture() == h) ReleaseCapture();
            const LONG x = (LONG)(short)LOWORD(l), y = (LONG)(short)HIWORD(l);
            g_sel.left = std::min(g_start.x, x); g_sel.top = std::min(g_start.y, y);
            g_sel.right = std::max(g_start.x, x); g_sel.bottom = std::max(g_start.y, y);
            const int w = g_sel.right - g_sel.left, hh = g_sel.bottom - g_sel.top;
            if (w >= 16 && hh >= 16) {
                g_result.valid = true;
                g_result.left = g_sel.left; g_result.top = g_sel.top;
                g_result.right = g_sel.right; g_result.bottom = g_sel.bottom;
                // 所属显示器 + 下标
                POINT c{ (g_sel.left + g_sel.right) / 2, (g_sel.top + g_sel.bottom) / 2 };
                HMONITOR mon = MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{ sizeof(mi) };
                if (GetMonitorInfoW(mon, &mi)) {
                    g_result.mon_left = mi.rcMonitor.left; g_result.mon_top = mi.rcMonitor.top;
                    g_result.mon_w = mi.rcMonitor.right - mi.rcMonitor.left;
                    g_result.mon_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
                    MonState ms;
                    ms.target_l = mi.rcMonitor.left; ms.target_t = mi.rcMonitor.top;
                    EnumDisplayMonitors(nullptr, nullptr,
                        [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
                            MonState* s = (MonState*)lp;
                            MONITORINFO m2{ sizeof(m2) };
                            GetMonitorInfoW(hm, &m2);
                            if (m2.rcMonitor.left == s->target_l && m2.rcMonitor.top == s->target_t) { s->found = s->counter; return FALSE; }
                            s->counter++;
                            return TRUE;
                        }, (LPARAM)&ms);
                    g_result.monitor_index = ms.found >= 0 ? ms.found : 0;
                }
            }
            DestroyWindow(h);
        }
        return 0;
    case WM_RBUTTONDOWN:
    case WM_KEYDOWN:
        if (m == WM_KEYDOWN && w != VK_ESCAPE) break;
        g_dragging = false;
        if (GetCapture() == h) ReleaseCapture();
        DestroyWindow(h);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc{}; GetClientRect(h, &rc);
        HBRUSH dim = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &rc, dim);
        DeleteObject(dim);
        if (g_sel.right > g_sel.left && g_sel.bottom > g_sel.top) {
            HBRUSH border = CreateSolidBrush(RGB(255, 255, 255));
            FrameRect(dc, &g_sel, border);
            DeleteObject(border);
            const int w = g_sel.right - g_sel.left, hh = g_sel.bottom - g_sel.top;
            wchar_t buf[64];
            swprintf(buf, 64, L"%d × %d", w, hh);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            const LONG ty = std::max(g_sel.top - 22L, 0L);
            TextOutW(dc, g_sel.left + 4, ty, buf, (int)wcslen(buf));
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

RegionResult select_region() {
    g_result = RegionResult{};
    g_sel = RECT{};
    g_dragging = false;
    g_hinst = GetModuleHandleW(nullptr);

    const int sx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int sy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = RegionWndProc;
    wc.hInstance = g_hinst;
    wc.lpszClassName = kCls;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32515));   // IDC_CROSS
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW,
                                kCls, L"", WS_POPUP, sx, sy, sw, sh,
                                nullptr, nullptr, g_hinst, nullptr);
    if (hwnd) {
        SetLayeredWindowAttributes(hwnd, 0, 120, LWA_ALPHA);   // 半透明遮罩
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    UnregisterClassW(kCls, g_hinst);
    return g_result;
}

} // namespace z2z
