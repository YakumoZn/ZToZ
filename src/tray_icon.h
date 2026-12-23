#pragma once
// Z2z v0.4.2 —— 系统托盘：Shell_NotifyIconW + TaskbarCreated 自动重建 + 动态菜单。
#include <Windows.h>
#include <string>
#include <functional>

namespace z2z {

struct TrayIcon {
    ~TrayIcon() { shutdown(); }
    bool init(HWND hwnd);
    void shutdown();
    void update_tooltip(const std::wstring& tip);
    LRESULT handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // 回调（main.cpp 注入）
    std::function<void()> on_show_window;
    std::function<void()> on_toggle_record;
    std::function<void()> on_toggle_stream;
    std::function<void()> on_quit;
    std::function<bool()> query_recording;
    std::function<bool()> query_streaming;

private:
    void rebuild();
    void show_menu();

    HWND hwnd_ = nullptr;
    bool added_ = false;
    UINT taskbar_created_ = 0;
    std::wstring tip_;
};

} // namespace z2z
