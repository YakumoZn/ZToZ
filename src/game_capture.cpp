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
    if (!GetMonitorInfoW(mon, &mi)) return false;
    const int tol = 8;   // 放宽到 8px 兼容边界/DPI 取整，仍远小于任务栏高度
    // 窗口外框覆盖显示器（含 ±2px 容差兼容边界/DPI）
    RECT wr{};
    if (GetWindowRect(h, &wr) &&
        wr.left <= mi.rcMonitor.left + tol && wr.top <= mi.rcMonitor.top + tol &&
        wr.right >= mi.rcMonitor.right - tol && wr.bottom >= mi.rcMonitor.bottom - tol)
        return true;
    // 独占/无边框全屏：客户区映射到屏幕坐标覆盖显示器
    RECT cr{};
    if (GetClientRect(h, &cr)) {
        POINT tl{cr.left, cr.top}, br{cr.right, cr.bottom};
        if (ClientToScreen(h, &tl) && ClientToScreen(h, &br) &&
            tl.x <= mi.rcMonitor.left + tol && tl.y <= mi.rcMonitor.top + tol &&
            br.x >= mi.rcMonitor.right - tol && br.y >= mi.rcMonitor.bottom - tol)
            return true;
    }
    return false;
}

// 判断是否应被忽略的浮窗（工具窗/隐身系统窗/输入法/外壳，防其抖动误踢 DXGI 兜底）
bool is_noise_window(HWND h) {
    if (!h) return true;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return true;
    wchar_t cls[64] = {}; GetClassNameW(h, cls, 64);
    if (!_wcsicmp(cls, L"Shell_TrayWnd") || !_wcsicmp(cls, L"Progman") || !_wcsicmp(cls, L"WorkerW")) return true;
    DWORD cloaked = 0;
    if (DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)) == S_OK && cloaked) return true;
    std::wstring exe = game_window_exe(h);
    if (!exe.empty() && !_wcsicmp(exe.c_str(), L"TextInputHost.exe")) return true;
    return false;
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
    bool target_changed = (p.mode == 1) &&
        (p.target_exe != props_.target_exe || p.target_class != props_.target_class || p.target_title != props_.target_title);
    bool cursor_changed = (p.capture_cursor != props_.capture_cursor);
    bool border_changed = (p.hide_border != props_.hide_border);
    props_ = p;
    wgc_.client_area = p.client_area;
    wgc_.capture_cursor = p.capture_cursor;
    wgc_.hide_border = p.hide_border;
    if (mode_changed || target_changed) {
        detach();
        was_iconic_ = false;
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
        // 目标仍有效且进程名匹配：直接复用，避免每帧 EnumWindows
        if (target_ && IsWindow(target_) && !current_exe_.empty() && current_exe_ == props_.target_exe) {
            // 隐藏启动器切真正游戏窗：不可见且未最小化时，允许按配置重新查找可见窗口
            if (!IsWindowVisible(target_) && !IsIconic(target_)) {
                HWND found = find_window_by_match(props_.target_exe, props_.target_class, props_.target_title, nullptr);
                return found ? found : target_;
            }
            return target_;
        }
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
        last_retry_ = {};
        status_ = "WGC";
        std::printf("[game_capture] attach %s (hwnd=%p)\n", current_exe_.c_str(), (void*)target_);
    } else {
        status_ = "WGC retry";
        last_retry_ = std::chrono::steady_clock::now();
    }
}

void GameCaptureSource::detach() {
    wgc_.shutdown();
    stop_dxgi_fallback();
    target_ = nullptr;
    target_monitor_ = nullptr;
    current_exe_.clear();
    status_ = "waiting";
    was_iconic_ = false;
    logged_fs_mismatch_ = false;
    width = 0;
    height = 0;
    last_retry_ = {};
    dxgi_cooldown_until_ = {};
    last_poll_ = {};
    want_dxgi_candidate_ = false;
    want_dxgi_stable_ = false;
    want_dxgi_since_ = {};
}

