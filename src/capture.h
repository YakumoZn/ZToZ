#pragma once
// DXGI Desktop Duplication 屏幕采集 + KeyedMutex 跨设备共享。
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <thread>
#include <memory>
#include <cstdio>
#include "scene.h"
#include "gpu_sync.h"

namespace z2z {

class DxgiDesktopCapture;   // 前置声明

// 按 HMONITOR 归一化主键共享同一进程的 DXGI Desktop Duplication 实例（引用计数）。
// monitor == nullptr 时归一化为主显示器，杜绝 nullptr 与主屏 HMONITOR 建两个 DuplicateOutput。
std::shared_ptr<DxgiDesktopCapture> acquire_shared_dxgi_capture(ID3D11Device* consumer_dev, HMONITOR monitor);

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
    bool is_hdr() const { return hdr_.load(); }
    HRESULT last_acquire_hr() const { return swap_.last_acquire_hr(); }
    HRESULT last_error() const { return last_error_.load(); }
    UINT width() const { return width_; }
    UINT height() const { return height_; }

private:
    void capture_loop();
    bool create_duplication();
    void release_duplication();
    bool ensure_shared_textures(UINT w, UINT h, DXGI_FORMAT format);
    void release_shared_textures();
    void release_capture_device();
    void log_error_once(HRESULT hr, const char* msg);
    // 光标合成
    bool ensure_cursor_rs(UINT w, UINT h);
    void release_cursor_rs();
    void update_cursor_shape(IDXGIOutputDuplication* dup, const DXGI_OUTDUPL_FRAME_INFO& fi);
    void composite_cursor(ID3D11Texture2D* desktopTex);

    ID3D11Device* consumer_dev_ = nullptr;   // 设备 B
    ID3D11Device* devA_ = nullptr;           // 设备 A（采集，在输出适配器上创建）
    ID3D11DeviceContext* ctxA_ = nullptr;
    IDXGIOutputDuplication* dup_ = nullptr;
    HMONITOR monitor_ = nullptr;             // 目标显示器（空 = 任意首个输出）

    // 干净桌面（无光标）+ 光标纹理
    ID3D11Texture2D* clean_tex_ = nullptr;
    ID3D11ShaderResourceView* clean_srv_ = nullptr;
    ID3D11RenderTargetView* clean_rtv_ = nullptr;
    ID3D11Texture2D* cursor_tex_ = nullptr;
    ID3D11ShaderResourceView* cursor_srv_ = nullptr;
    ID3D11Buffer* cursor_cb_ = nullptr;
    ID3D11VertexShader* cursor_vs_ = nullptr;
    ID3D11PixelShader* cursor_ps_ = nullptr;
    ID3D11SamplerState* cursor_samp_ = nullptr;
    ID3D11BlendState* cursor_blend_ = nullptr;
    ID3D11RasterizerState* cursor_rs_ = nullptr;   // CULL_NONE，防全屏三角形被剔除
    int cursor_type_ = 0, cursor_w_ = 0, cursor_h_ = 0, cursor_hot_x_ = 0, cursor_hot_y_ = 0;
    bool cursor_visible_ = false, cursor_shape_dirty_ = false;
    int cursor_pos_x_ = 0, cursor_pos_y_ = 0;
    std::vector<uint8_t> cursor_rgba_;       // 上传到 DYNAMIC 光标纹理的 RGBA
    UINT cursor_pitch_ = 0;
    bool capture_cursor_ = true;

    SharedTextureSwapChain swap_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> active_{false};
    std::atomic<bool> hdr_{false};            // 当前输出为 HDR10（IDXGIOutput6 ColorSpace）
    std::atomic<HRESULT> last_error_{S_OK};   // 最近一次 DuplicateOutput / AcquireNextFrame 失败码
    HRESULT last_logged_error_ = S_OK;        // 仅采集线程访问，错误日志去重
    UINT width_ = 0, height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool logged_frame_info_ = false;   // 是否已打印过一次桌面帧格式
    bool first_published_ = false;     // 是否已发布过第一帧
    bool device_reset_pending_ = false; // 采集设备丢失后等待读端退出再释放共享纹理
};

// 可被 Layer 引用的采集源（Z2ZSource 多态）
class DxgiCaptureSource final : public Z2ZSource {
public:
    bool init(ID3D11Device* consumerDevice) {
        capture_ = acquire_shared_dxgi_capture(consumerDevice, nullptr);
        return (bool)capture_;
    }
    void shutdown() { capture_.reset(); }
    bool is_hdr() const { return capture_ && capture_->is_hdr(); }

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        SharedFrameSlot* slot = nullptr;
        if (!capture_ || !capture_->active() || capture_->begin_read(slot) != SyncResult::Ok) {
            current_ = nullptr;
            if (!logged_fail_) {
                std::printf("[capture] begin_read timeout hr=0x%08X (waiting first frame)\n",
                            (unsigned)(capture_ ? capture_->last_acquire_hr() : E_FAIL));
                logged_fail_ = true;
            }
            return E_FAIL;
        }
        srv = slot->srvB;
        current_ = slot;
        if (!logged_ok_) {
            width = (int)capture_->width(); height = (int)capture_->height();
            std::printf("[capture] first frame read OK\n"); logged_ok_ = true;
        }
        return S_OK;
    }
    void end_read() override {
        if (current_) { capture_->end_read(current_); current_ = nullptr; }
    }

private:
    std::shared_ptr<DxgiDesktopCapture> capture_;
    SharedFrameSlot* current_ = nullptr;
    bool logged_ok_ = false;
    bool logged_fail_ = false;
};

} // namespace z2z
