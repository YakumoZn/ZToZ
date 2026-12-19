#define NOMINMAX
#include "media_source.h"
#include "settings.h"
#include <mfidl.h>
#include <mferror.h>
#include <propvarutil.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace z2z {

static const DWORD kInvalidStream = 0xFFFFFFFF;

static std::wstring resolve_media_path(const std::string& p) {
    std::wstring w = wide_from_utf8(p);
    bool abs = false;
    if (w.size() >= 3 && ((w[0] >= L'A' && w[0] <= L'Z') || (w[0] >= L'a' && w[0] <= L'z'))
        && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/')) abs = true;
    if (w.size() >= 2 && w[0] == L'\\' && w[1] == L'\\') abs = true;
    if (!abs) w = exe_dir() + L"\\" + w;
    return w;
}

bool MediaSource::init(ID3D11Device* dev, const MediaProps& props) {
    shutdown();
    dev_ = dev;
    props_ = props;
    loaded_file_ = props.file_path;
    speed_ = props.speed;
    loop_ = props.loop;
    hardware_decode_ = props.hardware_decode;
    clear_on_end_ = props.clear_on_end;
    close_when_inactive_ = props.close_when_inactive;
    playing_ = true;
    ended_ = false;
    position_ = 0.0;
    duration_ = 0.0;
    ring_.resize(kRingFloats);
    {
        std::lock_guard<std::mutex> lk(ring_mtx_);
        ring_head_ = ring_count_ = 0;
    }
    clock_started_ = false;
    play_time_sec_ = 0.0;
    running_ = true;
    thread_ = std::thread(&MediaSource::thread_loop, this);
    return true;
}

void MediaSource::shutdown() {
    running_ = false;
    active_ = false;
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();
    release_reader();
    release_texture();
    dev_ = nullptr;
}

void MediaSource::set_active(bool a) {
    bool was = active_.exchange(a);
    if (a && !was && props_.restart_on_activate) {
        seek_target_ = 0.0;
        seek_requested_ = true;
        ended_ = false;
    }
    cv_.notify_one();
}

void MediaSource::apply_props(const MediaProps& p) {
    props_.volume = p.volume;
    props_.muted = p.muted;
    props_.restart_on_activate = p.restart_on_activate;
    clear_on_end_ = p.clear_on_end;
    close_when_inactive_ = p.close_when_inactive;
    speed_ = p.speed;
    loop_ = p.loop;
    if (hardware_decode_.exchange(p.hardware_decode) != p.hardware_decode)
        reopen_requested_ = true;   // 硬件解码开关变化 → 重新打开 reader
    if (p.file_path != loaded_file_) {
        if (p.file_path.empty()) {
            shutdown();
            loaded_file_.clear();
        } else {
            ID3D11Device* d = dev_;
            bool a = active_.load();
            if (d) {
                shutdown();
                init(d, p);
                set_active(a);
            }
        }
    }
}

void MediaSource::toggle_play() { playing_ = !playing_.load(); cv_.notify_one(); }

void MediaSource::restart() {
    seek(0.0);
    playing_ = true;
    cv_.notify_one();
}

void MediaSource::seek(double seconds) {
    seek_target_ = seconds;
    seek_requested_ = true;
    ended_ = false;
    play_time_sec_ = seconds;   // 绝对媒体时钟跳到目标位置
    clock_started_ = false;
    cv_.notify_one();
}

void MediaSource::clear_queues() {
    {
        std::lock_guard<std::mutex> lk(vq_mtx_);
        video_q_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(ring_mtx_);
        ring_head_ = ring_count_ = 0;
    }
    generation_++;
}

void MediaSource::read_audio(float* dst, size_t frames) {
    size_t need = frames * 2;
    if (!playing_.load() || ended_.load()) {
        // 暂停/播完：填零且不消耗缓冲
        for (size_t i = 0; i < need; ++i) dst[i] = 0.0f;
        return;
    }
    float sp = speed_.load();
    std::lock_guard<std::mutex> lk(ring_mtx_);
    size_t cap = ring_.size();
    if (sp == 1.0f) {
        size_t got = need < ring_count_ ? need : ring_count_;
        for (size_t i = 0; i < got; ++i) dst[i] = ring_[(ring_head_ + i) % cap];
        ring_head_ = (ring_head_ + got) % cap;
        ring_count_ -= got;
        for (size_t i = got; i < need; ++i) dst[i] = 0.0f;
    } else {
        for (size_t i = 0; i < need; ++i) {
            double src = (double)i * sp;
            size_t i0 = (size_t)src;
            size_t i1 = i0 + 1;
            double frac = src - (double)i0;
            float s0 = (i0 < ring_count_) ? ring_[(ring_head_ + i0) % cap] : 0.0f;
            float s1 = (i1 < ring_count_) ? ring_[(ring_head_ + i1) % cap] : 0.0f;
            dst[i] = s0 + (float)((s1 - s0) * frac);
        }
        size_t consumed = (size_t)((double)need * sp) + 1;
        if (consumed > ring_count_) consumed = ring_count_;
        ring_head_ = (ring_head_ + consumed) % cap;
        ring_count_ -= consumed;
    }
    cv_.notify_one();
}

void MediaSource::release_reader() {
    if (reader_) { reader_->Release(); reader_ = nullptr; }
    video_stream_ = audio_stream_ = kInvalidStream;
    have_video_ = have_audio_ = false;
    video_w_ = video_h_ = 0;
}

void MediaSource::release_texture() {
    std::lock_guard<std::mutex> lk(tex_mtx_);
    if (texture_) { texture_->Release(); texture_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    tex_w_ = tex_h_ = 0;
}

bool MediaSource::open_reader(const std::string& file) {
    release_reader();
    std::wstring wpath = resolve_media_path(file);

    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 3);
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware_decode_.load() ? TRUE : FALSE);
    HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), attrs, &reader_);
    attrs->Release();
    if (FAILED(hr) || !reader_) { release_reader(); return false; }

    for (DWORD i = 0; i < 16; ++i) {
        IMFMediaType* t = nullptr;
        if (FAILED(reader_->GetCurrentMediaType(i, &t)) || !t) break;
        GUID major{};
        if (SUCCEEDED(t->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
            if (major == MFMediaType_Video && video_stream_ == kInvalidStream) video_stream_ = i;
            else if (major == MFMediaType_Audio && audio_stream_ == kInvalidStream) audio_stream_ = i;
        }
        t->Release();
    }
    have_video_ = (video_stream_ != kInvalidStream);
    have_audio_ = (audio_stream_ != kInvalidStream);

    if (have_video_) {
        IMFMediaType* vt = nullptr;
        MFCreateMediaType(&vt);
        vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        vt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        reader_->SetCurrentMediaType(video_stream_, nullptr, vt);
        vt->Release();

        IMFMediaType* actual = nullptr;
        if (SUCCEEDED(reader_->GetCurrentMediaType(video_stream_, &actual)) && actual) {
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(actual, MF_MT_FRAME_SIZE, &w, &h);
            video_w_ = (int)w; video_h_ = (int)h;
            video_stride_negative_ = (int)(INT32)MFGetAttributeUINT32(actual, MF_MT_DEFAULT_STRIDE, 0);
            UINT32 num = 0, den = 0;
            MFGetAttributeRatio(actual, MF_MT_FRAME_RATE, &num, &den);
            if (num > 0 && den > 0) video_frame_dt_ = (double)den / (double)num;
            else video_frame_dt_ = 1.0 / 30.0;
            actual->Release();
        }
    }

    if (have_audio_) {
        IMFMediaType* at = nullptr;
        MFCreateMediaType(&at);
        at->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        at->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        at->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        at->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        at->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
        at->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 8);
        at->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 8);
        at->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        reader_->SetCurrentMediaType(audio_stream_, nullptr, at);
        at->Release();

        IMFMediaType* actual = nullptr;
        if (SUCCEEDED(reader_->GetCurrentMediaType(audio_stream_, &actual)) && actual) {
            audio_rate_ = MFGetAttributeUINT32(actual, MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            audio_channels_ = MFGetAttributeUINT32(actual, MF_MT_AUDIO_NUM_CHANNELS, 2);
            if (audio_channels_ < 1) audio_channels_ = 1;
            GUID sub{};
            if (SUCCEEDED(actual->GetGUID(MF_MT_SUBTYPE, &sub))) audio_is_float_ = (sub == MFAudioFormat_Float);
            actual->Release();
        }
    }

    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(reader_->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv))
        && pv.vt == VT_UI8) {
        duration_ = (double)pv.uhVal.QuadPart / 1e7;
    }
    PropVariantClear(&pv);

    position_ = 0.0;
    ended_ = false;
    return true;
}

