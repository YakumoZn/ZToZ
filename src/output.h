#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <deque>
#include <vector>
#include <string>
#include <chrono>
#include <cstdio>
#include "settings.h"

namespace z2z {

// 一帧 CPU 像素（RGBA，连续内存）
struct OutputFrame {
    std::vector<uint8_t> data;
    UINT width = 0, height = 0;
};

// 有界队列：满则丢（try_push 返回 false），绝不阻塞
class FrameQueue {
public:
    explicit FrameQueue(size_t cap) : cap_(cap) {}
    bool try_push(OutputFrame&& f) {
        std::lock_guard<std::mutex> lk(m_);
        if (q_.size() >= cap_) return false;
        q_.push_back(std::move(f));
        return true;
    }
    bool try_pop(OutputFrame& out) {
        std::lock_guard<std::mutex> lk(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop_front();
        return true;
    }
    void clear() { std::lock_guard<std::mutex> lk(m_); q_.clear(); }
private:
    mutable std::mutex m_;
    std::deque<OutputFrame> q_;
    size_t cap_;
};

class IOutput {
public:
    virtual ~IOutput() = default;
    virtual bool start(const wchar_t* path, UINT width, UINT height, int fps,
                       const AppSettings& settings) = 0;
    virtual void stop() = 0;
    virtual bool push_frame(OutputFrame&& frame) = 0;   // 返回是否成功入队
    virtual bool recording() const = 0;
    virtual uint64_t frame_count() const = 0;
};

// FFmpeg 管道输出：CreateProcessW + CreatePipe 直接启动 ffmpeg.exe（不经 cmd.exe）。
// 视频走 stdin 管道、音频走命名管道，双写线程并发；句柄严格归各自写线程独占。
class FfmpegPipeOutput final : public IOutput {
public:
    ~FfmpegPipeOutput() override { stop(); }
    bool start(const wchar_t* path, UINT width, UINT height, int fps,
               const AppSettings& settings) override;
    void stop() override;
    bool push_frame(OutputFrame&& frame) override;
    void push_audio(const float* samples, size_t frames);
    void set_paused(bool p);
    bool recording() const override { return running_.load(); }
    uint64_t frame_count() const override { return (uint64_t)frames_written_.load(); }
    const std::string& last_error() const { return last_error_; }
private:
    void writer_loop();
    void audio_writer_loop();
    void write_video_frame(const OutputFrame& f);   // 写一帧并递增计数

    std::string last_error_;                            // 最近一次启动失败原因
    HANDLE video_pipe_write_ = INVALID_HANDLE_VALUE;  // 视频写线程独占
    HANDLE proc_ = nullptr;                            // FFmpeg 进程（主线程独占）
    std::thread video_thread_;
    std::atomic<bool> running_{false};
    std::atomic<int64_t> frames_written_{0};          // 已写视频帧数（CFR 基准）
    FrameQueue queue_{16};

    // CFR 补帧/抽帧状态（仅 video 线程读写，start 前由主线程初始化）
    std::chrono::steady_clock::time_point rec_start_tp_{};   // t=0 统一时间基准
    int target_fps_ = 60;
    OutputFrame last_frame_;                                 // 最近一帧 CPU 缓冲（补帧用）
    std::atomic<bool> paused_{false};                        // 暂停冻结
    std::chrono::steady_clock::time_point pause_start_tp_{}; // 仅主线程写
    std::atomic<double> paused_duration_{0.0};               // 累计暂停秒数

    HANDLE audio_pipe_ = INVALID_HANDLE_VALUE;         // 音频写线程独占
    std::wstring audio_pipe_name_;
    std::thread audio_thread_;
    std::atomic<bool> audio_enabled_{false};
    std::mutex audio_mtx_;
    std::deque<std::vector<float>> audio_q_;
};

class MfRecorder;

// 录制器：双缓冲 D3D11 Staging 异步读回 + 固定节拍器（帧率来自设置）。
// recording_backend == 0 时走原生 Media Foundation（fMP4），== 1 走 FFmpeg 回退。
class Recorder {
public:
    ~Recorder();
    bool init(ID3D11Device* dev);
    void shutdown();
    bool start(const wchar_t* path, const AppSettings& settings);
    void stop();
    void pause();
    void resume();
    void toggle_pause();
    bool paused() const { return paused_; }
    void capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex);
    void push_audio(const float* mix, const float* desktop, const float* mic, size_t frames);   // 多音轨（单轨时 desktop/mic 可空）
    bool recording() const { return started_; }
    uint64_t frame_count() const;   // 定义在 output.cpp（MfRecorder 完整类型处）
    float elapsed_seconds() const;
    const std::wstring& current_path() const { return current_path_; }
    const std::string& last_error() const { return last_error_; }
private:
    ID3D11Device* dev_ = nullptr;
    UINT width_ = 0, height_ = 0;
    int fps_ = 60;
    std::string last_error_;         // 最近一次启动失败原因
    ID3D11Texture2D* staging_[2] = {nullptr, nullptr};
    int cur_ = 0;
    bool first_frame_ = true;
    bool started_ = false;
    bool paused_ = false;
    FfmpegPipeOutput output_;
    std::chrono::steady_clock::time_point start_time_{};
    std::chrono::steady_clock::time_point next_capture_{};
    std::chrono::steady_clock::time_point pause_start_{};
    double paused_duration_ = 0.0;   // 累计暂停时长（秒）
    bool audio_on_ = false;          // 是否录制音频
    std::chrono::steady_clock::time_point last_audio_tp_{};  // 上次音频投喂时间
    std::wstring current_path_;
    MfRecorder* mf_ = nullptr;          // 原生 MF 后端（recording_backend == 0）
    int backend_ = 0;
};

// 录像目录（来自设置，空则默认 <exe_dir>/recordings）
std::wstring recordings_dir(const AppSettings& s);

// 生成录制路径：<recordings_dir>/<时间戳>.<container>
std::wstring make_recording_path(const AppSettings& s);

// 将离屏净画面 scene_tex 读回并保存为无损 PNG（WIC），返回是否成功
bool save_screenshot_png(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex,
                         UINT w, UINT h, const wchar_t* path);

} // namespace z2z
