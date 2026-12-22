#define NOMINMAX
#include "audio.h"
#include "settings.h"
#include "media_source.h"
#include "browser_source.h"
#include "window_capture.h"
#include "game_capture.h"
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <audioclientactivationparams.h>
#include <cmath>
#include <algorithm>
#include <cstdio>

namespace z2z {

using namespace DirectX;

static const CLSID kCLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};

// 目标格式：48kHz / 2ch / float32
static WAVEFORMATEXTENSIBLE make_wave_format() {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = 48000;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = 8;            // 2ch * 4 bytes
    wf.Format.nAvgBytesPerSec = 48000 * 8;
    wf.Format.cbSize = 22;
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = 0x3;               // SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

std::vector<AudioDeviceInfo> enum_audio_devices(bool loopback) {
    std::vector<AudioDeviceInfo> out;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en))) return out;
    IMMDeviceCollection* coll = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(loopback ? eRender : eCapture, DEVICE_STATE_ACTIVE, &coll))) {
        UINT n = 0;
        coll->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            if (SUCCEEDED(coll->Item(i, &dev))) {
                LPWSTR id = nullptr;
                dev->GetId(&id);
                std::string name;
                IPropertyStore* ps = nullptr;
                if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
                        name = utf8_from_wide(pv.pwszVal);
                    PropVariantClear(&pv);
                    ps->Release();
                }
                AudioDeviceInfo info;
                info.id = utf8_from_wide(id ? id : L"");
                info.name = name;
                out.push_back(std::move(info));
                if (id) CoTaskMemFree(id);
                dev->Release();
            }
        }
        coll->Release();
    }
    en->Release();
    return out;
}

// ---- WasapiAudioCapture ----

bool WasapiAudioCapture::init(bool loopback, const std::string& device_id) {
    shutdown();

    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en))) return false;
    IMMDevice* dev = nullptr;
    if (!device_id.empty()) {
        IMMDeviceCollection* coll = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(loopback ? eRender : eCapture, DEVICE_STATE_ACTIVE, &coll))) {
            UINT n = 0;
            coll->GetCount(&n);
            for (UINT i = 0; i < n && !dev; ++i) {
                IMMDevice* d = nullptr;
                if (SUCCEEDED(coll->Item(i, &d))) {
                    LPWSTR id = nullptr;
                    d->GetId(&id);
                    if (id && utf8_from_wide(id) == device_id) dev = d; else d->Release();
                    if (id) CoTaskMemFree(id);
                }
            }
            coll->Release();
        }
    }
    if (!dev) en->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &dev);
    en->Release();
    if (!dev) return false;

    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client_))) {
        dev->Release(); return false;
    }

    WAVEFORMATEXTENSIBLE wf = make_wave_format();
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (loopback) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100000, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
        std::printf("[audio] IAudioClient::Initialize failed 0x%08X\n", (unsigned)hr);
        client_->Release(); client_ = nullptr; dev->Release(); return false;
    }
    if (FAILED(client_->GetService(__uuidof(IAudioCaptureClient), (void**)&cap_))) {
        client_->Release(); client_ = nullptr; dev->Release(); return false;
    }
    client_->Start();
    dev->Release();

    ring_.resize(kRingFloats);
    head_ = count_ = 0;
    running_ = true;
    thread_ = std::thread(&WasapiAudioCapture::loop, this);
    return true;
}

void WasapiAudioCapture::shutdown() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    if (client_) { client_->Stop(); }
    if (cap_) { cap_->Release(); cap_ = nullptr; }
    if (client_) { client_->Release(); client_ = nullptr; }
}

void WasapiAudioCapture::loop() {
    while (running_) {
        UINT32 packet_frames = 0;
        while (SUCCEEDED(cap_->GetNextPacketSize(&packet_frames)) && packet_frames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            HRESULT hr = cap_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (SUCCEEDED(hr) && data && frames > 0) {
                {
                    std::lock_guard<std::mutex> lk(mtx_);
                    size_t cap = ring_.size();
                    const float* src = (const float*)data;
                    size_t n = (size_t)frames * 2;
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                        for (size_t i = 0; i < n; ++i) {
                            size_t w = (head_ + count_) % cap;
                            ring_[w] = 0.0f;
                            if (count_ < cap) count_++; else head_ = (head_ + 1) % cap;
                        }
                    } else {
                        for (size_t i = 0; i < n; ++i) {
                            size_t w = (head_ + count_) % cap;
                            ring_[w] = src[i];
                            if (count_ < cap) count_++; else head_ = (head_ + 1) % cap;
                        }
                    }
                }
                cap_->ReleaseBuffer(frames);
            } else {
                break;
            }
        }
        Sleep(1);
    }
}

