#include "replay_buffer.h"
#include "output.h"
#include <codecapi.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <unordered_map>

namespace z2z {

// ---- 大端读写 ----
static uint32_t rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t rd64(const uint8_t* p) { return ((uint64_t)rd32(p) << 32) | rd32(p + 4); }
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void wr64(uint8_t* p, uint64_t v) { wr32(p, (uint32_t)(v >> 32)); wr32(p + 4, (uint32_t)v); }

// 极简 IUnknown：承载单次异步写的字节数（EndWrite 从结果对象取出，避免共享成员竞态）
struct WriteCountObj : IUnknown {
    std::atomic<ULONG> ref{1};
    ULONG count = 0;
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
    STDMETHODIMP_(ULONG) Release() override { ULONG r = --ref; if (r == 0) delete this; return r; }
};

// ---- MemFmp4ByteStream ----
STDMETHODIMP MemFmp4ByteStream::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IMFByteStream) {
        *ppv = static_cast<IMFByteStream*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
}
STDMETHODIMP_(ULONG) MemFmp4ByteStream::AddRef() { return ++ref_; }
STDMETHODIMP_(ULONG) MemFmp4ByteStream::Release() { ULONG r = --ref_; if (r == 0) delete this; return r; }

STDMETHODIMP MemFmp4ByteStream::GetCapabilities(DWORD* caps) { if (caps) *caps = MFBYTESTREAM_IS_WRITABLE; return S_OK; }
STDMETHODIMP MemFmp4ByteStream::GetLength(QWORD* len) { std::lock_guard<std::mutex> lk(mtx_); if (len) *len = total_written_; return S_OK; }
STDMETHODIMP MemFmp4ByteStream::SetLength(QWORD) { return S_OK; }
STDMETHODIMP MemFmp4ByteStream::GetCurrentPosition(QWORD* pos) { std::lock_guard<std::mutex> lk(mtx_); if (pos) *pos = total_written_; return S_OK; }
STDMETHODIMP MemFmp4ByteStream::SetCurrentPosition(QWORD) { return E_NOTIMPL; }
STDMETHODIMP MemFmp4ByteStream::IsEndOfStream(BOOL* eof) { if (eof) *eof = FALSE; return S_OK; }
STDMETHODIMP MemFmp4ByteStream::Read(BYTE*, ULONG, ULONG*) { return E_NOTIMPL; }
STDMETHODIMP MemFmp4ByteStream::BeginRead(BYTE*, ULONG, IMFAsyncCallback*, IUnknown*) { return E_NOTIMPL; }
STDMETHODIMP MemFmp4ByteStream::EndRead(IMFAsyncResult*, ULONG*) { return E_NOTIMPL; }
STDMETHODIMP MemFmp4ByteStream::Write(const BYTE* pb, ULONG cb, ULONG* written) {
    if (!pb && cb) return E_INVALIDARG;
    { std::lock_guard<std::mutex> lk(mtx_); data_.insert(data_.end(), pb, pb + cb); total_written_ += cb; }
    if (written) *written = cb;
    return S_OK;
}
STDMETHODIMP MemFmp4ByteStream::BeginWrite(const BYTE* pb, ULONG cb, IMFAsyncCallback* cbk, IUnknown* state) {
    Write(pb, cb, nullptr);   // Write 内部释放锁后才返回
    WriteCountObj* obj = new WriteCountObj();
    obj->count = cb;
    IMFAsyncResult* result = nullptr;
    if (SUCCEEDED(MFCreateAsyncResult(obj, cbk, state, &result))) {
        result->SetStatus(S_OK);
        MFInvokeCallback(result);
        result->Release();
    }
    obj->Release();
    return S_OK;
}
STDMETHODIMP MemFmp4ByteStream::EndWrite(IMFAsyncResult* pResult, ULONG* written) {
    if (written) *written = 0;
    IUnknown* unk = nullptr;
    if (pResult && SUCCEEDED(pResult->GetObject(&unk)) && unk) {
        *written = static_cast<WriteCountObj*>(unk)->count;
        unk->Release();
    }
    return S_OK;
}
STDMETHODIMP MemFmp4ByteStream::Seek(MFBYTESTREAM_SEEK_ORIGIN, LONGLONG, DWORD, QWORD*) { return E_NOTIMPL; }
STDMETHODIMP MemFmp4ByteStream::Flush() { return S_OK; }
STDMETHODIMP MemFmp4ByteStream::Close() { closed_ = true; return S_OK; }

