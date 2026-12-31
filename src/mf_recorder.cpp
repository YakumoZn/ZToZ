// Z2z v0.4.1 —— Media Foundation 原生录屏后端实现。
// 分片 MP4（MFCreateFMPEG4MediaSink）防崩丢档；硬件 H.264 优先、软件兜底；
// 独立双缓冲 Staging 异步读回 + 有界队列 + 单调 100ns 时间戳（暂停/继续对齐）。
#include "mf_recorder.h"
#include <codecapi.h>
#include <cstring>
#include <cstdio>

namespace z2z {

namespace {

bool create_staging(ID3D11Device* dev, UINT w, UINT h, ID3D11Texture2D** out) {
    if (!dev || !out || w == 0 || h == 0) return false;
    *out = nullptr;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, out)) && *out;
}

} // namespace

bool MfRecorder::init(ID3D11Device* dev) {
    dev_ = dev;
    if (!mf_started_) {
        HRESULT hr = MFStartup(MF_VERSION);
        if (SUCCEEDED(hr)) mf_started_ = true;
        else { last_error_ = "MFStartup failed"; return false; }
    }
    return dev_ != nullptr;
}

void MfRecorder::shutdown() {
    stop();
    for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
    if (mf_started_) { MFShutdown(); mf_started_ = false; }
    dev_ = nullptr;
}

// RGBA (R8G8B8A8) → BT.709 Limited Range NV12（与 vcam_output 同算法，避免改 vcam_output.cpp）
void MfRecorder::rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12) {
    uint8_t* yp = nv12;
    uint8_t* uvp = nv12 + (size_t)w * h;
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* row = rgba + (size_t)y * row_pitch;
        uint8_t* yrow = yp + (size_t)y * w;
        for (UINT x = 0; x < w; ++x) {
            const int r = row[x * 4 + 0], g = row[x * 4 + 1], b = row[x * 4 + 2];
            int Y = (748 * r + 2516 * g + 254 * b + 65536 + 2048) >> 12;
            if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
            yrow[x] = (uint8_t)Y;
        }
    }
    for (UINT by = 0; by < h / 2; ++by) {
        for (UINT bx = 0; bx < w / 2; ++bx) {
            const UINT x0 = bx * 2, y0 = by * 2;
            int sr = 0, sg = 0, sb = 0;
            for (UINT dy = 0; dy < 2; ++dy) {
                const uint8_t* row = rgba + (size_t)(y0 + dy) * row_pitch;
                for (UINT dx = 0; dx < 2; ++dx) {
                    sr += row[(x0 + dx) * 4 + 0];
                    sg += row[(x0 + dx) * 4 + 1];
                    sb += row[(x0 + dx) * 4 + 2];
                }
            }
            const int ar = sr / 4, ag = sg / 4, ab = sb / 4;
            int U = (-412 * ar - 1387 * ag + 1799 * ab + 524288 + 2048) >> 12;
            int V = (1799 * ar - 1634 * ag - 165 * ab + 524288 + 2048) >> 12;
            if (U < 16) U = 16; else if (U > 240) U = 240;
            if (V < 16) V = 16; else if (V > 240) V = 240;
            uint8_t* uv = uvp + (size_t)by * w + bx * 2;
            uv[0] = (uint8_t)U;
            uv[1] = (uint8_t)V;
        }
    }
}

static IMFMediaType* make_video_in(UINT w, UINT h, UINT fps) {
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    return t;
}

static IMFMediaType* make_audio_in() {
    // 输入 s16 PCM（float 已在 push_audio 内钳位转 int16，规避 AAC MFT 对 Float 支持不稳定）
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);   // 2ch × 2 bytes
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);
    return t;
}

static IMFMediaType* make_video_out(UINT w, UINT h, UINT fps, int bitrate_kbps) {
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    t->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)(bitrate_kbps * 1000));
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    t->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, fps * 2);   // 2 秒 GOP
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps, 1);
    t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return t;
}

static IMFMediaType* make_audio_out(int bitrate_kbps) {
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(bitrate_kbps * 125));  // 192k → 24000
    t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);   // 裸 AAC 帧进 MP4
    return t;
}

