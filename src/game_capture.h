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
    DWORD target_pid() const { DWORD pid = 0; if (target_) GetWindowThreadProcessId(target_, &pid); return pid; }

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
    std::shared_ptr<DxgiDesktopCapture> dxgi_shared_;   // 共享池句柄（绝不直接 shutdown）
    SharedFrameSlot* dxgi_slot_ = nullptr;

    HWND target_ = nullptr;
    HMONITOR target_monitor_ = nullptr;
    std::string current_exe_;
    bool using_dxgi_ = false;

    std::chrono::steady_clock::time_point last_frame_{};
    std::chrono::steady_clock::time_point last_poll_{};
    std::chrono::steady_clock::time_point dxgi_start_{};
    std::chrono::steady_clock::time_point last_retry_{};
    std::chrono::steady_clock::time_point dxgi_cooldown_until_{};
    bool hotkey_prev_ = false;
    bool was_iconic_ = false;
    bool logged_fs_mismatch_ = false;
    // DXGI 目标状态迟滞：原始判定需连续稳定 300ms 才提交，避免前后台切换时每帧重建 WGC/DXGI。
    bool want_dxgi_candidate_ = false;
    bool want_dxgi_stable_ = false;
    std::chrono::steady_clock::time_point want_dxgi_since_{};
    HMONITOR dxgi_monitor_ = nullptr;   // 当前 DXGI 兜底绑定的显示器（跨屏移动检测）
    std::string status_ = "waiting";
};

} // namespace z2z
