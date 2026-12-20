#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <chrono>
#include <string>
#include "scene.h"
#include "wgc_capture.h"
#include "capture.h"

namespace z2z {

// 游戏采集源：复用 WgcCapture 内核，三模式 + 独占全屏 DXGI Desktop Duplication 兜底。
class GameCaptureSource final : public Z2ZSource {
public:
    ~GameCaptureSource() override { shutdown(); }
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx);
    void shutdown();
    void apply_props(const GameCaptureProps& p);
    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override;
    void end_read() override;
    std::string status() const { return status_; }     // "WGC" / "DXGI 兜底" / "等待全屏游戏..."

private:
    HWND pick_target();
    bool good_window(HWND h) const;
    void attach(HWND h);
    void detach();
    void start_dxgi_fallback(HMONITOR monitor);
    void stop_dxgi_fallback();

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    GameCaptureProps props_;

    WgcCapture wgc_;
    DxgiDesktopCapture dxgi_;
    SharedFrameSlot* dxgi_slot_ = nullptr;

    HWND target_ = nullptr;
    HMONITOR target_monitor_ = nullptr;
    std::string current_exe_;
    bool using_dxgi_ = false;

    std::chrono::steady_clock::time_point last_frame_{};
    std::chrono::steady_clock::time_point last_poll_{};
    bool hotkey_prev_ = false;
    std::string status_ = "waiting";
};

} // namespace z2z
