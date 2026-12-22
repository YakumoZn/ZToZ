#pragma once
// Z2z v0.4.0 —— 原生 RTMP 推流后端（纯后端，UI 接线留待下一轮）。
// 与 Recorder / VcamOutput 完全解耦并行：独立双缓冲 Staging + 有界异步发送队列 + FFmpeg 管道。
#include <Windows.h>
#include <d3d11.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <deque>
#include <vector>
#include <string>
#include <chrono>
#include "settings.h"
#include "scene.h"

namespace z2z {

enum class StreamState { Idle, Connecting, Live, Error };

// 一帧 CPU 像素（RGBA）
struct StreamFrame {
    std::vector<uint8_t> data;
    UINT w = 0, h = 0;
};

class Streamer {
public:
    ~Streamer() { shutdown(); }

    bool init(ID3D11Device* dev);
    void shutdown();

    bool start(const AppSettings& settings, const Scene* scene);
    void stop();

    bool streaming() const { StreamState s = state_.load(); return s == StreamState::Live || s == StreamState::Connecting; }
    StreamState state() const { return state_.load(); }
    double elapsed_seconds() const;
    uint64_t dropped_frames() const { return dropped_frames_.load(); }
    const std::string& last_error() const { return last_error_; }

    // 每帧：双缓冲 Staging 异步读回 + 定频节拍 + 有界队列投递（绝不阻塞主线程）
    void capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex, int w, int h, int fps);
    // 音频 PCM（交错立体声 float32，48kHz），有界队列
    void push_audio_pcm(const float* samples, size_t frames);

private:
    void writer_loop();
    void audio_writer_loop();
    void monitor_loop();

    bool try_push_frame(StreamFrame&& f);
    bool try_pop_frame(StreamFrame& f);
    bool try_push_audio(std::vector<float>&& a);
    bool try_pop_audio(std::vector<float>& a);

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* staging_[2] = { nullptr, nullptr };
    int cur_ = 0;
    bool first_frame_ = true;
    UINT sw_ = 0, sh_ = 0;
    int fps_ = 30;

    // 视频/音频有界队列（防网络背压冻死主界面）
    std::mutex vq_mtx_;
    std::deque<StreamFrame> video_q_;
    static const size_t kVideoQCap = 4;
    std::mutex aq_mtx_;
    std::deque<std::vector<float>> audio_q_;
    static const size_t kAudioQCap = 32;

    // FFmpeg 进程与管道
    HANDLE proc_ = nullptr;
    HANDLE video_write_ = INVALID_HANDLE_VALUE;
    HANDLE audio_pipe_ = INVALID_HANDLE_VALUE;
    HANDLE err_read_ = INVALID_HANDLE_VALUE;
    std::wstring audio_pipe_name_;
    std::string rtmp_key_;   // 仅用于 stderr 脱敏，绝不打印明文

    std::thread video_thread_;
    std::thread audio_thread_;
    std::thread monitor_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> audio_enabled_{false};
    std::atomic<StreamState> state_{StreamState::Idle};
    std::atomic<uint64_t> dropped_frames_{0};
    std::atomic<uint64_t> frames_written_{0};
    std::string last_error_;

    std::chrono::steady_clock::time_point start_time_{};
    std::chrono::steady_clock::time_point next_capture_{};
};

} // namespace z2z
