#pragma once
#include <Windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <string>
#include <vector>
#include <atomic>
#include <thread>
#include <mutex>
#include <map>
#include <unordered_map>
#include <memory>
#include <functional>
#include "scene.h"

namespace z2z {

struct AudioDeviceInfo {
    std::string id;    // UTF-8 设备 ID
    std::string name;  // 友好名称
};

// 枚举设备（loopback=true 播放设备，false 录音设备）
std::vector<AudioDeviceInfo> enum_audio_devices(bool loopback);

// WASAPI 采集：独立线程读 PCM（自动转换 48kHz/2ch/float32）写入有界环形缓冲。
class WasapiAudioCapture {
public:
    ~WasapiAudioCapture() { shutdown(); }
    bool init(bool loopback, const std::string& device_id = "");
    void shutdown();
    // 读取 frames 帧立体声 float32（设备静音/无数据时安全补零，绝不阻塞）
    void read(float* dst, size_t frames);
    bool ok() const { return running_.load(); }

private:
    void loop();
    bool open_client();
    void release_client();
    void wait_retry(DWORD ms);
    bool loopback_ = false;
    std::string device_id_;

    IAudioClient* client_ = nullptr;
    IAudioCaptureClient* cap_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex mtx_;
    std::vector<float> ring_;   // 环形缓冲（float32 交错立体声）
    size_t head_ = 0;           // 读位置（float 下标）
    size_t count_ = 0;          // 有效 float 数
    static const size_t kRingFloats = 48000 * 2 * 4;  // 4 秒立体声
};

// WASAPI 单进程音频采集（Process Loopback，Windows 10 Build 20348+ / Win11）。
// 激活与采集全在后台线程，绝不在 UI/渲染线程同步阻塞；失败优雅降级不崩溃。
class ProcessLoopbackCapture {
public:
    ~ProcessLoopbackCapture() { shutdown(); }
    bool init(DWORD pid);              // 异步激活 + 启动后台采集线程
    void shutdown();
    void read(float* dst, size_t frames);   // 无数据时安全补零，绝不阻塞
    bool ok() const { return running_.load(); }
    bool failed() const { return failed_.load(); }

private:
    void loop();
    void release_client();
    DWORD pid_ = 0;
    IAudioClient* client_ = nullptr;
    IAudioCaptureClient* cap_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> failed_{false};
    std::mutex mtx_;
    std::vector<float> ring_;
    size_t head_ = 0, count_ = 0;
    static const size_t kRingFloats = 48000 * 2 * 4;   // 4 秒立体声
};

// 轻量 DSP 参数（噪声门 / 侧链闪避），来自 config.json
struct AudioBusParams {
    bool mic_gate_enabled = false;
    float mic_gate_threshold_db = -42.0f;   // [-80, 0]
    bool audio_ducking_enabled = false;
    float ducking_threshold_db = -30.0f;    // [-60, 0]
    float ducking_amount_db = -12.0f;       // [-36, 0]
};

// 轻量级混音器：每帧混合场景内所有可见、未静音的音频图层；递归混入可见的嵌套合成。
class AudioMixer {
public:
    // frames：目标采样帧数；dst：输出立体声 float32；levels：可选回填（按音频图层顺序）
    // desktop_bus / mic_bus：可选独立总线（多音轨录制用），为 2D 立体声（含音量/静音/效果，噪声门/闪避后）
    void mix(const Scene* scene, const SceneCollection* collection,
             const ScreenToWorldZ0& z0, size_t frames, float* dst,
             std::vector<std::pair<float, float>>* levels,
             float* desktop_bus = nullptr, float* mic_bus = nullptr,
             const AudioBusParams* params = nullptr);

    // 查询某音频图层的 L/R 峰值（内部平滑衰减，供电平表）
    std::pair<float, float> get_level(LayerId id) const {
        auto it = levels_.find(id);
        return it != levels_.end() ? it->second : std::make_pair(0.0f, 0.0f);
    }

    // 计算 3D 空间增益（不读音频，供 UI 实时显示）
    static void spatial_gain(const Layer* l, const Scene* scene, const ScreenToWorldZ0& z0,
                             float* lg, float* rg);

private:
    void mix_into(const Scene* scene, const SceneCollection* collection,
                  const ScreenToWorldZ0& z0, size_t frames, float* dst,
                  std::vector<std::pair<float, float>>* levels, int depth,
                  float* desktop_bus, float* mic_bus, float* sp_desktop, float* sp_mic);
    // 按 layer.effects 顺序串行执行音频效果栈（原地处理交错立体声）
    void process_layer_effects(const Layer* l, float* interleaved, size_t frames);
    WasapiAudioCapture* capture_for(AudioCaptureKind kind, const std::string& device_id);
    ProcessLoopbackCapture* process_capture_for(DWORD pid);
    // Tick 级快照：同一底层源每 tick 只 pop 一次，多图层非破坏性复用（key=唯一源指针）
    const float* tick_snapshot(const void* key, size_t frames, const std::function<void(float*, size_t)>& reader);
    std::unordered_map<const void*, std::vector<float>> tick_snap_;
    std::map<std::pair<int, std::string>, std::unique_ptr<WasapiAudioCapture>> captures_;
    std::map<DWORD, std::unique_ptr<ProcessLoopbackCapture>> process_captures_;
    std::unordered_map<LayerId, std::pair<float, float>> levels_;   // 峰值平滑衰减
    std::unordered_map<uint64_t, AudioEffectDspState> dsp_states_;  // 音频效果器运行状态（按 instance_id）

    // 噪声门 / 闪避状态（跨帧平滑，无爆音）
    bool gate_open_ = false;
    float gate_gain_ = 0.0f;   // 噪声门当前增益 0..1
    float duck_gain_ = 1.0f;   // 桌面闪避当前增益 0..1
};

} // namespace z2z