bool MfRecorder::build_sink_writer(const wchar_t* path, bool hw, bool* hw_used) {
    if (hw_used) *hw_used = hw;
    release_writer();

    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 3);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hw ? TRUE : FALSE);
    attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

    IMFMediaType* video_out = make_video_out(width_, height_, (UINT)fps_, video_bitrate_);
    IMFMediaType* audio_out = audio_on_ ? make_audio_out(audio_bitrate_) : nullptr;

    bool ok = false;
    HRESULT hr = S_OK;

    // 多音轨：fMP4 sink 仅支持 1 视频 + 1 音频，改用常规 SinkWriterFromURL 创建 3 条 AAC 音轨
    if (multitrack_ && audio_on_) {
        IMFSinkWriter* writer = nullptr;
        hr = MFCreateSinkWriterFromURL(path, nullptr, attrs, &writer);
        if (SUCCEEDED(hr) && writer) {
            DWORD vs = 0, as0 = 0, as1 = 0, as2 = 0;
            hr = writer->AddStream(video_out, &vs);
            if (SUCCEEDED(hr)) hr = writer->AddStream(audio_out, &as0);
            if (SUCCEEDED(hr)) hr = writer->AddStream(audio_out, &as1);
            if (SUCCEEDED(hr)) hr = writer->AddStream(audio_out, &as2);
            if (SUCCEEDED(hr)) {
                IMFMediaType* vin = make_video_in(width_, height_, (UINT)fps_);
                IMFMediaType* ain = make_audio_in();
                hr = writer->SetInputMediaType(vs, vin, nullptr);
                if (SUCCEEDED(hr)) hr = writer->SetInputMediaType(as0, ain, nullptr);
                if (SUCCEEDED(hr)) hr = writer->SetInputMediaType(as1, ain, nullptr);
                if (SUCCEEDED(hr)) hr = writer->SetInputMediaType(as2, ain, nullptr);
                if (SUCCEEDED(hr)) hr = writer->BeginWriting();
                if (SUCCEEDED(hr)) {
                    writer_ = writer; sink_is_fmp4_ = false;
                    video_stream_ = vs; audio_stream_ = as0; desktop_stream_ = as1; mic_stream_ = as2;
                    ok = true;
                    std::printf("[mf] audio tracks=%d\n", 3);
                } else { writer->Release(); }
                vin->Release(); ain->Release();
            } else {
                writer->Release();
                std::printf("[mf] multitrack AddStream failed hr=0x%08X, falling back to single track\n", (unsigned)hr);
            }
        } else {
            if (writer) writer->Release();
            std::printf("[mf] multitrack SinkWriterFromURL failed hr=0x%08X, falling back to single track\n", (unsigned)hr);
        }
        if (!ok) multitrack_ = false;   // 优雅降级单轨主混音
    }

    // 1) 分片 MP4（防崩丢档）：流下标固定 0/1
    if (!ok) {
        bool fmp4_ok = false;
        IMFByteStream* bs = nullptr;
        IMFMediaSink* sink = nullptr;
        hr = MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, path, &bs);
        if (SUCCEEDED(hr) && bs) {
            hr = MFCreateFMPEG4MediaSink(bs, video_out, audio_out, &sink);
            if (SUCCEEDED(hr) && sink) {
                IMFSinkWriter* writer = nullptr;
                hr = MFCreateSinkWriterFromMediaSink(sink, attrs, &writer);
                if (SUCCEEDED(hr) && writer) {
                    IMFMediaType* vin = make_video_in(width_, height_, (UINT)fps_);
                    IMFMediaType* ain = audio_on_ ? make_audio_in() : nullptr;
                    hr = writer->SetInputMediaType(0, vin, nullptr);
                    if (SUCCEEDED(hr) && ain) hr = writer->SetInputMediaType(1, ain, nullptr);
                    if (SUCCEEDED(hr)) hr = writer->BeginWriting();
                    if (SUCCEEDED(hr)) {
                        byte_stream_ = bs; media_sink_ = sink; writer_ = writer;
                        sink_is_fmp4_ = true; video_stream_ = 0; audio_stream_ = 1;
                        fmp4_ok = true;
                    } else { writer->Release(); }
                    vin->Release();
                    if (ain) ain->Release();
                }
            }
        }
        if (!fmp4_ok) {
            if (sink) sink->Release();
            if (bs) bs->Release();
        }
        if (fmp4_ok) ok = true;
    }

    // 2) 回退常规 SinkWriterFromURL
    if (!ok) {
        IMFSinkWriter* writer = nullptr;
        hr = MFCreateSinkWriterFromURL(path, nullptr, attrs, &writer);
        if (SUCCEEDED(hr) && writer) {
            DWORD vs = 0, as = 0;
            hr = writer->AddStream(video_out, &vs);
            if (SUCCEEDED(hr) && audio_out) hr = writer->AddStream(audio_out, &as);
            if (SUCCEEDED(hr)) {
                IMFMediaType* vin = make_video_in(width_, height_, (UINT)fps_);
                IMFMediaType* ain = audio_on_ ? make_audio_in() : nullptr;
                hr = writer->SetInputMediaType(vs, vin, nullptr);
                if (SUCCEEDED(hr) && ain) hr = writer->SetInputMediaType(as, ain, nullptr);
                if (SUCCEEDED(hr)) hr = writer->BeginWriting();
                if (SUCCEEDED(hr)) {
                    writer_ = writer; sink_is_fmp4_ = false;
                    video_stream_ = vs; audio_stream_ = as; ok = true;
                } else { writer->Release(); }
                vin->Release();
                if (ain) ain->Release();
            } else { writer->Release(); }
        }
    }

    video_out->Release();
    if (audio_out) audio_out->Release();
    attrs->Release();
    return ok;
}

