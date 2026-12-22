#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <chrono>
#include <vector>
#include <string>
#include "scene.h"
#include "wgc_capture.h"

namespace z2z {

struct WindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
};

// 枚举当前可见的顶层窗口（过滤空标题/不可见/最小化/工具窗口/自身/隐身 UWP/排除窗口）
std::vector<WindowInfo> enum_visible_windows(HWND exclude_hwnd, bool include_minimized = false);

// 按 exe/class/title 匹配目标窗口（重连用）；返回 0 = 未找到
HWND find_window_by_match(const std::string& exe_name, const std::string& window_class,
                          const std::string& title, HWND exclude_hwnd);

// 单窗口采集源：默认 WGC GPU 采集（60/144fps+），失败按选项回退 GDI PrintWindow。
class WindowCaptureSource final : public Z2ZSource {
public:
    ~WindowCaptureSource() override { shutdown(); }
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd);
    void shutdown();
    void apply_props(const WindowCaptureProps& p);   // 每帧应用（选项/方法/重连）
    WindowCaptureProps window_props() const { return props_; }
    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override;
    void end_read() override {}
    std::string status() const { return status_; }    // "WGC" / "GDI" / "reconnecting..."
    DWORD target_pid() const { DWORD pid = 0; if (hwnd_) GetWindowThreadProcessId(hwnd_, &pid); return pid; }

private:
    bool capture_gdi();
    bool try_wgc();
    void rebuild_texture(int w, int h);
    void resolve_target();

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    HWND hwnd_ = nullptr;

    WindowCaptureProps props_;
    WgcCapture wgc_;

    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* srv_ = nullptr;
    int w_ = 0, h_ = 0;
    std::chrono::steady_clock::time_point last_gdi_{};
    bool using_wgc_ = false;
    std::string status_ = "init";
};

} // namespace z2z
