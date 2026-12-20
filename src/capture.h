#pragma once
// DXGI Desktop Duplication 屏幕采集 + KeyedMutex 跨设备共享。
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <thread>
#include <cstdio>
#include "scene.h"
#include "gpu_sync.h"

namespace z2z {

// 采集器：生产者设备 A 复制桌面帧到共享纹理（三缓冲 + KeyedMutex），
// 消费者设备 B 通过 begin_read/end_read 跨设备读取。
class DxgiDesktopCapture {
public:
    ~DxgiDesktopCapture() { shutdown(); }

    // consumerDevice = 合成设备 B；采集设备 A 在找到显示器输出适配器后惰性创建
    bool init(ID3D11Device* consumerDevice);
    // 指定显示器：仅采集该 HMONITOR 对应的 DXGI Output（游戏全屏兜底用）
    bool init(ID3D11Device* consumerDevice, HMONITOR monitor);
    void shutdown();   // 安全停止 + join（幂等）

    SyncResult begin_read(SharedFrameSlot*& out) { return swap_.begin_read(out); }
    void end_read(SharedFrameSlot* slot) { swap_.end_read(slot); }
    bool active() const { return active_.load(); }
    HRESULT last_acquire_hr() const { return swap_.last_acquire_hr(); }
    UINT width() const { return width_; }
    UINT height() const { return height_; }

private:
    void capture_loop();
    bool create_duplication();
    void release_duplication();
    bool ensure_shared_textures(UINT w, UINT h, DXGI_FORMAT format);
    void release_shared_textures();
    void release_capture_device();
    void copy_to_shared(ID3D11Texture2D* desktopTex);

    ID3D11Device* consumer_dev_ = nullptr;   // 设备 B
    ID3D11Device* devA_ = nullptr;           // 设备 A（采集，在输出适配器上创建）
    ID3D11DeviceContext* ctxA_ = nullptr;
    IDXGIOutputDuplication* dup_ = nullptr;
    HMONITOR monitor_ = nullptr;             // 目标显示器（空 = 任意首个输出）

    SharedTextureSwapChain swap_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> active_{false};
    UINT width_ = 0, height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool logged_frame_info_ = false;   // 是否已打印过一次桌面帧格式
    bool first_published_ = false;     // 是否已发布过第一帧
};

// 可被 Layer 引用的采集源（Z2ZSource 多态）
class DxgiCaptureSource final : public Z2ZSource {
public:
    bool init(ID3D11Device* consumerDevice) { return capture_.init(consumerDevice); }
    void shutdown() { capture_.shutdown(); }

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        SharedFrameSlot* slot = nullptr;
        if (capture_.begin_read(slot) != SyncResult::Ok) {
            current_ = nullptr;
            if (!logged_fail_) {
                std::printf("[capture] begin_read timeout hr=0x%08X (waiting first frame)\n",
                            (unsigned)capture_.last_acquire_hr());
                logged_fail_ = true;
            }
            return E_FAIL;
        }
        srv = slot->srvB;
        current_ = slot;
        if (!logged_ok_) {
            width = (int)capture_.width(); height = (int)capture_.height();   // 同步真实桌面尺寸
            std::printf("[capture] first frame read OK\n"); logged_ok_ = true;
        }
        return S_OK;
    }
    void end_read() override {
        if (current_) { capture_.end_read(current_); current_ = nullptr; }
    }

private:
    DxgiDesktopCapture capture_;
    SharedFrameSlot* current_ = nullptr;
    bool logged_ok_ = false;
    bool logged_fail_ = false;
};

} // namespace z2z