void MediaSource::decode_video(IMFSample* sample, double pts_sec) {
    IMFMediaBuffer* buf = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return;
    BYTE* data = nullptr; DWORD cur = 0, max = 0;
    if (FAILED(buf->Lock(&data, &max, &cur))) { buf->Release(); return; }

    int stride = video_stride_negative_;
    int abs_stride = stride < 0 ? -stride : stride;
    if (abs_stride == 0) abs_stride = video_w_ * 4;
    int w = video_w_, h = video_h_;
    if (w <= 0 || h <= 0) { buf->Unlock(); buf->Release(); return; }

    VideoFrame f;
    f.w = w; f.h = h; f.pts_sec = pts_sec;
    f.pixels.resize((size_t)w * h);
    for (int row = 0; row < h; ++row) {
        const uint32_t* src32 = (const uint32_t*)((stride < 0)
            ? (data + (size_t)(h - 1 - row) * abs_stride)
            : (data + (size_t)row * abs_stride));
        uint32_t* dst32 = f.pixels.data() + (size_t)row * w;
        for (int col = 0; col < w; ++col) dst32[col] = src32[col] | 0xFF000000u;  // Alpha=0xFF
    }
    buf->Unlock(); buf->Release();

    {
        std::lock_guard<std::mutex> lk(vq_mtx_);
        if (video_q_.size() >= kVideoQueueCap) video_q_.pop_front();  // 安全阀
        video_q_.push_back(std::move(f));
    }
    decoded_frames_++;
    cv_.notify_one();
}

