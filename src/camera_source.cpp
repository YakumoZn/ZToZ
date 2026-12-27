// Z2z v0.4.2 —— 实体摄像头源实现。
// IMFSourceReader 后台采集线程：RGB32 视频处理（系统自动解码 MJPEG/YUY2/NV12）；
// 负 stride 自底向上翻转、Alpha=0xFF 强制置位、水平镜像 CPU 按行翻转；
// 渲染线程在 begin_read 内上传 dirty 帧，无需 compositor 改动。
#include "camera_source.h"
#include "settings.h"
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <unordered_set>

namespace z2z {

namespace {

std::atomic<int> g_mf_refcount{0};

void mf_startup() { if (g_mf_refcount.fetch_add(1) == 0) MFStartup(MF_VERSION); }
void mf_shutdown() { if (g_mf_refcount.fetch_sub(1) == 1) MFShutdown(); }

// 是否命中摄像头常用原生格式（用于模式枚举去重过滤）
bool is_camera_subtype(const GUID& g) {
    return g == MFVideoFormat_YUY2 || g == MFVideoFormat_MJPG || g == MFVideoFormat_NV12;
}

void wait_or_stop(std::atomic<bool>& running, DWORD ms) {
    for (DWORD waited = 0; waited < ms && running.load(); waited += 50) Sleep(50);
}

} // namespace

std::vector<CameraDevice> CameraSource::enumerate_devices() {
    std::vector<CameraDevice> out;
    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr;
    UINT32 count = 0;
    if (SUCCEEDED(MFEnumDeviceSources(attrs, &devs, &count))) {
        for (UINT32 i = 0; i < count; ++i) {
            CameraDevice d;
            WCHAR* link = nullptr; UINT32 link_len = 0;
            if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &link_len)) && link) {
                d.symbolic_link = utf8_from_wide(link);
                CoTaskMemFree(link);
            }
            WCHAR* name = nullptr; UINT32 name_len = 0;
            if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &name_len)) && name) {
                d.friendly_name = utf8_from_wide(name);
                CoTaskMemFree(name);
            }
            if (!d.symbolic_link.empty()) out.push_back(std::move(d));
            devs[i]->Release();
        }
        CoTaskMemFree(devs);
    }
    attrs->Release();
    return out;
}

std::vector<CameraMode> CameraSource::enumerate_modes(const std::string& symbolic_link) {
    std::vector<CameraMode> out;
    if (symbolic_link.empty()) return out;
    mf_startup();

    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 2);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    attrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wide_from_utf8(symbolic_link).c_str());
    IMFMediaSource* src = nullptr;
    if (SUCCEEDED(MFCreateDeviceSource(attrs, &src)) && src) {
        IMFSourceReader* reader = nullptr;
        if (SUCCEEDED(MFCreateSourceReaderFromMediaSource(src, nullptr, &reader)) && reader) {
            std::unordered_set<uint64_t> seen;
            for (DWORD i = 0; ; ++i) {
                IMFMediaType* mt = nullptr;
                if (FAILED(reader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &mt)) || !mt) break;
                GUID sub{};
                UINT64 fs = 0, fr = 0;
                mt->GetGUID(MF_MT_SUBTYPE, &sub);
                MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, (UINT32*)&fs, (UINT32*)&fr);
                UINT32 num = 0, den = 0;
                MFGetAttributeRatio(mt, MF_MT_FRAME_RATE, &num, &den);
                int w = (int)(fs >> 32), h = (int)(fs & 0xFFFFFFFFu);
                int fps = den ? (int)((double)num / den + 0.5) : 0;
                if (is_camera_subtype(sub) && w > 0 && h > 0 && fps > 0) {
                    uint64_t key = ((uint64_t)w << 32) | ((uint64_t)h << 12) | (uint64_t)fps;
                    if (seen.insert(key).second) out.push_back({ w, h, fps });
                }
                mt->Release();
            }
            reader->Release();
        }
        src->Shutdown();
        src->Release();
    }
    attrs->Release();
    mf_shutdown();
    // 排序：先按分辨率降序，再按 fps 降序
    std::sort(out.begin(), out.end(), [](const CameraMode& a, const CameraMode& b) {
        int pa = a.width * a.height, pb = b.width * b.height;
        if (pa != pb) return pa > pb;
        return a.fps > b.fps;
    });
    return out;
}

