#pragma once
// Z2z 浏览器源前后端共用 IPC 协议（纯头文件，零外部依赖；真 CEF 进程同样 #include 本文件）。
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace z2z {

inline constexpr uint32_t kBrowserMagic   = 0x5A324232u; // "Z2B2"
inline constexpr uint32_t kBrowserVersion = 1;

// 共享内存帧头（双缓冲无锁读取）：头部后紧跟 2 块槽位，每块 width*height*4 字节预乘 Alpha BGRA8。
struct alignas(64) BrowserFrameHeader {
    uint32_t magic = kBrowserMagic;
    uint32_t version = kBrowserVersion;
    int32_t width = 0;
    int32_t height = 0;
    uint32_t slot_stride = 0;               // 每槽行字节数（width*4）
    std::atomic<uint32_t> active_slot{0};   // 0 或 1
    std::atomic<uint64_t> frame_seq{0};     // 每帧递增
    uint32_t reserved[6] = {};
};

inline const char* browser_shm_name(int host_pid, int instance_id, uint32_t gen, char* buf, size_t n) {
    std::snprintf(buf, n, "Local\\z2z_browser_fb_%d_%d_%u", host_pid, instance_id, gen);
    return buf;
}
inline const char* browser_ctrl_pipe_name(int host_pid, int instance_id, char* buf, size_t n) {
    std::snprintf(buf, n, "\\\\.\\pipe\\z2z_browser_ctrl_%d_%d", host_pid, instance_id);
    return buf;
}
inline const char* browser_audio_pipe_name(int host_pid, int instance_id, char* buf, size_t n) {
    std::snprintf(buf, n, "\\\\.\\pipe\\z2z_browser_audio_%d_%d", host_pid, instance_id);
    return buf;
}

} // namespace z2z
