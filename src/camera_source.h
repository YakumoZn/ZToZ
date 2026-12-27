#pragma once
// Z2z v0.4.2 —— 实体摄像头源：IMFSourceReader 后台采集线程 + RGB32 视频处理 + 双缓冲 CPU 帧 + 渲染线程上传。
#include <Windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include "scene.h"

namespace z2z {

struct CameraDevice {
    std::string friendly_name;
    std::string symbolic_link;
};
struct CameraMode {
    int width = 0, height = 0, fps = 0;
};
enum class CameraStatus { Idle, Connecting, Running, InUse, Disconnected, NoDevice };

struct CameraSource final : Z2ZSource {
    ~CameraSource() override { shutdown(); }

    bool init(ID3D11Device* dev, const CameraProps& props);
    void shutdown();
    void apply_props(const CameraProps& p);
    void reopen();
    CameraStatus status() const { return status_.load(); }

    // 渲染线程调用：dirty 帧上传到 DYNAMIC 纹理后返回 SRV（无需 compositor 改动的 present）
    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override;
    void end_read() override {}

    // 静态枚举（UI 用，不持设备）
    static std::vector<CameraDevice> enumerate_devices();
    static std::vector<CameraMode> enumerate_modes(const std::string& symbolic_link);

private:
    void thread_loop();
    void release_device();
    bool open_device(const std::string& symbolic_link, int w, int h, int fps);

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* texture_ = nullptr;
    std::mutex tex_mtx_;
    int tex_w_ = 0, tex_h_ = 0;

    IMFSourceReader* reader_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<CameraStatus> status_{CameraStatus::Idle};
    std::atomic<bool> reopen_requested_{false};
    std::thread thread_;

    // 最新一帧（采集线程写，渲染线程读）
    std::mutex frame_mtx_;
    std::vector<uint32_t> latest_;
    int latest_w_ = 0, latest_h_ = 0;
    std::atomic<bool> dirty_{false};

    int device_index_ = 0;   // 设备枚举索引：原 symbolic_link 失效时按索引回退重连
    CameraProps props_;
};

} // namespace z2z