// ---- tfdt 重基（frag = moof+mdat 拼接；只扫首个 moof 盒，不扫进 mdat）----
static void collect_track_base(const std::vector<uint8_t>& frag, std::unordered_map<uint32_t, uint64_t>& base) {
    size_t n = frag.size();
    if (n < 8) return;
    uint64_t moof_sz = rd32(frag.data());
    size_t moof_hdr = 8;
    if (moof_sz == 1) { if (n < 16) return; moof_sz = rd64(frag.data() + 8); moof_hdr = 16; }
    else if (moof_sz == 0) moof_sz = n;
    size_t moof_end = (size_t)(moof_sz < n ? moof_sz : n);

    size_t off = moof_hdr;
    while (off + 8 <= moof_end) {
        uint64_t sz = rd32(frag.data() + off);
        uint32_t cc = rd32(frag.data() + off + 4);
        size_t hdr = 8;
        if (sz == 1) { if (off + 16 > moof_end) break; sz = rd64(frag.data() + off + 8); hdr = 16; }
        else if (sz == 0) break;
        if (sz < hdr || off + sz > moof_end) break;
        if (cc == 0x74726166 /*traf*/) {
            uint32_t track_id = 0;
            uint64_t tfdt_base = 0;
            size_t p = off + hdr, end = off + (size_t)sz;
            while (p + 8 <= end) {
                uint64_t s2 = rd32(frag.data() + p);
                uint32_t c2 = rd32(frag.data() + p + 4);
                size_t h2 = 8;
                if (s2 == 1) { if (p + 16 > end) break; s2 = rd64(frag.data() + p + 8); h2 = 16; }
                else if (s2 == 0) break;
                if (s2 < h2 || p + s2 > end) break;
                if (c2 == 0x74666864 /*tfhd*/ && s2 >= h2 + 8) {
                    track_id = rd32(frag.data() + p + h2 + 4);   // version/flags(4) 后
                } else if (c2 == 0x74666474 /*tfdt*/) {
                    uint8_t ver = frag.data()[p + h2];
                    if (ver == 1 && s2 >= h2 + 12) tfdt_base = rd64(frag.data() + p + h2 + 4);
                    else if (s2 >= h2 + 8) tfdt_base = rd32(frag.data() + p + h2 + 4);
                }
                p += (size_t)s2;
            }
            if (track_id != 0) {
                auto it = base.find(track_id);
                if (it == base.end() || tfdt_base < it->second) base[track_id] = tfdt_base;
            }
        }
        off += (size_t)sz;
    }
}