void MediaSource::process_audio(IMFSample* sample) {
    IMFMediaBuffer* buf = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return;
    BYTE* data = nullptr; DWORD cur = 0, max = 0;
    if (FAILED(buf->Lock(&data, &max, &cur))) { buf->Release(); return; }

    size_t ch = audio_channels_ > 0 ? audio_channels_ : 1;
    std::vector<float> native;
    size_t native_frames = 0;
    if (audio_is_float_) {
        const float* f = (const float*)data;
        native_frames = cur / 4 / ch;
        native.assign(f, f + native_frames * ch);
    } else {
        const int16_t* s = (const int16_t*)data;
        native_frames = cur / 2 / ch;
        native.resize(native_frames * ch);
        for (size_t i = 0; i < native.size(); ++i) native[i] = s[i] / 32768.0f;
    }
    buf->Unlock(); buf->Release();
    if (native_frames == 0) return;

    size_t out_frames = (size_t)((double)native_frames * 48000.0 / (double)audio_rate_ + 0.5);
    if (out_frames < 1) out_frames = 1;
    std::vector<float> out(out_frames * 2);
    for (size_t i = 0; i < out_frames; ++i) {
        double sp = (double)i * (double)audio_rate_ / 48000.0;
        size_t i0 = (size_t)sp;
        size_t i1 = i0 + 1;
        if (i1 >= native_frames) i1 = native_frames - 1;
        double frac = sp - (double)i0;
        for (int c = 0; c < 2; ++c) {
            size_t sc = (ch >= 2) ? (size_t)c : 0;
            float s0 = native[i0 * ch + sc];
            float s1 = native[i1 * ch + sc];
            out[i * 2 + c] = s0 + (float)((s1 - s0) * frac);
        }
    }

    float peakL = 0.0f, peakR = 0.0f;
    {
        std::lock_guard<std::mutex> lk(ring_mtx_);
        size_t cap = ring_.size();
        for (float v : out) {
            size_t wp = (ring_head_ + ring_count_) % cap;
            ring_[wp] = v;
            if (ring_count_ < cap) ring_count_++;
            else ring_head_ = (ring_head_ + 1) % cap;
        }
    }
    for (size_t i = 0; i < out_frames; ++i) {
        float al = std::fabs(out[i * 2]), ar = std::fabs(out[i * 2 + 1]);
        if (al > peakL) peakL = al;
        if (ar > peakR) peakR = ar;
    }
    level_l_ = std::max(level_l_.load() * 0.9f, peakL);
    level_r_ = std::max(level_r_.load() * 0.9f, peakR);
    cv_.notify_one();
}

void MediaSource::upload(const VideoFrame& f, ID3D11DeviceContext* ctx) {
    std::lock_guard<std::mutex> lk(tex_mtx_);
    if (!tex_ || tex_w_ != f.w || tex_h_ != f.h) {
        if (texture_) { texture_->Release(); texture_ = nullptr; }
        if (tex_) { tex_->Release(); tex_ = nullptr; }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)f.w; td.Height = (UINT)f.h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (dev_ && SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &tex_)))
            dev_->CreateShaderResourceView(tex_, nullptr, &texture_);
        tex_w_ = f.w; tex_h_ = f.h;
    }
    if (!tex_) return;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        for (int row = 0; row < f.h; ++row)
            std::memcpy((BYTE*)m.pData + (size_t)row * m.RowPitch,
                        f.pixels.data() + (size_t)row * f.w, (size_t)f.w * 4);
        ctx->Unmap(tex_, 0);
    }
    width = f.w; height = f.h;
}

