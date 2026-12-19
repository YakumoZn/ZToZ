#pragma once
// Z2z 原生「媒体源」：IMFSourceReader 后台线程解码 + 预缓冲生产-消费 + 高精度时钟。
#include <Windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <vector>
#include <string>
#include <chrono>
#include "scene.h"

namespace z2z {

// 解码出的视频帧（CPU，B8G8R8A8 布局，Alpha=0xFF）
struct VideoFrame {
    std::vector<uint32_t> pixels;
    int w = 0, h = 0;
    double pts_sec = 0.0;
};

// 媒体源：后台线程持续解码入队，主线程按时钟消费 + 复用 DYNAMIC 纹理。
struct MediaSource final : Z2ZSource {
    ~MediaSource() override { shutdown(); }

    bool init(ID3D11Device* dev, const MediaProps& props);
    void shutdown();
    void set_active(bool active);
    void apply_props(const MediaProps& p);
    void toggle_play();
    void restart();
    void seek(double seconds);
    void present(ID3D11DeviceContext* ctx);
    void read_audio(float* dst, size_t frames);
    void get_level(float& l, float& r) const { l = level_l_.load(); r = level_r_.load(); }
    uint64_t decoded_frames() const { return decoded_frames_.load(); }
    int read_failures() const { return read_failures_.load(); }

    double position() const { return position_.load(); }
    double duration() const { return duration_.load(); }
    bool playing() const { return playing_.load(); }
    bool ended() const { return ended_.load(); }
    bool have_video() const { return have_video_; }
    bool have_audio() const { return have_audio_; }
    float volume() const { return props_.volume; }
    bool muted() const { return props_.muted; }

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        std::lock_guard<std::mutex> lk(tex_mtx_);
        if (!texture_ || (ended_.load() && !loop_.load() && clear_on_end_.load())) return E_FAIL;
        srv = texture_;
        return S_OK;
    }
    void end_read() override {}

private:
    void thread_loop();
    bool open_reader(const std::string& file);
    void release_reader();
    void release_texture();
    void decode_video(IMFSample* sample, double pts_sec);
    void process_audio(IMFSample* sample);
    void clear_queues();
    void upload(const VideoFrame& f, ID3D11DeviceContext* ctx);
    size_t ring_frames_locked() const { return ring_count_ / 2; }

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* tex_ = nullptr;      // D3D11_USAGE_DYNAMIC
    ID3D11ShaderResourceView* texture_ = nullptr;
    std::mutex tex_mtx_;
    int tex_w_ = 0, tex_h_ = 0;

    // 视频帧有界队列
    std::mutex vq_mtx_;
    std::deque<VideoFrame> video_q_;
    static const size_t kVideoQueueCap = 32;      // 硬上限（安全阀，正常不触发）
    static const size_t kPrebufferFrames = 6;     // 预缓冲阈值

    IMFSourceReader* reader_ = nullptr;
    DWORD video_stream_ = 0xFFFFFFFF;
    DWORD audio_stream_ = 0xFFFFFFFF;
    int video_w_ = 0, video_h_ = 0;
    bool have_video_ = false, have_audio_ = false;
    int video_stride_negative_ = 0;
    double video_frame_dt_ = 1.0 / 30.0;

    UINT audio_rate_ = 48000;
    UINT audio_channels_ = 2;
    bool audio_is_float_ = true;

    std::atomic<bool> active_{false};
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::atomic<bool> playing_{true};
    std::atomic<bool> ended_{false};
    std::atomic<bool> seek_requested_{false};
    std::atomic<bool> reopen_requested_{false};
    std::atomic<double> seek_target_{0.0};
    std::atomic<double> position_{0.0};
    std::atomic<double> duration_{0.0};
    std::atomic<float> speed_{1.0f};
    std::atomic<bool> loop_{true};
    std::atomic<bool> hardware_decode_{false};
    std::atomic<bool> clear_on_end_{true};
    std::atomic<bool> close_when_inactive_{true};
    std::atomic<uint64_t> generation_{0};

    std::mutex ring_mtx_;
    std::vector<float> ring_;
    size_t ring_head_ = 0, ring_count_ = 0;
    static const size_t kRingFloats = 48000 * 2 * 4;  // 4 秒

    std::atomic<float> level_l_{0.0f}, level_r_{0.0f};
    std::atomic<uint64_t> decoded_frames_{0};
    std::atomic<int> read_failures_{0};

    std::mutex cv_mtx_;
    std::condition_variable cv_;

    MediaProps props_;   // 主线程访问
    std::string loaded_file_;

    // 主线程时钟消费
    std::chrono::steady_clock::time_point last_present_{};
    double play_time_sec_ = 0.0;
    bool clock_started_ = false;
};

// 同步探测媒体文件视频原始尺寸（用于新建图层按原始尺寸初始化）
bool probe_media_video_size(const std::string& file_path, int& out_w, int& out_h);

} // namespace z2z