static void rebias_fragment(std::vector<uint8_t>& frag, const std::unordered_map<uint32_t, uint64_t>& base) {
    size_t n = frag.size();
    if (n < 8) return;
    uint64_t moof_sz = rd32(frag.data());
    size_t moof_hdr = 8;
    if (moof_sz == 1) { if (n < 16) return; moof_sz = rd64(frag.data() + 8); moof_hdr = 16; }
    else if (moof_sz == 0) moof_sz = n;
    size_t moof_end = (size_t)(moof_sz < n ? moof_sz : n);

    size_t off = moof_hdr;
    while (off + 8 <= moof_end) {
        uint64_t sz = rd32(frag.data() + off);
        uint32_t cc = rd32(frag.data() + off + 4);
        size_t hdr = 8;
        if (sz == 1) { if (off + 16 > moof_end) break; sz = rd64(frag.data() + off + 8); hdr = 16; }
        else if (sz == 0) break;
        if (sz < hdr || off + sz > moof_end) break;
        if (cc == 0x74726166 /*traf*/) {
            uint32_t track_id = 0;
            size_t p = off + hdr, end = off + (size_t)sz;
            while (p + 8 <= end) {
                uint64_t s2 = rd32(frag.data() + p);
                uint32_t c2 = rd32(frag.data() + p + 4);
                size_t h2 = 8;
                if (s2 == 1) { if (p + 16 > end) break; s2 = rd64(frag.data() + p + 8); h2 = 16; }
                else if (s2 == 0) break;
                if (s2 < h2 || p + s2 > end) break;
                if (c2 == 0x74666864 /*tfhd*/ && s2 >= h2 + 8) track_id = rd32(frag.data() + p + h2 + 4);
                else if (c2 == 0x74666474 /*tfdt*/) {
                    uint8_t ver = frag.data()[p + h2];
                    auto it = base.find(track_id);
                    if (it != base.end()) {
                        if (ver == 1 && s2 >= h2 + 12) {
                            uint64_t v = rd64(frag.data() + p + h2 + 4);
                            uint64_t b = it->second;
                            wr64(frag.data() + p + h2 + 4, v >= b ? v - b : 0);
                        } else if (s2 >= h2 + 8) {
                            uint32_t v = rd32(frag.data() + p + h2 + 4);
                            uint32_t b = (uint32_t)it->second;
                            wr32(frag.data() + p + h2 + 4, v >= b ? v - b : 0);
                        }
                    }
                }
                p += (size_t)s2;
            }
        }
        off += (size_t)sz;
    }
}

// 原地重写 tfhd.base_data_offset 到新文件偏移（frag = moof+mdat；delta = new_moof - old_moof）
static void rewrite_base_data_offset(std::vector<uint8_t>& frag, uint64_t new_moof_off, uint64_t old_moof_off) {
    size_t n = frag.size();
    if (n < 8) return;
    uint64_t moof_sz = rd32(frag.data());
    size_t moof_hdr = 8;
    if (moof_sz == 1) { if (n < 16) return; moof_sz = rd64(frag.data() + 8); moof_hdr = 16; }
    else if (moof_sz == 0) moof_sz = n;
    size_t moof_end = (size_t)(moof_sz < n ? moof_sz : n);
    int64_t delta = (int64_t)new_moof_off - (int64_t)old_moof_off;
    if (delta == 0) return;

    size_t off = moof_hdr;
    while (off + 8 <= moof_end) {
        uint64_t sz = rd32(frag.data() + off);
        uint32_t cc = rd32(frag.data() + off + 4);
        size_t hdr = 8;
        if (sz == 1) { if (off + 16 > moof_end) break; sz = rd64(frag.data() + off + 8); hdr = 16; }
        else if (sz == 0) break;
        if (sz < hdr || off + sz > moof_end) break;
        if (cc == 0x74726166 /*traf*/) {
            size_t p = off + hdr, end = off + (size_t)sz;
            while (p + 8 <= end) {
                uint64_t s2 = rd32(frag.data() + p);
                uint32_t c2 = rd32(frag.data() + p + 4);
                size_t h2 = 8;
                if (s2 == 1) { if (p + 16 > end) break; s2 = rd64(frag.data() + p + 8); h2 = 16; }
                else if (s2 == 0) break;
                if (s2 < h2 || p + s2 > end) break;
                if (c2 == 0x74666864 /*tfhd*/) {
                    uint32_t flags = rd32(frag.data() + p + h2) & 0xFFFFFF;
                    if ((flags & 0x000001) && s2 >= h2 + 16) {   // base_data_offset 在 p+h2+8
                        uint64_t v = rd64(frag.data() + p + h2 + 8);
                        int64_t nv = (int64_t)v + delta;
                        wr64(frag.data() + p + h2 + 8, nv >= 0 ? (uint64_t)nv : 0);
                    }
                }
                p += (size_t)s2;
            }
        }
        off += (size_t)sz;
    }
}

