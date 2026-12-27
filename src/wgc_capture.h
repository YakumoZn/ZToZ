#pragma once
// 共享 WGC GPU 采集内核（纯 WinRT COM ABI，零第三方依赖）。
// 免 DispatcherQueue：FreeThreaded 帧池 + 渲染线程轮询 TryGetNextFrame 取最新帧。
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <winstring.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <dwmapi.h>

namespace z2z {

// 采集目标：窗口(HWND) 或 显示器(HMONITOR)。
class WgcCapture {
public:
    ~WgcCapture() { shutdown(); }

    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd);
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HMONITOR monitor);
    void shutdown();

    // 采集最新帧到输出纹理（BGRA），返回 SRV 与尺寸；失败可重试。
    HRESULT acquire_frame(ID3D11ShaderResourceView*& srv, int& out_w, int& out_h);
    bool active() const { return item_ != nullptr; }
    bool is_failed() const { return consecutive_errors_ >= 5; }

    bool is_hwnd() const { return hwnd_ != nullptr; }
    HWND hwnd() const { return hwnd_; }
    HMONITOR monitor() const { return monitor_; }

    // 选项（client_area 裁剪用 GPU CopySubresourceRegion 完成，不落 CPU）
    bool client_area = true;
    bool capture_cursor = true;
    bool hide_border = true;

    // 运行时热切换光标/黄框（会话已启动时直接生效）
    void apply_session_options();

private:
    bool create_engine();
    void release_engine();
    bool ensure_output(UINT w, UINT h);

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    bool own_ctx_ = false;          // ctx_ 为内部 GetImmediateContext 所得（shutdown 需配对 Release）
    HWND hwnd_ = nullptr;
    HMONITOR monitor_ = nullptr;
    bool ro_initialized_ = false;   // RoInitialize 成功（需 RoUninitialize）

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice> winrt_dev_;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem> item_;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> pool_;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> session_;

    ID3D11Texture2D* out_tex_ = nullptr;
    ID3D11ShaderResourceView* out_srv_ = nullptr;
    UINT out_w_ = 0, out_h_ = 0;
    UINT src_w_ = 0, src_h_ = 0;    // 最近一次帧内容尺寸
    int consecutive_errors_ = 0;    // TryGetNextFrame 连续失败 / Recreate 失败计数
};

} // namespace z2z