void GameCaptureSource::start_dxgi_fallback(HMONITOR monitor) {
    if (using_dxgi_) return;
    HMONITOR m = monitor ? monitor : (target_ ? MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST) : nullptr);
    const auto now = std::chrono::steady_clock::now();
    dxgi_shared_ = acquire_shared_dxgi_capture(dev_, m);
    if (dxgi_shared_) {
        wgc_.shutdown();
        using_dxgi_ = true;
        dxgi_monitor_ = m;
        dxgi_start_ = now;
        dxgi_cooldown_until_ = {};
        status_ = "DXGI 兜底";
        std::printf("[game_capture] enter DXGI fallback (monitor=%p)\n", (void*)m);
    } else {
        dxgi_cooldown_until_ = now + std::chrono::seconds(3);
    }
}

void GameCaptureSource::stop_dxgi_fallback() {
    const bool was_active = using_dxgi_ || dxgi_shared_ || dxgi_slot_;
    if (!was_active) return;   // 未处于 DXGI 兜底：绝不清理/打印，避免进入/退出日志伪循环
    if (dxgi_slot_ && dxgi_shared_) { dxgi_shared_->end_read(dxgi_slot_); dxgi_slot_ = nullptr; }
    dxgi_shared_.reset();
    dxgi_monitor_ = nullptr;
    using_dxgi_ = false;
    std::printf("[game_capture] exit DXGI fallback\n");
}