// 回填 moov → mvhd.duration（让播放器显示真实总时长）
static void patch_mvhd_duration(std::vector<uint8_t>& init, double dur_sec) {
    size_t off = 0, n = init.size();
    while (off + 8 <= n) {
        uint64_t sz = rd32(init.data() + off);
        uint32_t cc = rd32(init.data() + off + 4);
        size_t hdr = 8;
        if (sz == 1) { if (off + 16 > n) break; sz = rd64(init.data() + off + 8); hdr = 16; }
        else if (sz == 0) sz = n - off;
        if (sz < hdr || off + sz > n) break;
        if (cc == 0x6D6F6F76 /*moov*/) {
            size_t p = off + hdr, end = off + (size_t)sz;
            while (p + 8 <= end) {
                uint64_t s2 = rd32(init.data() + p);
                uint32_t c2 = rd32(init.data() + p + 4);
                size_t h2 = 8;
                if (s2 == 1) { if (p + 16 > end) break; s2 = rd64(init.data() + p + 8); h2 = 16; }
                else if (s2 == 0) break;
                if (s2 < h2 || p + s2 > end) break;
                if (c2 == 0x6D766864 /*mvhd*/) {
                    uint8_t ver = init.data()[p + h2];
                    if (ver == 1 && s2 >= h2 + 32) {
                        uint32_t ts = rd32(init.data() + p + h2 + 20);
                        wr64(init.data() + p + h2 + 24, (uint64_t)(dur_sec * (double)ts));
                    } else if (ver == 0 && s2 >= h2 + 20) {
                        uint32_t ts = rd32(init.data() + p + h2 + 12);
                        wr32(init.data() + p + h2 + 16, (uint32_t)(dur_sec * (double)ts));
                    }
                }
                p += (size_t)s2;
            }
        }
        off += (size_t)sz;
    }
}


static IMFMediaType* make_video_in(UINT w, UINT h, UINT fps) {
    IMFMediaType* t = nullptr; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    return t;
}
static IMFMediaType* make_video_out(UINT w, UINT h, UINT fps, int bitrate_kbps) {
    IMFMediaType* t = nullptr; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    t->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)(bitrate_kbps * 1000));
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    t->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, fps);   // 1 秒 GOP
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps, 1);
    return t;
}
static IMFMediaType* make_audio_in() {
    IMFMediaType* t = nullptr; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);
    return t;
}
static IMFMediaType* make_audio_out(int bitrate_kbps) {
    IMFMediaType* t = nullptr; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(bitrate_kbps * 125));
    t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    return t;
}

void ReplayBuffer::rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12) {
    uint8_t* y = nv12;
    uint8_t* uv = nv12 + (size_t)w * h;
    for (UINT r = 0; r < h; ++r) {
        const uint8_t* src = rgba + (size_t)r * row_pitch;
        for (UINT c = 0; c < w; ++c) {
            uint8_t rr = src[c * 4], g = src[c * 4 + 1], b = src[c * 4 + 2];   // R8G8B8A8: R/G/B
            uint8_t yy = (uint8_t)((66 * rr + 129 * g + 25 * b + 128) >> 8) + 16;
            y[(size_t)r * w + c] = yy;
        }
    }
    for (UINT r = 0; r < h; r += 2) {
        const uint8_t* s0 = rgba + (size_t)r * row_pitch;
        const uint8_t* s1 = rgba + (size_t)(r + 1) * row_pitch;
        for (UINT c = 0; c < w; c += 2) {
            int rr = (s0[c * 4] + s0[c * 4 + 4] + s1[c * 4] + s1[c * 4 + 4]) / 4;
            int g = (s0[c * 4 + 1] + s0[c * 4 + 5] + s1[c * 4 + 1] + s1[c * 4 + 5]) / 4;
            int b = (s0[c * 4 + 2] + s0[c * 4 + 6] + s1[c * 4 + 2] + s1[c * 4 + 6]) / 4;
            uint8_t u = (uint8_t)(((-38 * rr - 74 * g + 112 * b + 128) >> 8) + 128);
            uint8_t v = (uint8_t)(((112 * rr - 94 * g - 18 * b + 128) >> 8) + 128);
            size_t idx = ((size_t)(r / 2) * (w / 2) + (c / 2)) * 2;
            uv[idx] = u; uv[idx + 1] = v;
        }
    }
}