void MfRecorder::release_writer() {
    if (writer_) { writer_->Finalize(); writer_->Release(); writer_ = nullptr; }
    if (media_sink_) { media_sink_->Shutdown(); media_sink_->Release(); media_sink_ = nullptr; }
    if (byte_stream_) { byte_stream_->Release(); byte_stream_ = nullptr; }
}

bool MfRecorder::start(const wchar_t* path, const AppSettings& eff) {
    stop();
    if (!dev_) { last_error_ = "device not initialized"; return false; }

    // 强制 .mp4（MF 不支持 mkv）
    std::wstring p = path ? path : L"";
    size_t dot = p.find_last_of(L'.');
    if (dot != std::wstring::npos) p = p.substr(0, dot) + L".mp4";
    else if (!p.empty()) p += L".mp4";

    width_ = (UINT)(eff.canvas_width & ~1);
    height_ = (UINT)(eff.canvas_height & ~1);
    if (width_ < 2) width_ = 2; if (height_ < 2) height_ = 2;
    fps_ = eff.fps > 0 ? eff.fps : 60;
    video_bitrate_ = eff.record_video_bitrate_kbps > 0 ? eff.record_video_bitrate_kbps : 8000;
    audio_bitrate_ = eff.audio_bitrate_kbps > 0 ? eff.audio_bitrate_kbps : 192;
    audio_on_ = eff.enable_audio_recording;
    multitrack_ = audio_on_ && eff.record_multitrack_audio;

    // 硬件优先，失败回退软件
    bool hw_used = false;
    if (!build_sink_writer(p.c_str(), true, &hw_used)) {
        std::printf("[mf] hardware H.264 sink failed, retrying software encoder\n");
        if (!build_sink_writer(p.c_str(), false, &hw_used)) {
            last_error_ = "failed to create Media Foundation sink";
            std::printf("[mf] %s\n", last_error_.c_str());
            return false;
        }
    }

    // 双缓冲 staging
    for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
    if (!create_staging(dev_, width_, height_, &staging_[0]) ||
        !create_staging(dev_, width_, height_, &staging_[1])) {
        for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
        last_error_ = "create staging texture failed";
        std::printf("[mf] %s\n", last_error_.c_str());
        release_writer();
        return false;
    }

    { std::lock_guard<std::mutex> lk(vq_mtx_); video_q_.clear(); }
    { std::lock_guard<std::mutex> lk(aq_mtx_); audio_q_.clear(); }
    current_path_ = p;
    started_ = true;
    paused_ = false;
    paused_duration_100ns_ = 0;
    start_time_ = std::chrono::steady_clock::now();
    next_capture_ = start_time_;
    cur_ = 0;
    first_frame_ = true;
    frames_written_ = 0;
    audio_samples_written_ = 0;
    staging_pts_[0] = 0;
    staging_pts_[1] = 0;
    last_video_pts_ = -1;
    last_error_.clear();

    // 哨兵：fMP4 录制写入当前路径，崩溃后启动自检修复未封口文件
    if (sink_is_fmp4_) {
        std::wstring sent = exe_dir() + L"\\.z2z_rec_active";
        std::string utf8 = utf8_from_wide(p);
        FILE* sf = nullptr;
        if (_wfopen_s(&sf, sent.c_str(), L"wb") == 0 && sf) {
            fwrite(utf8.data(), 1, utf8.size(), sf);
            fflush(sf);
            fclose(sf);
        }
    }

    running_ = true;
    try {
        writer_thread_ = std::thread(&MfRecorder::writer_loop, this);
    } catch (...) {
        running_ = false;
        started_ = false;
        release_writer();
        DeleteFileW((exe_dir() + L"\\.z2z_rec_active").c_str());
        last_error_ = "failed to start writer thread";
        std::printf("[mf] %s\n", last_error_.c_str());
        return false;
    }
    std::printf("[mf] recording started: sink=%s enc=%s %dx%d@%d %dkbps\n",
                sink_is_fmp4_ ? "fMP4" : "URL-fallback",
                hw_used ? "hardware" : "software",
                width_, height_, fps_, video_bitrate_);
    return true;
}