void WasapiAudioCapture::read(float* dst, size_t frames) {
    std::lock_guard<std::mutex> lk(mtx_);
    size_t need = frames * 2;
    size_t got = need < count_ ? need : count_;
    size_t cap = ring_.size();
    for (size_t i = 0; i < got; ++i) dst[i] = ring_[(head_ + i) % cap];
    head_ = (head_ + got) % cap;
    count_ -= got;
    for (size_t i = got; i < need; ++i) dst[i] = 0.0f;
}

// ---- ProcessLoopbackCapture ----

// 激活完成回调：聚合自由线程封送器（Free-Threaded Marshaler）实现跨公寓敏捷（IAgileObject 语义）
struct ProcessLoopbackActivationHandler : IActivateAudioInterfaceCompletionHandler {
    ProcessLoopbackActivationHandler() { CoCreateFreeThreadedMarshaler(this, &marshaler_); }
    ~ProcessLoopbackActivationHandler() { if (marshaler_) marshaler_->Release(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IActivateAudioInterfaceCompletionHandler) ||
            riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef(); return S_OK;
        }
        if (marshaler_) return marshaler_->QueryInterface(riid, ppv);
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT hr = S_OK, hrAct = S_OK;
        IUnknown* unk = nullptr;
        if (op) {
            hr = op->GetActivateResult(&hrAct, &unk);
            if (SUCCEEDED(hr) && SUCCEEDED(hrAct) && unk) {
                unk->QueryInterface(__uuidof(IAudioClient), (void**)&client);
                unk->Release();
            }
        }
        done.store(true);
        return S_OK;
    }

    LONG ref_ = 1;
    IUnknown* marshaler_ = nullptr;
    IAudioClient* client = nullptr;
    std::atomic<bool> done{false};
};

bool ProcessLoopbackCapture::init(DWORD pid) {
    shutdown();
    pid_ = pid;
    failed_ = false;
    ring_.resize(kRingFloats);
    head_ = count_ = 0;
    running_ = true;
    thread_ = std::thread(&ProcessLoopbackCapture::loop, this);
    return true;
}

void ProcessLoopbackCapture::shutdown() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    if (client_) { client_->Stop(); }
    if (cap_) { cap_->Release(); cap_ = nullptr; }
    if (client_) { client_->Release(); client_ = nullptr; }
}

void ProcessLoopbackCapture::loop() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid_;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT activateParams{};
    activateParams.vt = VT_BLOB;
    activateParams.blob.cbSize = sizeof(params);
    activateParams.blob.pBlobData = (BYTE*)&params;

    auto* handler = new ProcessLoopbackActivationHandler();   // ref=1（我方持有）
    IActivateAudioInterfaceAsyncOperation* asyncOp = nullptr;
    hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                     &activateParams, handler, &asyncOp);
    if (FAILED(hr)) {
        std::printf("[audio] ProcessLoopback ActivateAudioInterfaceAsync failed 0x%08X\n", (unsigned)hr);
        handler->Release();
        failed_ = true; running_ = false; CoUninitialize(); return;
    }

    // 等待异步激活完成（后台线程内，最多 5s，绝不阻塞 UI/渲染线程）
    for (int i = 0; i < 100 && running_ && !handler->done.load(); ++i) Sleep(50);
    if (!handler->done.load() || !handler->client) {
        std::printf("[audio] ProcessLoopback activation timeout/unsupported\n");
        handler->Release();
        if (asyncOp) asyncOp->Release();
        failed_ = true; running_ = false; CoUninitialize(); return;
    }
    if (asyncOp) asyncOp->Release();
    client_ = handler->client;
    handler->Release();   // 释放我方引用（client 已取走）

    // 严禁 GetMixFormat（Process Loopback 返回 E_NOTIMPL）：直接构造目标格式
    WAVEFORMATEXTENSIBLE wf = make_wave_format();
    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100000, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
        std::printf("[audio] ProcessLoopback Initialize failed 0x%08X\n", (unsigned)hr);
        client_->Release(); client_ = nullptr; failed_ = true; running_ = false; CoUninitialize(); return;
    }
    if (FAILED(client_->GetService(__uuidof(IAudioCaptureClient), (void**)&cap_))) {
        client_->Release(); client_ = nullptr; failed_ = true; running_ = false; CoUninitialize(); return;
    }
    client_->Start();

    while (running_) {
        UINT32 packet_frames = 0;
        while (SUCCEEDED(cap_->GetNextPacketSize(&packet_frames)) && packet_frames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD f = 0;
            HRESULT h2 = cap_->GetBuffer(&data, &frames, &f, nullptr, nullptr);
            if (SUCCEEDED(h2) && data && frames > 0) {
                {
                    std::lock_guard<std::mutex> lk(mtx_);
                    size_t cap = ring_.size();
                    const float* srcf = (const float*)data;
                    size_t n = (size_t)frames * 2;
                    if (f & AUDCLNT_BUFFERFLAGS_SILENT) {
                        for (size_t i = 0; i < n; ++i) {
                            size_t w = (head_ + count_) % cap;
                            ring_[w] = 0.0f;
                            if (count_ < cap) count_++; else head_ = (head_ + 1) % cap;
                        }
                    } else {
                        for (size_t i = 0; i < n; ++i) {
                            size_t w = (head_ + count_) % cap;
                            ring_[w] = srcf[i];
                            if (count_ < cap) count_++; else head_ = (head_ + 1) % cap;
                        }
                    }
                }
                cap_->ReleaseBuffer(frames);
            } else break;
        }
        Sleep(1);
    }
    CoUninitialize();
}

