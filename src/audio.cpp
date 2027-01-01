#define NOMINMAX
#include "audio.h"
#include "plugin_manager.h"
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

static bool process_is_alive(DWORD pid) {
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
}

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
    loopback_ = loopback;
    device_id_ = device_id;
    ring_.resize(kRingFloats);
    head_ = count_ = 0;
    running_ = true;
    thread_ = std::thread(&WasapiAudioCapture::loop, this);
    return true;
}

bool WasapiAudioCapture::open_client() {
    release_client();

    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en))) return false;
    IMMDevice* dev = nullptr;
    if (!device_id_.empty()) {
        IMMDeviceCollection* coll = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(loopback_ ? eRender : eCapture, DEVICE_STATE_ACTIVE, &coll))) {
            UINT n = 0;
            coll->GetCount(&n);
            for (UINT i = 0; i < n && !dev; ++i) {
                IMMDevice* d = nullptr;
                if (SUCCEEDED(coll->Item(i, &d))) {
                    LPWSTR id = nullptr;
                    d->GetId(&id);
                    if (id && utf8_from_wide(id) == device_id_) dev = d; else d->Release();
                    if (id) CoTaskMemFree(id);
                }
            }
            coll->Release();
        }
    }
    if (!dev && device_id_.empty())
        en->GetDefaultAudioEndpoint(loopback_ ? eRender : eCapture, eConsole, &dev);
    en->Release();
    if (!dev) return false;

    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client_))) {
        dev->Release();
        return false;
    }

    WAVEFORMATEXTENSIBLE wf = make_wave_format();
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (loopback_) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100000, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
        release_client();
        dev->Release();
        return false;
    }
    if (FAILED(client_->GetService(__uuidof(IAudioCaptureClient), (void**)&cap_))) {
        release_client();
        dev->Release();
        return false;
    }
    dev->Release();
    if (FAILED(client_->Start())) {
        release_client();
        return false;
    }
    return true;
}

void WasapiAudioCapture::shutdown() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    release_client();
}

void WasapiAudioCapture::release_client() {
    if (client_) client_->Stop();
    if (cap_) { cap_->Release(); cap_ = nullptr; }
    if (client_) { client_->Release(); client_ = nullptr; }
}

void WasapiAudioCapture::wait_retry(DWORD ms) {
    for (DWORD waited = 0; waited < ms && running_.load(); waited += 50) Sleep(50);
}

void WasapiAudioCapture::loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ever_opened = false;
    bool waiting_reconnect = false;
    while (running_) {
        if (!client_ || !cap_) {
            if (!open_client()) {
                wait_retry(ever_opened ? 1000 : 2000);
                continue;
            }
            if (waiting_reconnect) {
                std::printf("[audio] WASAPI capture reconnected\n");
                fflush(stdout);
                waiting_reconnect = false;
            }
            ever_opened = true;
        }

        UINT32 packet_frames = 0;
        HRESULT hr = cap_->GetNextPacketSize(&packet_frames);
        if (FAILED(hr)) {
            if (ever_opened) {
                std::printf("[audio] WASAPI device lost hr=0x%08X, reconnecting\n", (unsigned)hr);
                fflush(stdout);
                waiting_reconnect = true;
            }
            release_client();
            wait_retry(1000);
            continue;
        }

        bool lost = false;
        while (packet_frames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = cap_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (FAILED(hr)) { lost = true; break; }
            if (data && frames > 0) {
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
            }
            cap_->ReleaseBuffer(frames);
            hr = cap_->GetNextPacketSize(&packet_frames);
            if (FAILED(hr)) { lost = true; break; }
        }
        if (lost) {
            if (ever_opened) {
                std::printf("[audio] WASAPI device lost hr=0x%08X, reconnecting\n", (unsigned)hr);
                fflush(stdout);
                waiting_reconnect = true;
            }
            release_client();
            wait_retry(1000);
            continue;
        }
        Sleep(1);
    }
    release_client();
    CoUninitialize();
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
    release_client();
}