void MfRecorder::stop() {
    if (!started_ && !writer_) return;
    running_ = false;
    if (writer_thread_.joinable()) writer_thread_.join();   // 刷空剩余队列 + CoUninitialize
    release_writer();
    { std::lock_guard<std::mutex> lk(vq_mtx_); video_q_.clear(); }
    { std::lock_guard<std::mutex> lk(aq_mtx_); audio_q_.clear(); }
    started_ = false;
    // 正常封口后清除哨兵
    DeleteFileW((exe_dir() + L"\\.z2z_rec_active").c_str());
    std::printf("[mf] recording stopped (%llu frames)\n", (unsigned long long)frames_written_.load());
}

void MfRecorder::pause() {
    if (!started_ || paused_) return;
    paused_ = true;
    pause_start_ = std::chrono::steady_clock::now();
}

void MfRecorder::resume() {
    if (!started_ || !paused_) return;
    auto now = std::chrono::steady_clock::now();
    paused_duration_100ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(now - pause_start_).count() / 100;
    paused_ = false;
    first_frame_ = true;
    next_capture_ = now;
}

void MfRecorder::toggle_pause() { if (paused_) resume(); else pause(); }

LONGLONG MfRecorder::elapsed_100ns() const {
    auto now = std::chrono::steady_clock::now();
    LONGLONG t = std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_time_).count() / 100;
    t -= paused_duration_100ns_;
    if (paused_) t -= std::chrono::duration_cast<std::chrono::nanoseconds>(now - pause_start_).count() / 100;
    return t;
}

float MfRecorder::elapsed_seconds() const {
    if (!started_) return 0.0f;
    return (float)(elapsed_100ns() / 1e7);
}

void MfRecorder::capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex) {
    if (!started_ || paused_) return;
    auto now = std::chrono::steady_clock::now();
    if (now < next_capture_) return;   // 固定节拍器
    if (!ctx || !scene_tex || !staging_[0] || !staging_[1]) return;
    D3D11_TEXTURE2D_DESC sd{};
    scene_tex->GetDesc(&sd);
    if (sd.Width != width_ || sd.Height != height_ || sd.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;   // 运行期画布尺寸/格式不符绝不 CopyResource

    int prev = 1 - cur_;
    ctx->CopyResource(staging_[cur_], scene_tex);
    staging_pts_[cur_] = elapsed_100ns();
    if (!first_frame_) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging_[prev], 0, D3D11_MAP_READ, 0, &mapped))) {
            MfFrame f;
            f.w = width_; f.h = height_;
            f.data.resize((size_t)width_ * height_ * 4);
            for (UINT row = 0; row < height_; ++row)
                std::memcpy(f.data.data() + (size_t)row * width_ * 4,
                            (const uint8_t*)mapped.pData + (size_t)row * mapped.RowPitch,
                            (size_t)width_ * 4);
            ctx->Unmap(staging_[prev], 0);
            LONGLONG pts = staging_pts_[prev];
            if (pts <= last_video_pts_) pts = last_video_pts_ + 1;
            f.pts_100ns = pts;
            if (try_push_video(std::move(f))) last_video_pts_ = pts;   // 队列满则丢帧
        }
    }
    first_frame_ = false;
    cur_ = 1 - cur_;

    auto frame_dt = std::chrono::nanoseconds(1000000000LL / fps_);
    next_capture_ += frame_dt;
    if (next_capture_ < now) next_capture_ = now + frame_dt;
}

void MfRecorder::push_audio(const float* mix, const float* desktop, const float* mic, size_t frames) {
    if (!started_ || paused_ || !audio_on_) return;
    if (frames == 0 || !mix) return;
    MfAudioChunk a;
    auto cvt = [&](const float* src, std::vector<int16_t>& dst) {
        dst.resize(frames * 2);
        if (src) {
            for (size_t i = 0; i < frames * 2; ++i) {
                float v = src[i];
                if (!(v == v)) v = 0.0f;   // NaN/Inf → 0，杜绝整型回绕
                if (v < -1.0f) v = -1.0f; else if (v > 1.0f) v = 1.0f;
                dst[i] = (int16_t)(v * 32767.0f);
            }
        } else {
            std::fill(dst.begin(), dst.end(), 0);   // 无音源补零
        }
    };
    cvt(mix, a.samples16);
    if (multitrack_) { cvt(desktop, a.desktop16); cvt(mic, a.mic16); }
    if (!try_push_audio(std::move(a))) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) {
            std::printf("[mf] audio queue full, dropping chunk\n");
            fflush(stdout);
        }
    }
}

