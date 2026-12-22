#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00 // 需 GetTickCount64 / RegDeleteTreeW（Vista+）
#endif
// ============================================================================
// Z2z v0.4.0 阶段 1A —— 跨位宽零拷贝共享内存协议（64 位主程序写 / 64&32 位 DLL 读）
//
// 对齐 OBS / 哔哩哔哩直播姬的虚拟摄像机生态：主程序把画布实时帧以 NV12 写入
// 会话级命名共享内存，虚拟摄像机 DLL（x64/x86）只读映射、零拷贝消费。
//
// 铁律（踩坑记录）：
//  1) 结构体字段严禁使用 size_t / 指针 / bool，一律定长整型，保证 x86 与 x64
//     编译出的内存布局逐字节一致（下方 static_assert 兜底）；
//  2) 三槽固定上限（3840x2160 NV12），读端映射一次后永不重建句柄，免句柄重建竞态；
//  3) seqlock + 槽序号校验，读端绝不拿到撕裂帧；
//  4) 主程序每帧写心跳 GetTickCount64()，超过 1500ms 未更新即判停机，DLL 自动
//     退回待机画面，绝不卡死宿主（OBS/会议/浏览器）。
// ============================================================================
#include <Windows.h>
#include <string.h>
#include <stddef.h>

namespace z2z_vcam {

// ---- 会话级命名共享内存：Local\ 前缀，非管理员同会话进程皆可互通 ----
// (Z2z / OBS / 直播姬 / 浏览器 / 微信 / 腾讯会议 同用户会话即可打开)
inline constexpr const wchar_t* kSharedMemName = L"Local\\Z2zVirtualCamVideo";

// ---- 协议常量 ----
inline constexpr uint32_t kMagic    = 0x5A325643u; // 'Z2VC'（小端）
inline constexpr uint32_t kVersion  = 1u;

inline constexpr uint32_t kStateStandby   = 0u; // 待机 / 停止
inline constexpr uint32_t kStateStreaming = 1u; // 推流中

inline constexpr uint32_t kMaxWidth  = 3840u;
inline constexpr uint32_t kMaxHeight = 2160u;
inline constexpr uint32_t kSlotCount = 3u;

// 单槽 NV12 字节数 = w*h*3/2（4:2:0 半平面）
inline constexpr uint32_t kNv12MaxBytes = kMaxWidth * kMaxHeight * 3u / 2u; // 12,441,600

inline constexpr uint64_t kHeartbeatTimeoutMs = 1500ull;

// ---- 内存布局（8 字节封包，x86/x64 完全一致）----
// 所有字段定长整型；volatile 仅影响访问语义，不改变 sizeof / 对齐。
#pragma pack(push, 8)

// 单槽元信息：16 字节
struct VcamSlot {
    volatile uint32_t slot_seq;    // seqlock：奇数=写入中，偶数=稳定；读端据此校验
    volatile uint32_t slot_w;      // 本槽实际宽
    volatile uint32_t slot_h;      // 本槽实际高
    volatile uint32_t data_offset; // 本槽 NV12 数据相对映射基址的偏移（初始化时写一次）
};

// 文件头：96 字节
struct VcamHeader {
    volatile uint32_t magic;           // 'Z2VC'
    volatile uint32_t version;         // 1
    volatile uint32_t state;           // 0=待机 1=推流中
    volatile uint32_t width;           // 当前画布宽
    volatile uint32_t height;          // 当前画布高
    volatile uint32_t interval_100ns;  // 帧间隔（60fps=166667，30fps=333333）
    volatile uint64_t heartbeat_ms;    // 主程序每帧写 GetTickCount64()
    volatile uint32_t write_seq;       // 全局原子递增发布序号（跨槽单调递增）
    volatile uint32_t slot_index;      // 最近发布槽下标（0..2）
    volatile uint64_t reserved;        // 预留，保持 8 字节对齐
    VcamSlot slots[kSlotCount];        // 3 * 16 = 48 字节
};

#pragma pack(pop)

// ---- 静态校验：任一平台编译不过即证明布局不一致（0 error 铁律主动暴露）----
static_assert(sizeof(VcamSlot)   == 16, "VcamSlot must be 16 bytes on x86 & x64");
static_assert(sizeof(VcamHeader) == 96, "VcamHeader must be 96 bytes on x86 & x64");
static_assert(offsetof(VcamHeader, magic)          == 0,  "magic offset");
static_assert(offsetof(VcamHeader, version)        == 4,  "version offset");
static_assert(offsetof(VcamHeader, state)          == 8,  "state offset");
static_assert(offsetof(VcamHeader, width)          == 12, "width offset");
static_assert(offsetof(VcamHeader, height)         == 16, "height offset");
static_assert(offsetof(VcamHeader, interval_100ns) == 20, "interval_100ns offset");
static_assert(offsetof(VcamHeader, heartbeat_ms)   == 24, "heartbeat_ms offset");
static_assert(offsetof(VcamHeader, write_seq)      == 32, "write_seq offset");
static_assert(offsetof(VcamHeader, slot_index)     == 36, "slot_index offset");
static_assert(offsetof(VcamHeader, reserved)       == 40, "reserved offset");
static_assert(offsetof(VcamHeader, slots)          == 48, "slots offset");
static_assert(offsetof(VcamSlot, data_offset)      == 12, "data_offset offset");

// ---- 数据区对齐与映射总大小 ----
inline constexpr uint32_t kSlotDataAlign = 64u;                 // 缓存行对齐
inline constexpr uint32_t kDataStart     = 128u;                // 头部 96 -> 对齐到 128
inline constexpr uint32_t kSlotStride    = kNv12MaxBytes;       // 12,441,600（恰为 64 的倍数）
inline constexpr uint32_t kTotalBytes    = kDataStart + kSlotCount * kSlotStride; // 37,324,928
static_assert(kDataStart  % kSlotDataAlign == 0, "data start must be aligned");
static_assert(kSlotStride % kSlotDataAlign == 0, "slot stride must be aligned");

// 槽数据相对映射基址的偏移
inline constexpr uint32_t slot_data_offset(uint32_t slot) {
    return kDataStart + slot * kSlotStride;
}

// NV12 字节数（宽高均为偶数时精确；4:2:0 要求偶数宽高）
inline uint32_t nv12_bytes(uint32_t w, uint32_t h) {
    return w * h * 3u / 2u;
}

// ============================================================================
// 写端（未来 1B 主程序 z2z_render.exe，单生产者）
// 发布协议：写像素 -> 写槽元信息 -> 内存屏障 -> 递增 write_seq
// ============================================================================
// 初始化映射后，为每个槽填好 data_offset（只写一次）。
inline void vcam_init_slots(VcamHeader* h) {
    for (uint32_t i = 0; i < kSlotCount; ++i) {
        h->slots[i].data_offset = slot_data_offset(i);
        h->slots[i].slot_seq    = 0;
        h->slots[i].slot_w      = 0;
        h->slots[i].slot_h      = 0;
    }
    h->magic   = kMagic;
    h->version = kVersion;
    h->state   = kStateStandby;
}

// 发布一帧 NV12 到指定槽。
// nv12 指向 w*h*3/2 字节的连续缓冲；内部按「写像素 -> 写元信息 -> 屏障 -> 序号」顺序。
inline void vcam_publish(VcamHeader* h, uint32_t slot,
                         const uint8_t* nv12, uint32_t w, uint32_t hh,
                         uint32_t interval_100ns) {
    if (slot >= kSlotCount || w == 0 || hh == 0 || w > kMaxWidth || hh > kMaxHeight)
        return;
    VcamSlot& s = h->slots[slot];
    const uint32_t bytes = nv12_bytes(w, hh);

    // 1) 标记写入中（偶数 -> 奇数），先于任何数据写入可见
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&s.slot_seq));
    MemoryBarrier();

    // 2) 写像素（零拷贝 memcpy，保证槽内数据完整）
    uint8_t* dst = reinterpret_cast<uint8_t*>(h) + s.data_offset;
    memcpy(dst, nv12, bytes);

    // 3) 写槽元信息 + 画布全局信息 + 心跳
    s.slot_w = w;
    s.slot_h = hh;
    h->width          = w;
    h->height         = hh;
    h->interval_100ns = interval_100ns;
    h->heartbeat_ms   = GetTickCount64();
    MemoryBarrier(); // 数据与元信息先于「发布完成」序号可见

    // 4) 发布完成（奇数 -> 偶数）
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&s.slot_seq));

    // 5) 指向本槽并全局递增发布序号（读者据此发现新帧）
    h->slot_index = slot;
    MemoryBarrier();
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&h->write_seq));
}