// ---- ReplayBuffer ----
bool ReplayBuffer::init(ID3D11Device* dev) {
    dev_ = dev;
    if (!mf_started_.exchange(true)) {
        HRESULT hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) { mf_started_ = false; last_error_ = "MFStartup failed"; return false; }
    }
    return true;
}

void ReplayBuffer::shutdown() {
    stop();
    if (mf_started_.exchange(false)) MFShutdown();
    dev_ = nullptr;
}

void ReplayBuffer::release_writer() {
    if (writer_) { writer_->Release(); writer_ = nullptr; }
    if (sink_) { sink_->Release(); sink_ = nullptr; }
    if (bs_) { bs_->Release(); bs_ = nullptr; }
    if (staging_) { staging_->Release(); staging_ = nullptr; }
}

bool ReplayBuffer::build_sink(UINT w, UINT h, int fps, int video_kbps, int audio_kbps, bool audio_on, bool hw, bool* hw_used) {
    if (hw_used) *hw_used = hw;
    release_writer();

    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 2);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hw ? TRUE : FALSE);
    attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

    IMFMediaType* vout = make_video_out(w, h, (UINT)fps, video_kbps);
    IMFMediaType* aout = audio_on ? make_audio_out(audio_kbps) : nullptr;

    MemFmp4ByteStream* bs = new MemFmp4ByteStream();
    IMFMediaSink* sink = nullptr;
    HRESULT hr = MFCreateFMPEG4MediaSink(bs, vout, aout, &sink);
    if (SUCCEEDED(hr) && sink) {
        IMFSinkWriter* writer = nullptr;
        hr = MFCreateSinkWriterFromMediaSink(sink, attrs, &writer);
        if (SUCCEEDED(hr) && writer) {
            IMFMediaType* vin = make_video_in(w, h, (UINT)fps);
            IMFMediaType* ain = audio_on ? make_audio_in() : nullptr;
            hr = writer->SetInputMediaType(0, vin, nullptr);
            if (SUCCEEDED(hr) && ain) hr = writer->SetInputMediaType(1, ain, nullptr);
            if (SUCCEEDED(hr)) hr = writer->BeginWriting();
            if (SUCCEEDED(hr)) {
                bs_ = bs; sink_ = sink; writer_ = writer;
                video_stream_ = 0; audio_stream_ = 1;
                D3D11_TEXTURE2D_DESC d{};
                d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
                d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
                d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                dev_->CreateTexture2D(&d, nullptr, &staging_);
                vin->Release(); if (ain) ain->Release();
                vout->Release(); if (aout) aout->Release();
                attrs->Release();
                return true;
            } else { writer->Release(); }
            vin->Release(); if (ain) ain->Release();
        }
        sink->Release();
    }
    bs->Release();
    vout->Release(); if (aout) aout->Release();
    attrs->Release();
    return false;
}