bool CameraSource::init(ID3D11Device* dev, const CameraProps& props) {
    shutdown();
    dev_ = dev;
    ctx_ = nullptr;
    dev_->GetImmediateContext(&ctx_);
    props_ = props;
    mf_startup();
    running_ = true;
    status_ = CameraStatus::Connecting;
    thread_ = std::thread(&CameraSource::thread_loop, this);
    return true;
}

void CameraSource::shutdown() {
    running_ = false;
    reopen_requested_ = false;
    if (thread_.joinable()) thread_.join();
    release_device();
    if (texture_) { texture_->Release(); texture_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    if (ctx_) { ctx_->Release(); ctx_ = nullptr; }
    tex_w_ = tex_h_ = 0;
    mf_shutdown();
    dev_ = nullptr;
}

void CameraSource::apply_props(const CameraProps& p) {
    const bool device_changed = (p.symbolic_link != props_.symbolic_link);
    const bool mode_changed = (p.width != props_.width || p.height != props_.height || p.fps != props_.fps);
    props_ = p;
    if (device_changed || mode_changed) reopen_requested_ = true;
    // mirror 只影响后续帧拷贝，无需重开设备
}

void CameraSource::reopen() { reopen_requested_ = true; }

bool CameraSource::open_device(const std::string& symlink, int w, int h, int fps) {
    release_device();

    // 原 symbolic_link 优先；设备重插后链接变化或从未指定链接时，按上次枚举索引回退。
    auto devs = enumerate_devices();
    int found = -1;
    for (int i = 0; i < (int)devs.size(); ++i) {
        if (devs[i].symbolic_link == symlink) { found = i; break; }
    }
    if (found >= 0) device_index_ = found;
    std::string use_link = symlink;
    if (use_link.empty() || found < 0) {
        if (!devs.empty()) {
            if (device_index_ < 0 || device_index_ >= (int)devs.size()) device_index_ = 0;
            use_link = devs[device_index_].symbolic_link;
        }
    }
    if (use_link.empty()) { status_ = CameraStatus::NoDevice; return false; }

    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 2);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    attrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wide_from_utf8(use_link).c_str());
    IMFMediaSource* src = nullptr;
    HRESULT hr = MFCreateDeviceSource(attrs, &src);
    attrs->Release();
    if (FAILED(hr) || !src) { status_ = CameraStatus::NoDevice; return false; }

    IMFAttributes* rattr = nullptr;
    MFCreateAttributes(&rattr, 1);
    rattr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    hr = MFCreateSourceReaderFromMediaSource(src, rattr, &reader_);
    rattr->Release();
    src->Release();
    if (FAILED(hr) || !reader_) { status_ = CameraStatus::InUse; return false; }

    IMFMediaType* mt = nullptr;
    MFCreateMediaType(&mt);
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, (UINT)w, (UINT)h);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, (UINT)fps, 1);
    hr = reader_->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
    mt->Release();
    if (FAILED(hr)) {
        release_device();
        status_ = CameraStatus::InUse;
        return false;
    }
    status_ = CameraStatus::Running;
    return true;
}

void CameraSource::release_device() {
    if (reader_) {
        // 先释放 reader（释放 IMFMediaSource 引用），再 Shutdown 熄灭摄像头灯
        IMFMediaSource* src = nullptr;
        if (SUCCEEDED(reader_->GetServiceForStream((DWORD)MF_SOURCE_READER_MEDIASOURCE, GUID_NULL, IID_PPV_ARGS(&src))) && src) {
            reader_->Release();
            reader_ = nullptr;
            src->Shutdown();
            src->Release();
        } else {
            reader_->Release();
            reader_ = nullptr;
        }
    }
}