void ProcessLoopbackCapture::release_client() {
    if (client_) client_->Stop();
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
    if (FAILED(client_->Start())) {
        release_client();
        failed_ = true;
        running_ = false;
        CoUninitialize();
        return;
    }

    ULONGLONG next_pid_check = GetTickCount64() + 500;
    while (running_) {
        if (GetTickCount64() >= next_pid_check) {
            next_pid_check = GetTickCount64() + 500;
            if (!process_is_alive(pid_)) {
                failed_ = true;
                break;
            }
        }
        UINT32 packet_frames = 0;
        hr = cap_->GetNextPacketSize(&packet_frames);
        if (FAILED(hr)) { failed_ = true; break; }
        while (packet_frames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD f = 0;
            HRESULT h2 = cap_->GetBuffer(&data, &frames, &f, nullptr, nullptr);
            if (FAILED(h2)) { failed_ = true; break; }
            if (data && frames > 0) {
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
            hr = cap_->GetNextPacketSize(&packet_frames);
            if (FAILED(hr)) { failed_ = true; break; }
        }
        if (failed_.load()) break;
        Sleep(1);
    }
    release_client();
    running_ = false;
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

const float* AudioMixer::tick_snapshot(const void* key, size_t frames,
                                       const std::function<void(float*, size_t)>& reader) {
    auto it = tick_snap_.find(key);
    if (it != tick_snap_.end()) return it->second.data();
    std::vector<float>& buf = tick_snap_[key];
    buf.resize(frames * 2);
    reader(buf.data(), frames);
    return buf.data();
}

void AudioMixer::process_layer_effects(const Layer* l, float* interleaved, size_t frames) {
    // 音频线程：按效果栈顺序串行执行（无锁、无 heap 分配、无 ImGui）
    for (auto& fx : l->effects) {
        if (!fx.enabled) continue;
        if (fx.type == EffectType::PluginComponent) {
            // 插件音频 DSP：宿主包 SEH，回调后清洗 NaN/Inf。
            plugin_manager_instance().process_component_audio(l->id, fx, interleaved, (int)frames, 48000);
            continue;
        }
        const IEffectHandler* h = find_effect_handler(fx.type);
        if (!h) continue;
        auto& st = dsp_states_[fx.instance_id];
        h->process_audio(fx, interleaved, (int)frames, 48000, st);
    }
}

enum class Bus { None, Desktop, Mic };

void AudioMixer::mix(const Scene* scene, const SceneCollection* collection,
                     const ScreenToWorldZ0& z0, size_t frames, float* dst,
                     std::vector<std::pair<float, float>>* levels,
                     float* desktop_bus, float* mic_bus, const AudioBusParams* params) {
    for (size_t i = 0; i < frames * 2; ++i) dst[i] = 0.0f;
    if (desktop_bus) for (size_t i = 0; i < frames * 2; ++i) desktop_bus[i] = 0.0f;
    if (mic_bus) for (size_t i = 0; i < frames * 2; ++i) mic_bus[i] = 0.0f;
    if (levels) levels->clear();
    if (!scene) return;
    tick_snap_.clear();   // 每个音频 tick 重置快照缓存（Pull-Once, Read-Many）

    // 空间 mic/desktop 分量（用于对主混音施加同一门限/闪避增益）
    std::vector<float> sp_desktop(frames * 2, 0.0f);
    std::vector<float> sp_mic(frames * 2, 0.0f);
    mix_into(scene, collection, z0, frames, dst, levels, 0, desktop_bus, mic_bus,
             sp_desktop.data(), sp_mic.data());

    if (params) {
        // 其他分量（嵌套合成等，不参与门限/闪避）
        std::vector<float> other(frames * 2, 0.0f);
        for (size_t i = 0; i < frames * 2; ++i) other[i] = dst[i] - sp_desktop[i] - sp_mic[i];

        float gate_target = 1.0f, duck_target = 1.0f;
        float env_db = -100.0f;
        float sum = 0.0f;
        if (mic_bus) {
            for (size_t i = 0; i < frames * 2; ++i) sum += mic_bus[i] * mic_bus[i];
            float rms = sqrtf(sum / (frames * 2 > 0 ? (float)(frames * 2) : 1.0f));
            env_db = 20.0f * log10f(rms + 1e-9f);
        }
        if (params->mic_gate_enabled) {
            const float thr = params->mic_gate_threshold_db;
            const float hyst = 3.5f;   // 迟滞防门限附近抽搐
            if (gate_open_) {
                if (env_db < thr - hyst) { gate_open_ = false; gate_target = 0.0f; }
                else gate_target = 1.0f;
            } else {
                if (env_db > thr) { gate_open_ = true; gate_target = 1.0f; }
                else gate_target = 0.0f;
            }
        } else { gate_target = 1.0f; gate_open_ = true; }

        if (params->audio_ducking_enabled) {
            float duck_env = gate_open_ ? env_db : -100.0f;   // 门关视为静音
            if (duck_env > params->ducking_threshold_db) duck_target = powf(10.0f, params->ducking_amount_db / 20.0f);
            else duck_target = 1.0f;
        } else { duck_target = 1.0f; }

        // per-sample 平滑斜坡（attack/release），杜绝硬切爆音
        const float ga_att = 1.0f - expf(-1.0f / (0.005f * 48000.0f));    // 5 ms
        const float ga_rel = 1.0f - expf(-1.0f / (0.150f * 48000.0f));    // 150 ms
        const float da_att = 1.0f - expf(-1.0f / (0.015f * 48000.0f));    // 15 ms
        const float da_rel = 1.0f - expf(-1.0f / (0.300f * 48000.0f));    // 300 ms
        for (size_t i = 0; i < frames; ++i) {
            float ga = (gate_target > gate_gain_) ? ga_att : ga_rel;
            gate_gain_ += (gate_target - gate_gain_) * ga;
            float da = (duck_target > duck_gain_) ? da_att : da_rel;
            duck_gain_ += (duck_target - duck_gain_) * da;
            if (mic_bus) { mic_bus[i * 2] *= gate_gain_; mic_bus[i * 2 + 1] *= gate_gain_; }
            if (desktop_bus) { desktop_bus[i * 2] *= duck_gain_; desktop_bus[i * 2 + 1] *= duck_gain_; }
            sp_mic[i * 2] *= gate_gain_; sp_mic[i * 2 + 1] *= gate_gain_;
            sp_desktop[i * 2] *= duck_gain_; sp_desktop[i * 2 + 1] *= duck_gain_;
        }
        // 重构主混音 = 闪避后 desktop + 门控后 mic + 其他
        for (size_t i = 0; i < frames * 2; ++i) dst[i] = sp_desktop[i] + sp_mic[i] + other[i];
    }

    // 三路总线统一限幅 + NaN/Inf 置零（防多图层叠加溢出爆炸）
    auto clamp_buf = [&](float* buf) {
        if (!buf) return;
        for (size_t i = 0; i < frames * 2; ++i) {
            float v = buf[i];
            if (!(v == v) || v > 1.0f) v = (v == v) ? 1.0f : 0.0f;   // NaN/Inf → 0
            else if (v < -1.0f) v = -1.0f;
            buf[i] = v;
        }
    };
    clamp_buf(dst);
    clamp_buf(desktop_bus);
    clamp_buf(mic_bus);

    // 向插件组件的 on_tick 发布当前音频层电平（渲染线程下一帧读取）。
    for (const auto& kv : levels_) {
        plugin_manager_instance().set_audio_level(kv.first,
                                                   std::max(kv.second.first, kv.second.second));
    }
}

void AudioMixer::mix_into(const Scene* scene, const SceneCollection* collection,
                          const ScreenToWorldZ0& z0, size_t frames, float* dst,
                          std::vector<std::pair<float, float>>* levels, int depth,
                          float* desktop_bus, float* mic_bus, float* sp_desktop, float* sp_mic) {
    if (!scene) return;

    XMVECTOR cam_pos = scene->camera.world_position(scene, z0);
    XMVECTOR cam_tgt = scene->camera.world_target(scene, z0);
    XMVECTOR forward = XMVector3Normalize(cam_tgt - cam_pos);
    XMVECTOR up = scene->camera.world_up(scene, z0);
    XMVECTOR right = XMVector3Normalize(XMVector3Cross(up, forward));

    // 统一累加辅助：spatial3d 时主混音走空间化，2D 总线取空间前信号；空间分量单独累加供门限/闪避
    auto add_audio = [&](const float* src, bool spatial3d, float lg, float rg, Bus bt, float& peakL, float& peakR) {
        float* db = (bt == Bus::Desktop) ? desktop_bus : nullptr;
        float* mb = (bt == Bus::Mic) ? mic_bus : nullptr;
        float* sd = (bt == Bus::Desktop) ? sp_desktop : nullptr;
        float* sm = (bt == Bus::Mic) ? sp_mic : nullptr;
        if (!spatial3d) {
            for (size_t i = 0; i < frames; ++i) {
                float sL = src[i * 2], sR = src[i * 2 + 1];
                dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                if (db) { db[i * 2] += sL; db[i * 2 + 1] += sR; }
                if (mb) { mb[i * 2] += sL; mb[i * 2 + 1] += sR; }
                if (sd) { sd[i * 2] += sL; sd[i * 2 + 1] += sR; }
                if (sm) { sm[i * 2] += sL; sm[i * 2 + 1] += sR; }
            }
        } else {
            for (size_t i = 0; i < frames; ++i) {
                float mono = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
                float sL = mono * lg, sR = mono * rg;
                dst[i * 2] += sL; dst[i * 2 + 1] += sR;
                peakL = std::max(peakL, std::fabs(sL)); peakR = std::max(peakR, std::fabs(sR));
                if (db) { db[i * 2] += src[i * 2]; db[i * 2 + 1] += src[i * 2 + 1]; }
                if (mb) { mb[i * 2] += src[i * 2]; mb[i * 2 + 1] += src[i * 2 + 1]; }
                if (sd) { sd[i * 2] += sL; sd[i * 2 + 1] += sR; }
                if (sm) { sm[i * 2] += sL; sm[i * 2 + 1] += sR; }
            }
        }
    };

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
            mix_into(target, collection, z0c, frames, child.data(), levels, depth + 1,
                     desktop_bus, mic_bus, sp_desktop, sp_mic);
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

        // 插件自定义源图层（视频/音频同源，音频走本分支）
        if (auto* ps = dynamic_cast<PluginSource*>(l->source.get())) {
            if (!ps->source_has_audio()) continue;
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && !l->audio_muted) {
                const float* snap = tick_snapshot(ps, frames, [&](float* d, size_t n) {
                    ps->read_audio(d, n);
                });
                std::copy(snap, snap + frames * 2, src.data());
                const float vol = l->audio_volume;
                for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;
                process_layer_effects(l.get(), src.data(), frames);
                if (!l->is_3d) add_audio(src.data(), false, 0, 0, Bus::Desktop, peakL, peakR);
                else {
                    float lg = 0.0f, rg = 0.0f;
                    spatial_gain(l.get(), scene, z0, &lg, &rg);
                    add_audio(src.data(), true, lg, rg, Bus::Desktop, peakL, peakR);
                }
            }
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        // 媒体源图层（桌面总线）
        if (l->is_media) {
            auto* ms = dynamic_cast<MediaSource*>(l->source.get());
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && ms && ms->have_audio()) {
                const float* snap = tick_snapshot(ms, frames, [&](float* d, size_t n) { ms->read_audio(d, n); });
                std::copy(snap, snap + frames * 2, src.data());
                if (!l->media_props.muted) {
                    float vol = l->media_props.volume;
                    for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;
                    process_layer_effects(l.get(), src.data(), frames);
                    if (!l->is_3d) add_audio(src.data(), false, 0, 0, Bus::Desktop, peakL, peakR);
                    else {
                        float lg = 0, rg = 0;
                        spatial_gain(l.get(), scene, z0, &lg, &rg);
                        add_audio(src.data(), true, lg, rg, Bus::Desktop, peakL, peakR);
                    }
                }
            }
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        // 浏览器源图层（桌面总线）
        if (l->is_browser) {
            auto* bs = dynamic_cast<BrowserSource*>(l->source.get());
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && bs && l->browser_props.control_audio) {
                const float* snap = tick_snapshot(bs, frames, [&](float* d, size_t n) { bs->read_audio(d, n); });
                std::copy(snap, snap + frames * 2, src.data());
                if (!l->browser_props.muted) {
                    float vol = l->browser_props.volume;
                    for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;
                    process_layer_effects(l.get(), src.data(), frames);
                    if (!l->is_3d) add_audio(src.data(), false, 0, 0, Bus::Desktop, peakL, peakR);
                    else {
                        float lg = 0, rg = 0;
                        spatial_gain(l.get(), scene, z0, &lg, &rg);
                        add_audio(src.data(), true, lg, rg, Bus::Desktop, peakL, peakR);
                    }
                }
            }
            auto& p = levels_[l->id];
            p.first = std::max(peakL, p.first * 0.85f);
            p.second = std::max(peakR, p.second * 0.85f);
            if (levels) levels->push_back({p.first, p.second});
            continue;
        }

        // 窗口/游戏采集图层（进程环回，桌面总线）
        if ((l->is_window || l->is_game) && l->has_audio()) {
            DWORD pid = 0;
            if (auto* ws = dynamic_cast<WindowCaptureSource*>(l->source.get())) pid = ws->target_pid();
            else if (auto* gs = dynamic_cast<GameCaptureSource*>(l->source.get())) pid = gs->target_pid();
            float peakL = 0.0f, peakR = 0.0f;
            if (l->visible && !l->audio_muted && pid) {
                ProcessLoopbackCapture* pcap = process_capture_for(pid);
                const float* snap = tick_snapshot(pcap, frames, [&](float* d, size_t n) { if (pcap) pcap->read(d, n); else std::memset(d, 0, n * sizeof(float)); });
                std::copy(snap, snap + frames * 2, src.data());
                float vol = l->audio_volume;
                for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;
                process_layer_effects(l.get(), src.data(), frames);
                if (!l->is_3d) add_audio(src.data(), false, 0, 0, Bus::Desktop, peakL, peakR);
                else {
                    float lg = 0, rg = 0;
                    spatial_gain(l.get(), scene, z0, &lg, &rg);
                    add_audio(src.data(), true, lg, rg, Bus::Desktop, peakL, peakR);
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
        // 麦克风 → Mic 总线；桌面环回 / 进程环回 → Desktop 总线
        Bus bt = (l->audio_kind == AudioCaptureKind::Microphone) ? Bus::Mic : Bus::Desktop;

        if (l->visible && !l->audio_muted) {
            const float* snap;
            if (l->audio_kind == AudioCaptureKind::ProcessLoopback) {
                DWORD pid = (DWORD)std::atoi(l->audio_device_id.c_str());
                ProcessLoopbackCapture* pcap = process_capture_for(pid);
                snap = tick_snapshot(pcap, frames, [&](float* d, size_t n) { if (pcap) pcap->read(d, n); else std::memset(d, 0, n * sizeof(float)); });
            } else {
                WasapiAudioCapture* cap = capture_for(l->audio_kind, l->audio_device_id);
                snap = tick_snapshot(cap, frames, [&](float* d, size_t n) { if (cap) cap->read(d, n); else std::memset(d, 0, n * sizeof(float)); });
            }
            std::copy(snap, snap + frames * 2, src.data());
            float vol = l->audio_volume;
            for (size_t i = 0; i < frames * 2; ++i) src[i] *= vol;
            process_layer_effects(l.get(), src.data(), frames);

            if (!l->is_3d) {
                add_audio(src.data(), false, 0, 0, bt, peakL, peakR);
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
                add_audio(src.data(), true, lg, rg, bt, peakL, peakR);
            }
        }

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