bool ReplayBuffer::start(const AppSettings& s) {
    if (running_) return true;
    width_ = (UINT)(s.canvas_width & ~1); height_ = (UINT)(s.canvas_height & ~1);
    if (width_ < 2) width_ = 2; if (height_ < 2) height_ = 2;
    fps_ = s.fps > 0 ? s.fps : 60;
    video_bitrate_ = s.record_video_bitrate_kbps > 0 ? s.record_video_bitrate_kbps : 8000;
    audio_bitrate_ = s.audio_bitrate_kbps > 0 ? s.audio_bitrate_kbps : 192;
    audio_on_ = s.enable_audio_recording;
    replay_seconds_ = s.replay_buffer_seconds > 0 ? s.replay_buffer_seconds : 30;
    recordings_dir_ = recordings_dir(s);

    bool hw = false;
    if (!build_sink(width_, height_, fps_, video_bitrate_, audio_bitrate_, audio_on_, true, &hw)) {
        std::printf("[replay] hardware sink failed, retrying software\n");
        if (!build_sink(width_, height_, fps_, video_bitrate_, audio_bitrate_, audio_on_, false, &hw)) {
            last_error_ = "replay sink create failed";
            return false;
        }
    }
    if (!staging_) {
        last_error_ = "replay staging create failed";
        release_writer();
        return false;
    }

    { std::lock_guard<std::mutex> lk(mtx_); init_segment_.clear(); ring_.clear(); ring_bytes_ = 0; }
    parse_buf_.clear(); pending_moof_.clear(); pending_moof_off_ = 0; stream_bytes_ = 0;
    { std::lock_guard<std::mutex> lk(fq_mtx_); frame_q_.clear(); audio_q_.clear(); }
    audio_samples_written_ = 0;
    video_t0_ = -1;
    next_capture_ = std::chrono::steady_clock::now();
    start_time_ = std::chrono::steady_clock::now();
    running_ = true;
    try {
        thread_ = std::thread(&ReplayBuffer::writer_loop, this);
    } catch (...) {
        running_ = false;
        release_writer();
        last_error_ = "failed to start replay thread";
        return false;
    }
    std::printf("[replay] buffer started (%ds)\n", replay_seconds_);
    return true;
}

void ReplayBuffer::stop() {
    std::printf("[replay] stop: join\n"); fflush(stdout);
    if (running_.exchange(false) && thread_.joinable()) thread_.join();
    if (save_thread_.joinable()) save_thread_.join();   // 杜绝退出时访问悬空 this
    release_writer();   // 兜底（启动失败/未启动线程时清理部分资源）
    std::printf("[replay] stop: done\n"); fflush(stdout);
}

void ReplayBuffer::capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* tex) {
    if (!running_ || !ctx || !tex || !staging_) return;
    // 尺寸保护：与 sink 输入宽高不符则跳过（防 CopyResource 崩溃）
    D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
    if (td.Width != width_ || td.Height != height_) return;
    // 帧率节拍：限制到 fps_，避免 144Hz 屏狂拷压爆 frame_q_
    auto now = std::chrono::steady_clock::now();
    if (now < next_capture_) return;
    next_capture_ = now + std::chrono::nanoseconds(1000000000LL / fps_);
    if (next_capture_ < now) next_capture_ = now;

    ctx->CopyResource(staging_, tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(staging_, 0, D3D11_MAP_READ, 0, &m))) {
        std::vector<uint8_t> buf((size_t)width_ * height_ * 4);
        const uint8_t* src = (const uint8_t*)m.pData;
        for (UINT r = 0; r < height_; ++r)
            std::memcpy(buf.data() + (size_t)r * width_ * 4, src + (size_t)r * m.RowPitch, (size_t)width_ * 4);
        ctx->Unmap(staging_, 0);
        std::lock_guard<std::mutex> lk(fq_mtx_);
        if (frame_q_.size() < kFrameQCap) frame_q_.push_back(std::move(buf));
    }
}

void ReplayBuffer::push_audio(const float* samples, size_t frames) {
    if (!running_ || !audio_on_ || !samples || frames == 0) return;
    std::vector<int16_t> s16(frames * 2);
    for (size_t i = 0; i < frames * 2; ++i) {
        float v = samples[i];
        if (!(v == v)) v = 0.0f;
        if (v < -1.0f) v = -1.0f; else if (v > 1.0f) v = 1.0f;
        s16[i] = (int16_t)(v * 32767.0f);
    }
    std::lock_guard<std::mutex> lk(fq_mtx_);
    if (audio_q_.size() < kAudioQCap) audio_q_.push_back(std::move(s16));
}