void CameraSource::thread_loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_) {
        if (reopen_requested_.exchange(false)) release_device();

        if (!reader_) {
            status_ = CameraStatus::Connecting;
            if (!open_device(props_.symbolic_link, props_.width, props_.height, props_.fps)) {
                wait_or_stop(running_, 1500);   // 重连退避（占用/断开时持续探测）
                continue;
            }
        }

        DWORD flags = 0;
        IMFSample* sample = nullptr;
        HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr)) {
            if (sample) sample->Release();
            sample = nullptr;
            release_device();
            status_ = (hr == E_ACCESSDENIED) ? CameraStatus::InUse : CameraStatus::Disconnected;
            wait_or_stop(running_, 1500);
            continue;
        }
        if (flags & MF_SOURCE_READERF_ERROR) {
            if (sample) sample->Release();
            sample = nullptr;
            release_device();
            status_ = CameraStatus::Disconnected;
            wait_or_stop(running_, 1500);
            continue;
        }
        if (sample) {
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* data = nullptr; DWORD cur = 0, max = 0;
                if (SUCCEEDED(buf->Lock(&data, &max, &cur))) {
                    // 读 stride（可能为负）
                    int stride = 0;
                    IMFMediaType* cmt = nullptr;
                    if (SUCCEEDED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cmt)) && cmt) {
                        UINT32 s = 0;
                        if (SUCCEEDED(cmt->GetUINT32(MF_MT_DEFAULT_STRIDE, &s))) stride = (int)s;
                        cmt->Release();
                    }
                    int abs_stride = stride < 0 ? -stride : stride;
                    if (abs_stride == 0) abs_stride = props_.width * 4;

                    std::vector<uint32_t> pixels((size_t)props_.width * props_.height);
                    for (int row = 0; row < props_.height; ++row) {
                        const uint32_t* src = (const uint32_t*)((stride < 0)
                            ? (data + (size_t)(props_.height - 1 - row) * abs_stride)
                            : (data + (size_t)row * abs_stride));
                        uint32_t* dst = pixels.data() + (size_t)row * props_.width;
                        if (props_.mirror_x) {
                            for (int col = 0; col < props_.width; ++col)
                                dst[col] = src[props_.width - 1 - col] | 0xFF000000u;   // 镜像 + Alpha=0xFF
                        } else {
                            for (int col = 0; col < props_.width; ++col)
                                dst[col] = src[col] | 0xFF000000u;                      // Alpha=0xFF
                        }
                    }
                    buf->Unlock();

                    {
                        std::lock_guard<std::mutex> lk(frame_mtx_);
                        latest_ = std::move(pixels);
                        latest_w_ = props_.width; latest_h_ = props_.height;
                    }
                    dirty_ = true;
                }
                buf->Release();
            }
            sample->Release();
        }
    }
    release_device();
    CoUninitialize();
}

HRESULT CameraSource::begin_read(ID3D11ShaderResourceView*& srv) {
    // 上传 dirty 帧（渲染线程）
    if (dirty_.exchange(false)) {
        std::vector<uint32_t> px;
        int w = 0, h = 0;
        {
            std::lock_guard<std::mutex> lk(frame_mtx_);
            px = latest_;
            w = latest_w_; h = latest_h_;
        }
        if (w > 0 && h > 0 && ctx_) {
            std::lock_guard<std::mutex> lk(tex_mtx_);
            if (!tex_ || tex_w_ != w || tex_h_ != h) {
                if (texture_) { texture_->Release(); texture_ = nullptr; }
                if (tex_) { tex_->Release(); tex_ = nullptr; }
                D3D11_TEXTURE2D_DESC td{};
                td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DYNAMIC;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (dev_ && SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &tex_)))
                    dev_->CreateShaderResourceView(tex_, nullptr, &texture_);
                tex_w_ = w; tex_h_ = h;
            }
            if (tex_) {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (SUCCEEDED(ctx_->Map(tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    for (int row = 0; row < h; ++row)
                        std::memcpy((BYTE*)m.pData + (size_t)row * m.RowPitch,
                                    px.data() + (size_t)row * w, (size_t)w * 4);
                    ctx_->Unmap(tex_, 0);
                }
            }
        }
    }
    std::lock_guard<std::mutex> lk(tex_mtx_);
    if (!texture_) return E_FAIL;
    srv = texture_;
    return S_OK;
}

} // namespace z2z