HRESULT GameCaptureSource::begin_read(ID3D11ShaderResourceView*& srv) {
    srv = nullptr;
    if (!dev_) return E_FAIL;
    if (target_ && !IsWindow(target_)) detach();   // 目标失效句柄：立即复位，绝不死抓

    HWND t = pick_target();
    if (t != target_) attach(t);
    if (!target_) return E_FAIL;

    auto now = std::chrono::steady_clock::now();

    // 底层 WGC 连续取帧失败：先关闭旧引擎，交给下面的统一重试路径重建
    if (!using_dxgi_ && wgc_.is_failed()) {
        wgc_.shutdown();
        last_retry_ = {};
        status_ = "WGC retry";
    }

    // 最小化 → 恢复边沿：重建 WGC 会话（WinRT 在最小化窗口上创建的会话恢复后可能永久停帧）
    bool iconic = IsIconic(target_) != 0;
    if (!iconic && was_iconic_ && !using_dxgi_) {
        wgc_.shutdown();
        if (wgc_.init(dev_, ctx_, target_)) {
            last_frame_ = std::chrono::steady_clock::now();
            last_retry_ = {};
            status_ = "WGC";
        } else {
            last_retry_ = std::chrono::steady_clock::now();
            status_ = "WGC retry";
        }
    }
    was_iconic_ = iconic;

    // 确定性「全屏直走 DXGI」判定（不再依赖脆弱的 WGC 停帧看门狗）
    HMONITOR cur_mon = MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST);
    bool fs_visible = IsWindow(target_) && !iconic && is_fullscreen(target_);
    HWND fg = GetForegroundWindow();
    DWORD fg_pid = 0, tgt_pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fg_pid);
    GetWindowThreadProcessId(target_, &tgt_pid);
    bool covered = (fg && fg != target_ && fg_pid != tgt_pid && !is_noise_window(fg) &&
                    MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) == cur_mon);
    now = std::chrono::steady_clock::now();
    const bool want_dxgi_raw = props_.dxgi_fallback && fs_visible && !covered && now >= dxgi_cooldown_until_;
    // 迟滞防抖：目标状态连续稳定 300ms 才提交 WGC <-> DXGI 迁移，杜绝前后台/噪声窗切换时每帧重建。
    if (want_dxgi_raw != want_dxgi_candidate_) {
        want_dxgi_candidate_ = want_dxgi_raw;
        want_dxgi_since_ = now;
    }
    if (want_dxgi_candidate_ != want_dxgi_stable_ &&
        now - want_dxgi_since_ >= std::chrono::milliseconds(300)) {
        want_dxgi_stable_ = want_dxgi_candidate_;
    }
    const bool want_dxgi = want_dxgi_stable_;

    // 诊断：前台即目标但 is_fullscreen 判 false（仅状态变化打印一次坐标）
    if (fg == target_ && !fs_visible && !logged_fs_mismatch_) {
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        GetMonitorInfoW(cur_mon, &mi);
        RECT wr{}; GetWindowRect(target_, &wr);
        std::printf("[game_capture] fg==target but not fullscreen: win=(%d,%d,%d,%d) mon=(%d,%d,%d,%d)\n",
                    (int)wr.left, (int)wr.top, (int)wr.right, (int)wr.bottom,
                    (int)mi.rcMonitor.left, (int)mi.rcMonitor.top, (int)mi.rcMonitor.right, (int)mi.rcMonitor.bottom);
        logged_fs_mismatch_ = true;
    } else if (fg != target_ || fs_visible) {
        logged_fs_mismatch_ = false;
    }

    // 状态迁移（单一真相源）
    if (want_dxgi && !using_dxgi_) {
        start_dxgi_fallback(cur_mon);
    } else if (!want_dxgi && using_dxgi_) {
        stop_dxgi_fallback();
        dxgi_cooldown_until_ = now + std::chrono::seconds(3);   // 退出后冷却，杜绝短时间反复重建
        if (!iconic) {
            wgc_.shutdown();
            last_frame_ = now;
            if (wgc_.init(dev_, ctx_, target_)) {
                last_retry_ = {};
                status_ = "WGC";
            } else {
                last_retry_ = now;
                status_ = "WGC retry";
            }
        }
    } else if (using_dxgi_ && cur_mon != dxgi_monitor_) {
        stop_dxgi_fallback();
        dxgi_cooldown_until_ = now + std::chrono::seconds(3);   // 跨屏切换同走迟滞冷却，防边界抖动循环
    }

    if (using_dxgi_) {
        if (!dxgi_shared_) return E_FAIL;
        SharedFrameSlot* slot = nullptr;
        if (dxgi_shared_->begin_read(slot) == SyncResult::Ok && slot) {
            dxgi_slot_ = slot;
            width = (int)dxgi_shared_->width(); height = (int)dxgi_shared_->height();
            last_frame_ = std::chrono::steady_clock::now();
            status_ = "DXGI 兜底";
            srv = slot->srvB; return S_OK;
        }
        const auto now_dxgi = std::chrono::steady_clock::now();
        const bool never_ok = last_frame_ < dxgi_start_;
        const bool stalled = never_ok
            ? (now_dxgi - dxgi_start_ > std::chrono::milliseconds(2000))
            : (now_dxgi - last_frame_ > std::chrono::milliseconds(2000));
        if (stalled) {
            stop_dxgi_fallback();
            dxgi_cooldown_until_ = now_dxgi + std::chrono::seconds(3);
            if (!iconic) {
                wgc_.shutdown();
                if (wgc_.init(dev_, ctx_, target_)) {
                    last_frame_ = now_dxgi;
                    last_retry_ = {};
                    status_ = "WGC";
                } else {
                    last_retry_ = now_dxgi;
                    status_ = "WGC retry";
                }
            } else {
                status_ = "waiting";
            }
        }
        return E_FAIL;
    }

    if (!wgc_.active()) {
        const auto now_retry = std::chrono::steady_clock::now();
        const bool dxgi_ready = want_dxgi;
        if (dxgi_ready) return E_FAIL;   // 已判定走 DXGI（含稳定迟滞/冷却），避免同帧再重建 WGC
        if (!iconic) {
            if (last_retry_.time_since_epoch().count() == 0 ||
                now_retry - last_retry_ >= std::chrono::milliseconds(500)) {
                if (wgc_.init(dev_, ctx_, target_)) {
                    last_frame_ = now_retry;
                    last_retry_ = {};
                    status_ = "WGC";
                } else {
                    last_retry_ = now_retry;
                    status_ = "WGC retry";
                    return E_FAIL;
                }
            } else {
                return E_FAIL;
            }
        } else {
            return E_FAIL;
        }
    }

    ID3D11ShaderResourceView* wsrv = nullptr;
    int w = 0, h = 0;
    HRESULT whr = wgc_.acquire_frame(wsrv, w, h);
    if (SUCCEEDED(whr)) {
        if (whr == S_OK) last_frame_ = std::chrono::steady_clock::now();
        width = w; height = h;
        status_ = "WGC";
        srv = wsrv; return S_OK;
    }
    return E_FAIL;
}

void GameCaptureSource::end_read() {
    if (dxgi_slot_ && dxgi_shared_) { dxgi_shared_->end_read(dxgi_slot_); dxgi_slot_ = nullptr; }
}

} // namespace z2z