void MediaSource::present(ID3D11DeviceContext* ctx) {
    auto now = std::chrono::steady_clock::now();
    if (!clock_started_) { clock_started_ = true; last_present_ = now; }
    double dt = std::chrono::duration<double>(now - last_present_).count();
    last_present_ = now;
    if (dt > 0.1) dt = 0.1;   // 防切后台跳帧
    if (playing_.load() && !ended_.load())
        play_time_sec_ += dt * (double)speed_.load();

    VideoFrame f;
    bool have = false;
    {
        std::lock_guard<std::mutex> lk(vq_mtx_);
        while (!video_q_.empty() && video_q_.front().pts_sec <= play_time_sec_) {
            f = std::move(video_q_.front());
            video_q_.pop_front();
            have = true;
        }
    }
    if (have) {
        upload(f, ctx);
        position_ = f.pts_sec;
    }
    cv_.notify_one();
}

void MediaSource::thread_loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_) {
        if (reopen_requested_.exchange(false)) {
            release_reader();
            if (!loaded_file_.empty()) open_reader(loaded_file_);
        }
        if (!active_) {
            if (close_when_inactive_.load() && reader_) release_reader();
            std::unique_lock<std::mutex> lk(cv_mtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(10));
            continue;
        }
        if (!reader_ && !loaded_file_.empty()) {
            if (!open_reader(loaded_file_)) {
                active_ = false;
                continue;
            }
        }
        if (!reader_) { Sleep(50); continue; }

        if (seek_requested_.exchange(false)) {
            PROPVARIANT pv; PropVariantInit(&pv);
            InitPropVariantFromInt64((LONGLONG)(seek_target_.load() * 1e7), &pv);
            reader_->SetCurrentPosition(GUID_NULL, pv);
            PropVariantClear(&pv);
            clear_queues();
            ended_ = false;
            position_ = seek_target_.load();
        }

        if (ended_) {
            // 非循环播完：空等，直到 restart/seek/active 跳变
            std::unique_lock<std::mutex> lk(cv_mtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(10));
            continue;
        }

        // 预缓冲判断
        bool vbuffered = !have_video_;
        bool abuffered = !have_audio_;
        {
            std::lock_guard<std::mutex> lk(vq_mtx_);
            vbuffered = vbuffered || video_q_.size() >= kPrebufferFrames;
        }
        {
            std::lock_guard<std::mutex> lk(ring_mtx_);
            abuffered = abuffered || (ring_count_ / 2) >= 24000;
        }
        if (vbuffered && abuffered) {
            std::unique_lock<std::mutex> lk(cv_mtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(5));
            continue;
        }

        DWORD stream = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_ANY_STREAM, 0, &stream, &flags, &ts, &sample);

        if (hr == MF_E_END_OF_STREAM || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (sample) sample->Release();
            if (loop_.load()) {
                restart();
            } else {
                ended_ = true;   // 不置 active_=false，等待 restart/seek/active 跳变
            }
            continue;
        }
        if (FAILED(hr) || !sample) { read_failures_++; Sleep(2); continue; }

        if (stream == video_stream_) {
            decode_video(sample, (double)ts / 1e7);
        } else if (stream == audio_stream_) {
            process_audio(sample);
        }
        sample->Release();
    }
    CoUninitialize();
    release_reader();
}

bool probe_media_video_size(const std::string& file_path, int& out_w, int& out_h) {
    out_w = out_h = 0;
    if (file_path.empty()) return false;
    std::wstring wpath = resolve_media_path(file_path);
    IMFSourceReader* reader = nullptr;
    if (FAILED(MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &reader)) || !reader) return false;
    bool ok = false;
    for (DWORD i = 0; i < 16; ++i) {
        IMFMediaType* t = nullptr;
        if (FAILED(reader->GetCurrentMediaType(i, &t)) || !t) break;
        GUID major{};
        if (SUCCEEDED(t->GetGUID(MF_MT_MAJOR_TYPE, &major)) && major == MFMediaType_Video) {
            UINT32 w = 0, h = 0;
            if (SUCCEEDED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
                out_w = (int)w; out_h = (int)h; ok = true;
            }
            t->Release();
            break;
        }
        t->Release();
    }
    reader->Release();
    return ok;
}

} // namespace z2z
