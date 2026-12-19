#pragma once
#include "scene.h"
#include "browser_ipc.h"
#include <d3d11.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include <string>

namespace z2z {

// 浏览器源：Sidecar 子进程（browser/z2z_browser.exe 或 Z2Z_BROWSER_HOST 指向的模拟端）。
struct BrowserSource final : Z2ZSource {
    ~BrowserSource() override { shutdown(); }
    bool init(ID3D11Device* dev, const BrowserProps& props);
    void shutdown();
    void set_active(bool a);
    void apply_props(const BrowserProps& p);
    void reload();
    void present(ID3D11DeviceContext* ctx);
    void read_audio(float* dst, size_t frames);
    void get_level(float& l, float& r) const { l = level_l_.load(); r = level_r_.load(); }
    bool available() const { return available_; }
    uint64_t frame_seq() const { return last_frame_seq_; }
    int video_w() const { return width; }
    int video_h() const { return height; }

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        std::lock_guard<std::mutex> lk(tex_mtx_);
        if (!texture_) return E_FAIL;
        srv = texture_;
        return S_OK;
    }
    void end_read() override {}

private:
    void audio_thread();
    void ctrl_write(const std::string& json);
    void send_config();
    bool spawn();
    void kill_child();
    void stop_audio_thread();
    void ensure_shm(int w, int h);
    void release_shm();

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* texture_ = nullptr;
    std::mutex tex_mtx_;
    int tex_w_ = 0, tex_h_ = 0;

    HANDLE proc_ = nullptr;
    HANDLE ctrl_pipe_ = INVALID_HANDLE_VALUE;
    HANDLE audio_pipe_ = INVALID_HANDLE_VALUE;
    std::string ctrl_name_, audio_name_, shm_name_;
    int instance_id_ = 0;
    uint32_t gen_ = 0;

    HANDLE shm_ = nullptr;
    BrowserFrameHeader* header_ = nullptr;
    uint8_t* slots_ = nullptr;
    size_t shm_size_ = 0;
    uint64_t last_frame_seq_ = 0;

    std::atomic<bool> active_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> available_{false};
    std::thread audio_thread_;
    bool audio_started_ = false;

    std::mutex ring_mtx_;
    std::vector<float> ring_;
    size_t ring_head_ = 0, ring_count_ = 0;
    static const size_t kRingFloats = 48000 * 2 * 2;   // 2 秒

    std::atomic<float> level_l_{0.0f}, level_r_{0.0f};
    BrowserProps props_;
};

} // namespace z2z
