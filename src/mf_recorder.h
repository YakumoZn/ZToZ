#pragma once
// Z2z v0.4.1 —— 零外部依赖的 Windows Media Foundation 原生录屏后端。
// 分片 MP4（fMP4）防崩丢档，硬件 H.264 优先、软件兜底；与 FFmpeg Recorder 并存。
#include <Windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <deque>
#include <vector>
#include <string>
#include <chrono>
#include "settings.h"

namespace z2z {

class MfRecorder {
public:
    ~MfRecorder() { shutdown(); }

    bool init(ID3D11Device* dev);
    void shutdown();

    bool start(const wchar_t* path, const AppSettings& eff);
    void stop();
    void pause();
    void resume();
    void toggle_pause();
    bool paused() const { return paused_; }

    void capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex);
    void push_audio(const float* mix, const float* desktop, const float* mic, size_t frames);   // 多音轨（单轨时 desktop/mic 可空）

    bool recording() const { return started_; }
    uint64_t frame_count() const { return frames_written_.load(); }
    float elapsed_seconds() const;
    const std::wstring& current_path() const { return current_path_; }
    const std::string& last_error() const { return last_error_; }

private:
    struct MfFrame {
        std::vector<uint8_t> data;   // RGBA 连续内存
        UINT w = 0, h = 0;
        LONGLONG pts_100ns = 0;
    };
    struct MfAudioChunk {
        std::vector<int16_t> samples16;   // 音轨 1：主混音（s16 交错立体声）
        std::vector<int16_t> desktop16;   // 音轨 2：桌面总线（多轨）
        std::vector<int16_t> mic16;       // 音轨 3：麦克风总线（多轨）
    };

    bool build_sink_writer(const wchar_t* path, bool hw, bool* hw_used);
    void release_writer();
    LONGLONG elapsed_100ns() const;

    void writer_loop();
    void write_video(MfFrame& f);
    void write_audio(MfAudioChunk& a);

    bool try_push_video(MfFrame&& f);
    bool try_pop_video(MfFrame& f);
    bool try_push_audio(MfAudioChunk&& a);
    bool try_pop_audio(MfAudioChunk& a);

    static void rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12);

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* staging_[2] = { nullptr, nullptr };
    LONGLONG staging_pts_[2] = {0, 0};
    LONGLONG last_video_pts_ = -1;
    int cur_ = 0;
    bool first_frame_ = true;
    UINT width_ = 0, height_ = 0;
    int fps_ = 60;
    int video_bitrate_ = 6000;
    int audio_bitrate_ = 192;
    bool audio_on_ = true;

    bool started_ = false;
    bool paused_ = false;
    std::chrono::steady_clock::time_point start_time_{};
    std::chrono::steady_clock::time_point next_capture_{};
    std::chrono::steady_clock::time_point pause_start_{};
    LONGLONG paused_duration_100ns_ = 0;

    // 有界队列（防编码抖动拖垮预览）
    std::mutex vq_mtx_;
    std::deque<MfFrame> video_q_;
    static const size_t kVideoQCap = 8;
    std::mutex aq_mtx_;
    std::deque<MfAudioChunk> audio_q_;
    static const size_t kAudioQCap = 128;

    // MF 对象（start/stop 主线程创建，writer 线程独占使用）
    IMFByteStream* byte_stream_ = nullptr;
    IMFMediaSink* media_sink_ = nullptr;
    IMFSinkWriter* writer_ = nullptr;
    bool sink_is_fmp4_ = false;   // true = 分片 sink（流固定 0/1）；false = 常规 URL sink
    DWORD video_stream_ = 0;      // 视频流下标（fMP4 固定 0）
    DWORD audio_stream_ = 1;      // 音频流下标（fMP4 固定 1）
    DWORD desktop_stream_ = 0;    // 音轨 2（多轨，0=未启用）
    DWORD mic_stream_ = 0;        // 音轨 3（多轨，0=未启用）
    bool multitrack_ = false;

    std::thread writer_thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> frames_written_{0};
    std::string last_error_;
    std::wstring current_path_;
    LONGLONG audio_samples_written_ = 0;   // 已写入音频采样数（写线程独占，用于连续时间戳）

    bool mf_started_ = false;   // 本类是否持有 MFStartup 引用计数
};

} // namespace z2z
