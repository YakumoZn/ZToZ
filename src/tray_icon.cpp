// Z2z v0.4.2 —— 系统托盘实现。遵循 Win32 规范：TrackPopupMenuEx 前 SetForegroundWindow、后 WM_NULL。
#include "tray_icon.h"
#include "i18n.h"
#include "settings.h"
#include <cstdio>

namespace z2z {

namespace {
const UINT kTrayMsg = WM_APP + 101;
enum { CmdShow = 1, CmdRecord = 2, CmdStream = 3, CmdQuit = 4 };

void fallback_show_window(HWND hwnd) {
    if (!hwnd) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
}

bool TrayIcon::init(HWND hwnd) {
    hwnd_ = hwnd;
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    rebuild();
    return added_;
}

void TrayIcon::shutdown() {
    if (added_ && hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);   // 杜绝残留幽灵图标
    }
    added_ = false;
}

void TrayIcon::rebuild() {
    if (!hwnd_) return;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    HICON icon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(101), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    bool owned = (icon != nullptr);
    if (!icon) icon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));   // IDI_APPLICATION 兜底

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kTrayMsg;
    nid.hIcon = icon;
    wcsncpy_s(nid.szTip, tip_.empty() ? L"Z2z" : tip_.c_str(), _TRUNCATE);
    Shell_NotifyIconW(added_ ? NIM_MODIFY : NIM_ADD, &nid);
    added_ = true;
    if (owned) DestroyIcon(icon);
}

void TrayIcon::update_tooltip(const std::wstring& tip) {
    tip_ = tip;
    if (added_ && hwnd_) rebuild();
}

LRESULT TrayIcon::handle_message(HWND hwnd, UINT msg, WPARAM, LPARAM lp) {
    if (taskbar_created_ && msg == taskbar_created_) {
        added_ = false;   // explorer 重启后必须重新 ADD
        rebuild();
        return 1;
    }
    if (msg != kTrayMsg) return 0;
    const UINT m = LOWORD(lp);
    if (m == WM_LBUTTONUP || m == WM_LBUTTONDBLCLK) {
        if (on_show_window) on_show_window();
        else fallback_show_window(hwnd_);
    } else if (m == WM_RBUTTONUP || m == WM_CONTEXTMENU) {
        show_menu();
    }
    return 1;
}

void TrayIcon::show_menu() {
    if (!hwnd_) return;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, CmdShow, wide_from_utf8(tr("tray.show")).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool rec = query_recording ? query_recording() : false;
    AppendMenuW(menu, MF_STRING, CmdRecord, wide_from_utf8(tr(rec ? "tray.stop_record" : "tray.start_record")).c_str());
    const bool strm = query_streaming ? query_streaming() : false;
    AppendMenuW(menu, MF_STRING, CmdStream, wide_from_utf8(tr(strm ? "tray.stop_stream" : "tray.start_stream")).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CmdQuit, wide_from_utf8(tr("tray.quit")).c_str());

    SetForegroundWindow(hwnd_);
    POINT pt{}; GetCursorPos(&pt);
    const UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case CmdShow:   if (on_show_window) on_show_window(); else fallback_show_window(hwnd_); break;
    case CmdRecord: if (on_toggle_record) on_toggle_record(); break;
    case CmdStream: if (on_toggle_stream) on_toggle_stream(); break;
    case CmdQuit:   if (on_quit) on_quit(); break;
    default: break;
    }
}

} // namespace z2z