void ProcessLoopbackCapture::read(float* dst, size_t frames) {
    std::lock_guard<std::mutex> lk(mtx_);
    size_t need = frames * 2;
    size_t got = need < count_ ? need : count_;
    size_t cap = ring_.size();
    for (size_t i = 0; i < got; ++i) dst[i] = ring_[(head_ + i) % cap];
    head_ = (head_ + got) % cap;
    count_ -= got;
    for (size_t i = got; i < need; ++i) dst[i] = 0.0f;
}

// ---- AudioMixer ----

WasapiAudioCapture* AudioMixer::capture_for(AudioCaptureKind kind, const std::string& device_id) {
    auto key = std::make_pair((int)kind, device_id);
    auto it = captures_.find(key);
    if (it != captures_.end()) return it->second.get();
    auto cap = std::make_unique<WasapiAudioCapture>();
    if (!cap->init(kind == AudioCaptureKind::DesktopLoopback, device_id)) return nullptr;
    auto* raw = cap.get();
    captures_.emplace(key, std::move(cap));
    return raw;
}

ProcessLoopbackCapture* AudioMixer::process_capture_for(DWORD pid) {
    auto it = process_captures_.find(pid);
    if (it != process_captures_.end()) return it->second.get();
    auto cap = std::make_unique<ProcessLoopbackCapture>();
    cap->init(pid);   // 异步激活，失败也不崩溃
    auto* raw = cap.get();
    process_captures_.emplace(pid, std::move(cap));
    return raw;
}

void AudioMixer::process_layer_effects(const Layer* l, float* interleaved, size_t frames) {
    // 音频线程：按效果栈顺序串行执行（无锁、无 heap 分配、无 ImGui）
    for (auto& fx : l->effects) {
        if (!fx.enabled) continue;
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (!h) continue;
        auto& st = dsp_states_[fx.instance_id];
        h->process_audio(fx, interleaved, (int)frames, 48000, st);
    }
}

void AudioMixer::mix(const Scene* scene, const SceneCollection* collection,
                     const ScreenToWorldZ0& z0, size_t frames, float* dst,
                     std::vector<std::pair<float, float>>* levels) {
    for (size_t i = 0; i < frames * 2; ++i) dst[i] = 0.0f;
    if (levels) levels->clear();
    if (!scene) return;
    mix_into(scene, collection, z0, frames, dst, levels, 0);

    for (size_t i = 0; i < frames * 2; ++i) {
        float v = dst[i];
        if (v > 1.0f) v = 1.0f;
        else if (v < -1.0f) v = -1.0f;
        dst[i] = v;
    }
}