void ReplayBuffer::consume_stream() {
    if (!bs_) return;
    std::vector<uint8_t> chunk = bs_->take_data();
    if (!chunk.empty()) { stream_bytes_ += chunk.size(); parse_buf_.insert(parse_buf_.end(), chunk.begin(), chunk.end()); }
    uint64_t base_stream = stream_bytes_ - parse_buf_.size();   // parse_buf_[0] 的原流偏移

    std::vector<uint8_t> new_init;
    std::deque<Fragment> new_frags;
    size_t off = 0, n = parse_buf_.size();
    while (off + 8 <= n) {
        uint64_t size = rd32(parse_buf_.data() + off);
        uint32_t fourcc = rd32(parse_buf_.data() + off + 4);
        uint64_t hdr = 8;
        if (size == 1) { if (off + 16 > n) break; size = rd64(parse_buf_.data() + off + 8); hdr = 16; }
        else if (size == 0) size = n - off;
        if (size < hdr) break;
        if (off + size > n) break;   // 半截 box：留给下次
        const uint8_t* box = parse_buf_.data() + off;
        if (fourcc == 0x66747970 /*ftyp*/ || fourcc == 0x6D6F6F76 /*moov*/) {
            new_init.insert(new_init.end(), box, box + size);
        } else if (fourcc == 0x6D6F6F66 /*moof*/) {
            pending_moof_.assign(box, box + size);
            pending_moof_off_ = base_stream + off;   // moof 原流偏移
        } else if (fourcc == 0x6D646174 /*mdat*/) {
            Fragment f;
            f.time = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time_).count();
            f.stream_off = pending_moof_off_;
            f.data = std::move(pending_moof_);
            f.data.insert(f.data.end(), box, box + size);
            pending_moof_.clear();
            new_frags.push_back(std::move(f));
        }
        off += (size_t)size;
    }
    if (off > 0) parse_buf_.erase(parse_buf_.begin(), parse_buf_.begin() + off);

    if (!new_init.empty() || !new_frags.empty()) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!new_init.empty()) init_segment_.insert(init_segment_.end(), new_init.begin(), new_init.end());
        for (auto& f : new_frags) { ring_bytes_ += f.data.size(); ring_.push_back(std::move(f)); }
        // 严格按真实时间跨度淘汰队首
        while (ring_.size() > 1 && (ring_.back().time - ring_.front().time) > (double)(replay_seconds_ + 2)) {
            ring_bytes_ -= ring_.front().data.size();
            ring_.pop_front();
        }
        while (ring_.size() > 1 && ring_bytes_ > kMaxRingBytes) {
            ring_bytes_ -= ring_.front().data.size();
            ring_.pop_front();
        }
    }
}

void ReplayBuffer::writer_loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_) {
        bool did = false;
        std::vector<uint8_t> frame;
        { std::lock_guard<std::mutex> lk(fq_mtx_); if (!frame_q_.empty()) { frame = std::move(frame_q_.front()); frame_q_.pop_front(); } }
        if (!frame.empty()) {
            const size_t nv12 = (size_t)width_ * height_ * 3 / 2;
            std::vector<uint8_t> nv(nv12);
            rgba_to_nv12(frame.data(), width_ * 4, width_, height_, nv.data());
            IMFMediaBuffer* buf = nullptr;
            MFCreateMemoryBuffer((DWORD)nv12, &buf);
            BYTE* p = nullptr;
            if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) { std::memcpy(p, nv.data(), nv12); buf->Unlock(); }
            buf->SetCurrentLength((DWORD)nv12);
            IMFSample* smp = nullptr; MFCreateSample(&smp);
            smp->AddBuffer(buf); buf->Release();
            double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time_).count();
            if (video_t0_ < 0) video_t0_ = (LONGLONG)(el * 10000000.0);   // 首帧时间戳从 0 起算
            smp->SetSampleTime((LONGLONG)(el * 10000000.0) - video_t0_);
            smp->SetSampleDuration(10000000LL / fps_);
            HRESULT whr = writer_->WriteSample(video_stream_, smp);
            smp->Release();
            static int werr = 0;
            if (FAILED(whr) && werr++ < 3) { std::printf("[replay] WriteSample(video) failed hr=0x%08X\n", (unsigned)whr); fflush(stdout); }
            did = true;
        }
        std::vector<int16_t> audio;
        { std::lock_guard<std::mutex> lk(fq_mtx_); if (!audio_q_.empty()) { audio = std::move(audio_q_.front()); audio_q_.pop_front(); } }
        if (!audio.empty() && audio_on_) {
            const size_t bytes = audio.size() * sizeof(int16_t);
            IMFMediaBuffer* buf = nullptr;
            MFCreateMemoryBuffer((DWORD)bytes, &buf);
            BYTE* p = nullptr;
            if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) { std::memcpy(p, audio.data(), bytes); buf->Unlock(); }
            buf->SetCurrentLength((DWORD)bytes);
            IMFSample* smp = nullptr; MFCreateSample(&smp);
            smp->AddBuffer(buf); buf->Release();
            size_t af = audio.size() / 2;
            LONGLONG pts = audio_samples_written_ * 10000000LL / 48000;
            smp->SetSampleTime(pts);
            smp->SetSampleDuration((LONGLONG)(af * 10000000LL / 48000));
            writer_->WriteSample(audio_stream_, smp);
            smp->Release();
            audio_samples_written_ += (LONGLONG)af;
            did = true;        }
        consume_stream();
        if (!did) Sleep(1);
    }
    consume_stream();
    // 封口 + 关闭 + 逆序释放（同一已 CoInitialize 线程内完成，杜绝跨套间崩溃）
    if (writer_) { writer_->Finalize(); writer_->Release(); writer_ = nullptr; }
    if (sink_) { sink_->Shutdown(); sink_->Release(); sink_ = nullptr; }
    if (bs_) { bs_->Release(); bs_ = nullptr; }
    if (staging_) { staging_->Release(); staging_ = nullptr; }
    CoUninitialize();
}

