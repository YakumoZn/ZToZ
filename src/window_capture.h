#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <chrono>
#include <vector>
#include <string>
#include "scene.h"

namespace z2z {

struct WindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
};

// 枚举当前可见的顶层窗口（过滤空标题/不可见/最小化/工具窗口/排除窗口）
std::vector<WindowInfo> enum_visible_windows(HWND exclude_hwnd);

// 单窗口采集源：PrintWindow(PW_RENDERFULLCONTENT) 后台采集，输出 BGRA 不透明纹理。
// 最小化/关闭时保持上一帧；窗口尺寸变化自动重建纹理。
class WindowCaptureSource final : public Z2ZSource {
public:
    ~WindowCaptureSource() override { shutdown(); }
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd);
    void shutdown();
    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override;
    void end_read() override {}
private:
    bool capture_into_texture();
    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    HWND hwnd_ = nullptr;
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* srv_ = nullptr;
    std::chrono::steady_clock::time_point last_capture_{};
};

} // namespace z2z