void AudioMixer::mix_into(const Scene* scene, const SceneCollection* collection,
                          const ScreenToWorldZ0& z0, size_t frames, float* dst,
                          std::vector<std::pair<float, float>>* levels, int depth) {
    if (!scene) return;

    XMVECTOR cam_pos = scene->camera.world_position(scene, z0);
    XMVECTOR cam_tgt = scene->camera.world_target(scene, z0);
    XMVECTOR forward = XMVector3Normalize(cam_tgt - cam_pos);
    XMVECTOR up = scene->camera.world_up(scene, z0);
    XMVECTOR right = XMVector3Normalize(XMVector3Cross(up, forward));

    std::vector<float> src(frames * 2);
    for (auto& l : scene->layers()) {
        // 嵌套合成图层：递归混入子场景音频（3D 时按该图层空间增益叠加）
        if (l->is_comp) {
            if (!l->visible) continue;
            if (depth >= kMaxNestDepth || !collection || l->nested_scene_id == 0) continue;
            const Scene* target = collection->find_scene(l->nested_scene_id);
            if (!target || target->width <= 0 || target->height <= 0) continue;
            std::vector<float> child(frames * 2, 0.0f);
            ScreenToWorldZ0 z0c = reference_z0((float)target->width, (float)target->height);
            mix_into(target, collection, z0c, frames, child.data(), levels, depth + 1);
            if (!l->is_3d) {
                for (size_t i = 0; i < frames * 2; ++i) dst[i] += child[i];
            } else {
                float lg = 0.0f, rg = 0.0f;
                spatial_gain(l.get(), scene, z0, &lg, &rg);
                for (size_t i = 0; i < frames; ++i) {
                    float mono = (child[i * 2] + child[i * 2 + 1]) * 0.5f;
                    dst[i * 2] += mono * lg;
                    dst[i * 2 + 1] += mono * rg;
                }
            }
            continue;
        }

        // 媒体源图层：自带音轨时接入混音（始终消费缓冲，防止满载卡死解码；仅非静音时混入）
        if (l->is_media) {
            auto* ms = dynamic_cast<MediaSource*>(l->source.get());
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && ms && ms->have_audio()) {
                ms->read_audio(src.data(), frames);   // 静音也消费，防止环形缓冲满载
                if (!l->media_props.muted) {
                    float vol = l->media_props.volume;
                    for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;   // 音量
                    process_layer_effects(l.get(), src.data(), frames);      // 音频效果栈
                    if (!l->is_3d) {
                        for (size_t i = 0; i < frames; ++i) {
                            float sL = src[i * 2], sR = src[i * 2 + 1];
                            dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                            peakL = std::max(peakL, std::fabs(sL));
                            peakR = std::max(peakR, std::fabs(sR));
                        }
                    } else {
                        float lg = 0.0f, rg = 0.0f;
                        spatial_gain(l.get(), scene, z0, &lg, &rg);
                        for (size_t i = 0; i < frames; ++i) {
                            float mono = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
                            float sL = mono * lg, sR = mono * rg;
                            dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                            peakL = std::max(peakL, std::fabs(sL));
                            peakR = std::max(peakR, std::fabs(sR));
                        }
                    }
                }
            }
            // 依据本帧实际混入量更新电平表（音量/静音/暂停/3D 衰减实时反映并平滑归零）
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        // 浏览器源图层：control_audio 时接入混音（始终消费缓冲防堵管道；仅非静音时混入）
        if (l->is_browser) {
            auto* bs = dynamic_cast<BrowserSource*>(l->source.get());
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && bs && l->browser_props.control_audio) {
                bs->read_audio(src.data(), frames);
                if (!l->browser_props.muted) {
                    float vol = l->browser_props.volume;
                    for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;   // 音量
                    process_layer_effects(l.get(), src.data(), frames);      // 音频效果栈
                    if (!l->is_3d) {
                        for (size_t i = 0; i < frames; ++i) {
                            float sL = src[i * 2], sR = src[i * 2 + 1];
                            dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                            peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                        }
                    } else {
                        float lg = 0.0f, rg = 0.0f;
                        spatial_gain(l.get(), scene, z0, &lg, &rg);
                        for (size_t i = 0; i < frames; ++i) {
                            float mono = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
                            float sL = mono * lg, sR = mono * rg;
                            dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                            peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                        }
                    }
                }
            }
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        // 窗口/游戏采集图层：开启「采集该进程音频」时接入进程环回（实时 HWND→PID + 热切换）
        if ((l->is_window || l->is_game) && l->has_audio()) {
            DWORD pid = 0;
            if (auto* ws = dynamic_cast<WindowCaptureSource*>(l->source.get())) pid = ws->target_pid();
            else if (auto* gs = dynamic_cast<GameCaptureSource*>(l->source.get())) pid = gs->target_pid();
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && !l->audio_muted && pid) {
                ProcessLoopbackCapture* pcap = process_capture_for(pid);
                if (pcap) pcap->read(src.data(), frames); else std::fill(src.begin(), src.end(), 0.0f);
                float vol = l->audio_volume;
                for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;   // 音量
                process_layer_effects(l.get(), src.data(), frames);      // 音频效果栈
                if (!l->is_3d) {
                    for (size_t i = 0; i < frames; ++i) {
                        float sL = src[i * 2], sR = src[i * 2 + 1];
                        dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                        peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                    }
                } else {
                    float lg = 0.0f, rg = 0.0f;
                    spatial_gain(l.get(), scene, z0, &lg, &rg);
                    for (size_t i = 0; i < frames; ++i) {
                        float mono = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
                        float sL = mono * lg, sR = mono * rg;
                        dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                        peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                    }
                }
            }
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        if (!l->is_audio) continue;
        float peakL = 0.0f, peakR = 0.0f;

        if (l->visible && !l->audio_muted) {
            if (l->audio_kind == AudioCaptureKind::ProcessLoopback) {
                DWORD pid = (DWORD)std::atoi(l->audio_device_id.c_str());
                ProcessLoopbackCapture* pcap = process_capture_for(pid);
                if (pcap) pcap->read(src.data(), frames); else std::fill(src.begin(), src.end(), 0.0f);
            } else {
                WasapiAudioCapture* cap = capture_for(l->audio_kind, l->audio_device_id);
                if (cap) cap->read(src.data(), frames); else std::fill(src.begin(), src.end(), 0.0f);
            }
            float vol = l->audio_volume;
            for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;   // 音量
            process_layer_effects(l.get(), src.data(), frames);      // 音频效果栈

            if (!l->is_3d) {
                for (size_t i = 0; i < frames; ++i) {
                    float sL = src[i * 2], sR = src[i * 2 + 1];
                    dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                    peakL = std::max(peakL, std::fabs(sL));
                    peakR = std::max(peakR, std::fabs(sR));
                }
            } else {
                XMVECTOR spos = l->geometry_center_with_parent(scene, z0);
                XMVECTOR delta = spos - cam_pos;
                float dist = XMVectorGetX(XMVector3Length(delta));
                float gain = (dist <= l->audio_ref_dist) ? 1.0f : (l->audio_ref_dist / dist);
                if (dist >= l->audio_max_dist) gain = 0.0f;
                XMVECTOR dir = XMVector3Normalize(delta);
                float pan = XMVectorGetX(XMVector3Dot(dir, right));
                if (pan < -1.0f) pan = -1.0f;
                if (pan > 1.0f) pan = 1.0f;
                float angle = (pan + 1.0f) * (3.14159265f / 4.0f);
                float lg = std::cosf(angle) * gain;
                float rg = std::sinf(angle) * gain;
                for (size_t i = 0; i < frames; ++i) {
                    float mono = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
                    float sL = mono * lg, sR = mono * rg;
                    dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                    peakL = std::max(peakL, std::fabs(sL));
                    peakR = std::max(peakR, std::fabs(sR));
                }
            }
        }

        // 始终记录峰值并做平滑衰减（静音/不可见层自然衰减到 0）
        auto& p = levels_[l->id];
        p.first  = std::max(peakL, p.first * 0.85f);
        p.second = std::max(peakR, p.second * 0.85f);
        if (levels) levels->push_back({p.first, p.second});
    }
}