void ReplayBuffer::save_replay() {
    if (!running_ || saving_.exchange(true)) return;
    if (save_thread_.joinable()) save_thread_.join();   // 上次保存线程已结束则收尾，禁止 detach

    std::vector<uint8_t> init;
    std::deque<Fragment> frags;
    std::wstring dir;
    { std::lock_guard<std::mutex> lk(mtx_); init = init_segment_; frags = ring_; dir = recordings_dir_; }

    if (init.empty() || frags.empty()) {
        std::printf("[replay] buffer not ready yet\n"); fflush(stdout);
        saving_ = false;
        return;
    }

    save_thread_ = std::thread([this, init = std::move(init), frags = std::move(frags), dir = std::move(dir)]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        // 1) tfdt 重基（每轨首基准归零）
        std::unordered_map<uint32_t, uint64_t> base;
        for (auto& f : frags) collect_track_base(f.data, base);
        for (auto& f : frags) rebias_fragment(f.data, base);

        // 2) 重写 tfhd.base_data_offset 到新文件偏移 + 计算真实时长
        double dur = 0.0;
        if (!frags.empty()) {
            uint64_t new_off = init.size();
            for (auto& f : frags) {
                rewrite_base_data_offset(f.data, new_off, f.stream_off);
                new_off += f.data.size();
            }
            dur = frags.back().time - frags.front().time + 0.3;
            if (dur < 0.1) dur = 0.1;
        }
        patch_mvhd_duration(init, dur);

        SYSTEMTIME st; GetLocalTime(&st);
        wchar_t name[64];
        swprintf_s(name, L"Replay_%04u%02u%02u_%02u%02u%02u.mp4", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::wstring path = dir;
        if (!path.empty()) { CreateDirectoryW(path.c_str(), nullptr); path += L"\\"; }
        path += name;

        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
            size_t total = init.size();
            if (!init.empty()) fwrite(init.data(), 1, init.size(), f);
            for (auto& fr : frags) { fwrite(fr.data.data(), 1, fr.data.size(), f); total += fr.data.size(); }
            fclose(f);
            std::printf("[replay] saved %ls (init=%zu, frags=%zu, total=%zu bytes, dur=%.2fs)\n",
                        path.c_str(), init.size(), frags.size(), total, dur);
            fflush(stdout);
            saved_notice_ = true;
        } else {
            std::printf("[replay] save failed\n"); fflush(stdout);
        }
        saving_ = false;
        CoUninitialize();
    });
}

} // namespace z2z
