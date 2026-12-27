#pragma once
// Z2z v0.4.3 —— 内存循环回放缓冲（Replay Buffer）：复用 MF fMP4 硬件编码，内存环形分片队列。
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
#include <cstdint>
#include "settings.h"

namespace z2z {

// 内存字节流：承接 MFCreateFMPEG4MediaSink 输出（可写、顺序流），异步 Write 在 BeginWrite 内同步完成。
class MemFmp4ByteStream : public IMFByteStream {
public:
    MemFmp4ByteStream() = default;

    std::vector<uint8_t> take_data() {
        std::lock_guard<std::mutex> lk(mtx_);
        std::vector<uint8_t> out = std::move(data_);
        data_.clear();
        return out;
    }
    size_t size() const { std::lock_guard<std::mutex> lk(mtx_); return data_.size(); }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IMFByteStream
    STDMETHODIMP GetCapabilities(DWORD*) override;
    STDMETHODIMP GetLength(QWORD*) override;
    STDMETHODIMP SetLength(QWORD) override;
    STDMETHODIMP GetCurrentPosition(QWORD*) override;
    STDMETHODIMP SetCurrentPosition(QWORD) override;
    STDMETHODIMP IsEndOfStream(BOOL*) override;
    STDMETHODIMP Read(BYTE*, ULONG, ULONG*) override;
    STDMETHODIMP BeginRead(BYTE*, ULONG, IMFAsyncCallback*, IUnknown*) override;
    STDMETHODIMP EndRead(IMFAsyncResult*, ULONG*) override;
    STDMETHODIMP Write(const BYTE*, ULONG, ULONG*) override;
    STDMETHODIMP BeginWrite(const BYTE*, ULONG, IMFAsyncCallback*, IUnknown*) override;
    STDMETHODIMP EndWrite(IMFAsyncResult*, ULONG*) override;
    STDMETHODIMP Seek(MFBYTESTREAM_SEEK_ORIGIN, LONGLONG, DWORD, QWORD*) override;
    STDMETHODIMP Flush() override;
    STDMETHODIMP Close() override;

private:
    std::atomic<ULONG> ref_{1};
    mutable std::mutex mtx_;
    std::vector<uint8_t> data_;
    QWORD total_written_ = 0;   // 单调流位置（take_data 不清零，供 GetCurrentPosition/GetLength）
    bool closed_ = false;
};

// 回放缓冲：内存 fMP4 分片 + 非阻塞异步保存
class ReplayBuffer {
public:
    struct Fragment { std::vector<uint8_t> data; double time = 0; uint64_t stream_off = 0; };

    ~ReplayBuffer() { shutdown(); }
    bool init(ID3D11Device* dev);
    void shutdown();
    bool start(const AppSettings& settings);
    void stop();
    bool running() const { return running_.load(); }
    void capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex);
    void push_audio(const float* samples, size_t frames);
    void save_replay();   // 非阻塞异步保存
    bool saving() const { return saving_.load(); }
    bool take_saved_notice() { return saved_notice_.exchange(false); }   // UI 消费「已保存」通知

private:
    void writer_loop();
    void consume_stream();   // 解析 MemFmp4ByteStream → init + fragments（跨调用持久状态机）
    bool build_sink(UINT w, UINT h, int fps, int video_kbps, int audio_kbps, bool audio_on, bool hw, bool* hw_used);
    void release_writer();
    static void rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12);

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* staging_ = nullptr;
    UINT width_ = 0, height_ = 0;
    int fps_ = 60;
    int video_bitrate_ = 8000;
    int audio_bitrate_ = 192;
    bool audio_on_ = true;
    int replay_seconds_ = 30;

    // MF
    MemFmp4ByteStream* bs_ = nullptr;
    IMFMediaSink* sink_ = nullptr;
    IMFSinkWriter* writer_ = nullptr;
    DWORD video_stream_ = 0, audio_stream_ = 1;
    LONGLONG audio_samples_written_ = 0;
    LONGLONG video_t0_ = -1;   // 首帧时间戳基准（0 起算）
    std::chrono::steady_clock::time_point start_time_{};

    // 分片环形队列
    std::mutex mtx_;
    std::vector<uint8_t> init_segment_;
    std::deque<Fragment> ring_;
    size_t ring_bytes_ = 0;                     // ring_ 实时总字节数（免每次求和）
    static const size_t kMaxRingBytes = 512 * 1024 * 1024;   // 512 MB 硬上限
    // 跨调用解析状态（杜绝半截 box / 先到 ftyp+moov 丢弃 / moof+mdat 配对丢失）
    std::vector<uint8_t> parse_buf_;
    std::vector<uint8_t> pending_moof_;
    uint64_t pending_moof_off_ = 0;   // pending_moof_ 的原流偏移
    uint64_t stream_bytes_ = 0;   // 已追加到 parse_buf_ 的累计字节（计算分片原流偏移）

    // 帧/音频队列
    std::mutex fq_mtx_;
    std::deque<std::vector<uint8_t>> frame_q_;   // RGBA
    std::deque<std::vector<int16_t>> audio_q_;
    static const size_t kFrameQCap = 8;
    static const size_t kAudioQCap = 64;
    std::chrono::steady_clock::time_point next_capture_{};   // 帧率节拍

    std::thread thread_;
    std::thread save_thread_;    // 保存线程（join 管理，禁止 detach）
    std::atomic<bool> running_{false};
    std::atomic<bool> saving_{false};
    std::atomic<bool> saved_notice_{false};
    std::atomic<bool> mf_started_{false};
    std::string last_error_;
    std::wstring last_saved_path_;
    std::wstring recordings_dir_;
};

} // namespace z2z
