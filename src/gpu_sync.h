#pragma once
// Z2z 阶段 D（采集）GPU 同步 —— 跨设备 KeyedMutex 三缓冲交换链。
//
// 修正①（双端句柄）：跨设备共享纹理必须区分设备 A 的 mutexA 与设备 B 的 mutexB，
//                  不得共用单个 mutex 指针（二者指向同一底层互斥体、用同一 key 同步）。
// 修正①（防卡死）：消费者 begin_read 用短超时（1ms）+ 回退上一帧；两次失败返回 Timeout，
//                  调用方跳过该源，绝不 INFINITE 阻塞 60fps 合成线程。
// 生产者 end_write_and_publish 前用 mutexA ReleaseSync 保证 GPU 写入完成（GPU 侧同步，
// 不是仅 CPU 侧的 std::atomic）。
#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <atomic>
#include <array>

namespace z2z {

enum class SyncResult { Ok, Timeout };

// 一个共享纹理槽：生产者（设备 A）写入，消费者（设备 B）读取。
struct SharedFrameSlot {
    ID3D11Texture2D*  texA = nullptr;    // 设备 A 写入的共享纹理
    ID3D11Texture2D*  texB = nullptr;    // 设备 B OpenSharedResource 打开
    ID3D11ShaderResourceView* srvB = nullptr;
    IDXGIKeyedMutex*  mutexA = nullptr;  // 设备 A 侧互斥体（双端，不共用指针）
    IDXGIKeyedMutex*  mutexB = nullptr;  // 设备 B 侧互斥体
};

class SharedTextureSwapChain {
public:
    static constexpr uint64_t kKey           = 0;   // 新建 KeyedMutex 初始键值为 0，必须用 0 否则首帧 AcquireSync 死锁
    static constexpr DWORD    kReadTimeoutMs = 1;   // 消费者短超时，可调

    std::array<SharedFrameSlot, 3> slots;

    // 最近一次 AcquireSync 的 HRESULT（诊断用，合成线程读取）
    HRESULT last_acquire_hr() const { return last_hr_; }
    // 是否有消费端仍在读某个槽（重建共享纹理前必须等待其归零，防 srvB 使用中被 Release）
    bool any_reading() const { return reading_mask_.load(std::memory_order_acquire) != 0; }

    // —— 生产者（采集线程，设备 A）——
    SharedFrameSlot* acquire_for_write() {
        uint32_t m = reading_mask_.load(std::memory_order_acquire);
        for (int i = 0; i < 3; ++i)
            if (!(m & (1u << i))) return &slots[i];
        return nullptr;   // 三槽全在飞，丢弃本帧
    }
    void end_write_and_publish(SharedFrameSlot* slot) {
        slot->mutexA->ReleaseSync(kKey);     // GPU 写入完成，放行消费者
        uint32_t i = (uint32_t)(slot - slots.data());
        ready_idx_.store((int)i, std::memory_order_release);
    }

    // —— 消费者（CompositionThread，设备 B）——
    // 短超时 + 回退上一帧；都失败则 Timeout（调用方跳过该源），绝不阻塞。
    // 每槽位读者引用计数：同帧第 2..N 个读者命中同一槽位时绝不重复 AcquireSync，
    // 直接复用同一 slot 并 refcount++，保证桌面采集 + 游戏兜底多图层同帧稳定渲染。
    SyncResult begin_read(SharedFrameSlot*& out) {
        int i = ready_idx_.load(std::memory_order_acquire);
        if (i < 0) return SyncResult::Timeout;          // 尚无已发布帧
        if (try_read((uint32_t)i, out)) return SyncResult::Ok;
        if (last_ready_ >= 0 && last_ready_ != i && try_read((uint32_t)last_ready_, out))
            return SyncResult::Ok;
        return SyncResult::Timeout;
    }
    void end_read(SharedFrameSlot* slot) {
        uint32_t i = (uint32_t)(slot - slots.data());
        if (slot_readers_[i] > 0) {
            if (--slot_readers_[i] == 0) {
                slot->mutexB->ReleaseSync(kKey);
                reading_mask_.fetch_and(~(1u << i), std::memory_order_acq_rel);
            }
        }
    }

private:
    bool try_read(uint32_t i, SharedFrameSlot*& out) {
        if (!slots[i].mutexB) return false;
        if (slot_readers_[i] > 0) {   // 本帧已有读者持有该槽：复用，绝不重复 AcquireSync
            slot_readers_[i]++;
            out = &slots[i];
            return true;
        }
        HRESULT hr = slots[i].mutexB->AcquireSync(kKey, kReadTimeoutMs);
        last_hr_ = hr;
        if (hr != S_OK) return false;
        reading_mask_.fetch_or(1u << i, std::memory_order_acq_rel);
        slot_readers_[i] = 1;
        last_ready_ = (int)i;
        out = &slots[i];
        return true;
    }

    std::atomic<int> ready_idx_{-1};         // -1 = 尚无帧
    std::atomic<uint32_t> reading_mask_{0};
    std::array<int, 3> slot_readers_{0, 0, 0};   // 每槽位读者引用计数（仅合成线程访问）
    int last_ready_ = -1;
    HRESULT last_hr_ = S_OK;
};

} // namespace z2z
