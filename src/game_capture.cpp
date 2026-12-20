#include "game_capture.h"
#include "window_capture.h"
#include "settings.h"
#include <dwmapi.h>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "dwmapi.lib")

namespace z2z {

namespace {
std::wstring game_window_exe(HWND hwnd) {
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

bool is_fullscreen(HWND h) {
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfo(mon, &mi)) return false;
    RECT wr{};
    if (!GetWindowRect(h, &wr)) return false;
    return (std::abs((int)wr.left - (int)mi.rcMonitor.left) <= 2 &&
            std::abs((int)wr.top - (int)mi.rcMonitor.top) <= 2 &&
            std::abs((int)wr.right - (int)mi.rcMonitor.right) <= 2 &&
            std::abs((int)wr.bottom - (int)mi.rcMonitor.bottom) <= 2);
}

bool hotkey_down(int hotkey) {
    switch (hotkey) {
    case 0: return (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    case 1: return (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    case 2: return (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    case 3: return (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    case 4: return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 &&
                    (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 &&
                    (GetAsyncKeyState('G') & 0x8000) != 0;
    default: return false;
    }
}
} // namespace

bool GameCaptureSource::init(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    dev_ = dev; ctx_ = ctx;
    if (!ctx_ && dev_) dev_->GetImmediateContext(&ctx_);
    return true;
}

void GameCaptureSource::shutdown() {
    detach();
    dev_ = nullptr; ctx_ = nullptr;
}

void GameCaptureSource::apply_props(const GameCaptureProps& p) {
    bool mode_changed = (p.mode != props_.mode);
    bool cursor_changed = (p.capture_cursor != props_.capture_cursor);
    bool border_changed = (p.hide_border != props_.hide_border);
    props_ = p;
    wgc_.client_area = p.client_area;
    wgc_.capture_cursor = p.capture_cursor;
    wgc_.hide_border = p.hide_border;
    if (mode_changed) {
        detach();
        last_poll_ = {};
        hotkey_prev_ = false;
    } else if (cursor_changed || border_changed) {
        wgc_.apply_session_options();   // 热切换光标/黄框
    }
}

bool GameCaptureSource::good_window(HWND h) const {
    if (!h || !IsWindowVisible(h) || IsIconic(h)) return false;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[64] = {}; GetClassNameW(h, cls, 64);
    if (!_wcsicmp(cls, L"Progman") || !_wcsicmp(cls, L"WorkerW") || !_wcsicmp(cls, L"Shell_TrayWnd")) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    DWORD cloaked = 0;
    if (DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)) == S_OK && cloaked) return false;
    return true;
}

HWND GameCaptureSource::pick_target() {
    if (props_.mode == 1) {   // SpecificWindow：按 exe/class/title 重连
        return find_window_by_match(props_.target_exe, props_.target_class, props_.target_title, nullptr);
    }
    if (props_.mode == 2) {   // HotkeyForeground：边沿触发
        bool down = hotkey_down(props_.hotkey);
        bool edge = down && !hotkey_prev_;
        hotkey_prev_ = down;
        if (edge) {
            HWND fg = GetForegroundWindow();
            if (good_window(fg)) return fg;
        }
        return target_;
    }
    // AnyFullscreen：低频轮询前台窗口
    auto now = std::chrono::steady_clock::now();
    if (now - last_poll_ < std::chrono::milliseconds(300)) return target_;
    last_poll_ = now;
    HWND fg = GetForegroundWindow();
    if (good_window(fg) && is_fullscreen(fg)) return fg;
    return target_;
}

void GameCaptureSource::attach(HWND h) {
    if (target_ == h) return;
    detach();
    target_ = h;
    if (!target_) { status_ = "waiting"; return; }
    current_exe_ = utf8_from_wide(game_window_exe(target_));
    target_monitor_ = MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST);
    last_frame_ = std::chrono::steady_clock::now();
    wgc_.shutdown();
    if (wgc_.init(dev_, ctx_, target_)) {
        using_dxgi_ = false;
        status_ = "WGC";
    }
}

void GameCaptureSource::detach() {
    wgc_.shutdown();
    stop_dxgi_fallback();
    target_ = nullptr;
    target_monitor_ = nullptr;
    current_exe_.clear();
    status_ = "waiting";
}

void GameCaptureSource::start_dxgi_fallback(HMONITOR monitor) {
    if (using_dxgi_) return;
    wgc_.shutdown();
    dxgi_.shutdown();
    if (dxgi_.init(dev_, monitor)) {
        using_dxgi_ = true;
        status_ = "DXGI";
    }
}

void GameCaptureSource::stop_dxgi_fallback() {
    if (dxgi_slot_) { dxgi_.end_read(dxgi_slot_); dxgi_slot_ = nullptr; }
    dxgi_.shutdown();
    using_dxgi_ = false;
}

HRESULT GameCaptureSource::begin_read(ID3D11ShaderResourceView*& srv) {
    srv = nullptr;
    if (!dev_) return E_FAIL;

    HWND t = pick_target();
    if (t != target_) attach(t);
    if (!target_) return E_FAIL;

    if (!using_dxgi_) {
        if (!wgc_.active()) {
            // WGC 初始化失败 → DXGI 兜底
            if (props_.dxgi_fallback && target_monitor_) start_dxgi_fallback(target_monitor_);
            else return E_FAIL;
        } else {
            ID3D11ShaderResourceView* wsrv = nullptr;
            int w = 0, h = 0;
            HRESULT whr = wgc_.acquire_frame(wsrv, w, h);
            if (SUCCEEDED(whr)) {   // S_OK 或 S_FALSE 都渲染，绝不闪烁
                if (whr == S_OK) last_frame_ = std::chrono::steady_clock::now();   // 仅真正新帧喂 DXGI 看门狗
                width = w; height = h;
                status_ = "WGC";
                srv = wsrv; return S_OK;
            }
            // 连续 1.5s 无新帧 → DXGI 兜底（真独占全屏）
            auto now = std::chrono::steady_clock::now();
            if (props_.dxgi_fallback && target_monitor_ &&
                now - last_frame_ > std::chrono::milliseconds(1500)) {
                start_dxgi_fallback(target_monitor_);
            } else {
                return E_FAIL;
            }
        }
    }

    if (using_dxgi_) {
        SharedFrameSlot* slot = nullptr;
        if (dxgi_.begin_read(slot) == SyncResult::Ok && slot) {
            dxgi_slot_ = slot;
            width = (int)dxgi_.width(); height = (int)dxgi_.height();
            status_ = "DXGI";
            srv = slot->srvB; return S_OK;
        }
        return E_FAIL;
    }
    return E_FAIL;
}

void GameCaptureSource::end_read() {
    if (dxgi_slot_) { dxgi_.end_read(dxgi_slot_); dxgi_slot_ = nullptr; }
}

} // namespace z2z