void AudioMixer::spatial_gain(const Layer* l, const Scene* scene, const ScreenToWorldZ0& z0,
                              float* lg, float* rg) {
    *lg = 0.0f; *rg = 0.0f;
    if (!l || !scene) return;
    XMVECTOR cam_pos = scene->camera.world_position(scene, z0);
    XMVECTOR cam_tgt = scene->camera.world_target(scene, z0);
    XMVECTOR forward = XMVector3Normalize(cam_tgt - cam_pos);
    XMVECTOR up = scene->camera.world_up(scene, z0);
    XMVECTOR right = XMVector3Normalize(XMVector3Cross(up, forward));
    XMVECTOR spos = l->geometry_center_with_parent(scene, z0);
    XMVECTOR delta = spos - cam_pos;
    float dist = XMVectorGetX(XMVector3Length(delta));
    float gain = (dist <= l->audio_ref_dist) ? 1.0f : (l->audio_ref_dist / dist);
    if (dist >= l->audio_max_dist) gain = 0.0f;
    XMVECTOR dir = XMVector3Normalize(delta);
    float pan = XMVectorGetX(XMVector3Dot(dir, right));
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    float angle = (pan + 1.0f) * (3.14159265f / 4.0f);
    *lg = std::cosf(angle) * gain;
    *rg = std::sinf(angle) * gain;
}

} // namespace z2z