// 停流：置待机（DLL 将自动切到待机画面）
inline void vcam_stop(VcamHeader* h) {
    h->state = kStateStandby;
    h->heartbeat_ms = GetTickCount64();
}

// ============================================================================
// 读端（本 DLL，单消费者）
// ============================================================================
// 是否处于有效推流（state==1 且心跳新鲜）
inline bool vcam_is_streaming(const VcamHeader* h) {
    if (h->state != kStateStreaming) return false;
    const uint64_t now = GetTickCount64();
    const uint64_t hb  = h->heartbeat_ms;
    // 无符号减法自然处理回绕；> 1500ms 视为停机/崩溃
    return (now - hb) <= kHeartbeatTimeoutMs;
}

// 无撕裂读取最新帧：seqlock 槽序号校验，失败返回 false（调用方可复用上一帧）。
// 成功时把 NV12 拷入 out_nv12（调用方保证 >= kNv12MaxBytes）并回填 out_w/out_h。
inline bool vcam_read_latest(VcamHeader* h, uint8_t* out_nv12,
                             uint32_t* out_w, uint32_t* out_h) {
    const uint32_t slot = h->slot_index;
    if (slot >= kSlotCount) return false;

    const VcamSlot& s = h->slots[slot];
    const uint32_t w = s.slot_w;
    const uint32_t hh = s.slot_h;
    if (w == 0 || hh == 0 || w > kMaxWidth || hh > kMaxHeight) return false;

    const uint32_t bytes = nv12_bytes(w, hh);
    if (bytes > kNv12MaxBytes) return false;

    const uint8_t* src = reinterpret_cast<const uint8_t*>(h) + s.data_offset;

    // seqlock：最多重试 3 次，绝不忙等死循环
    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint32_t s1 = s.slot_seq;
        if (s1 & 1u) {         // 写入中：让出时间片后重试
            Sleep(0);
            continue;
        }
        memcpy(out_nv12, src, bytes);
        MemoryBarrier();       // 读屏障：先于二次校验
        const uint32_t s2 = s.slot_seq;
        if (s1 == s2) {        // 序号未变：读到的帧完整
            *out_w = w;
            *out_h = hh;
            return true;
        }
    }
    return false;              // 连续撕裂：交由调用方回退上一帧/待机
}

} // namespace z2z_vcam