void MfRecorder::writer_loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_) {
        bool did = false;
        MfFrame f;
        if (try_pop_video(f)) { write_video(f); did = true; }
        MfAudioChunk a;
        if (try_pop_audio(a)) { write_audio(a); did = true; }
        if (!did) Sleep(1);
    }
    MfFrame f;
    while (try_pop_video(f)) write_video(f);
    MfAudioChunk a;
    while (try_pop_audio(a)) write_audio(a);
    CoUninitialize();
}

void MfRecorder::write_video(MfFrame& f) {
    if (!writer_) return;
    const size_t nv12_size = (size_t)f.w * f.h * 3 / 2;
    std::vector<uint8_t> nv12(nv12_size);
    rgba_to_nv12(f.data.data(), f.w * 4, f.w, f.h, nv12.data());

    IMFMediaBuffer* buf = nullptr;
    MFCreateMemoryBuffer((DWORD)nv12_size, &buf);
    BYTE* p = nullptr;
    if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
        std::memcpy(p, nv12.data(), nv12_size);
        buf->Unlock();
    }
    buf->SetCurrentLength((DWORD)nv12_size);
    IMFSample* sample = nullptr;
    MFCreateSample(&sample);
    sample->AddBuffer(buf);
    buf->Release();
    sample->SetSampleTime(f.pts_100ns);
    sample->SetSampleDuration(10000000LL / fps_);
    HRESULT hr = writer_->WriteSample(video_stream_, sample);
    sample->Release();
    if (SUCCEEDED(hr)) frames_written_.fetch_add(1);
}

void MfRecorder::write_audio(MfAudioChunk& a) {
    if (!writer_ || a.samples16.empty()) return;
    const size_t frames = a.samples16.size() / 2;
    const LONGLONG pts = audio_samples_written_ * 10000000LL / 48000;  // 连续采样数时间戳
    const LONGLONG dur = (LONGLONG)(frames * 10000000LL / 48000);

    auto write_track = [&](DWORD stream, const std::vector<int16_t>& s16) {
        const size_t bytes = s16.size() * sizeof(int16_t);
        if (bytes == 0) return;
        IMFMediaBuffer* buf = nullptr;
        MFCreateMemoryBuffer((DWORD)bytes, &buf);
        BYTE* p = nullptr;
        if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
            std::memcpy(p, s16.data(), bytes);
            buf->Unlock();
        }
        buf->SetCurrentLength((DWORD)bytes);
        IMFSample* sample = nullptr;
        MFCreateSample(&sample);
        sample->AddBuffer(buf);
        buf->Release();
        sample->SetSampleTime(pts);
        sample->SetSampleDuration(dur);
        writer_->WriteSample(stream, sample);
        sample->Release();
    };

    write_track(audio_stream_, a.samples16);   // 音轨 1：主混音
    if (multitrack_) {
        write_track(desktop_stream_, a.desktop16);   // 音轨 2：桌面（同帧同步写，无源时 desktop16 已补零）
        write_track(mic_stream_, a.mic16);           // 音轨 3：麦克风
    }
    audio_samples_written_ += (LONGLONG)frames;
}

bool MfRecorder::try_push_video(MfFrame&& f) {
    std::lock_guard<std::mutex> lk(vq_mtx_);
    if (video_q_.size() >= kVideoQCap) return false;
    video_q_.push_back(std::move(f));
    return true;
}
bool MfRecorder::try_pop_video(MfFrame& f) {
    std::lock_guard<std::mutex> lk(vq_mtx_);
    if (video_q_.empty()) return false;
    f = std::move(video_q_.front());
    video_q_.pop_front();
    return true;
}
bool MfRecorder::try_push_audio(MfAudioChunk&& a) {
    std::lock_guard<std::mutex> lk(aq_mtx_);
    if (audio_q_.size() >= kAudioQCap) return false;
    audio_q_.push_back(std::move(a));
    return true;
}
bool MfRecorder::try_pop_audio(MfAudioChunk& a) {
    std::lock_guard<std::mutex> lk(aq_mtx_);
    if (audio_q_.empty()) return false;
    a = std::move(audio_q_.front());
    audio_q_.pop_front();
    return true;
}

} // namespace z2z
