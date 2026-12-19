// Z2z 浏览器源模拟端（阶段 1）：连接控制管道 + 视频共享内存 + 音频管道，全链路验证用。
#include <Windows.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include <thread>
#include <cstdlib>

// 与主程序共用的协议头（零依赖）
#include "../src/browser_ipc.h"
using namespace z2z;

static HANDLE g_ctrl = INVALID_HANDLE_VALUE;
static HANDLE g_audio = INVALID_HANDLE_VALUE;
static HANDLE g_shm = nullptr;
static BrowserFrameHeader* g_header = nullptr;
static uint8_t* g_slots = nullptr;
static int g_w = 800, g_h = 600, g_fps = 30;
static bool g_audio_on = false;
static int g_reload = 0;
static bool g_run = true;

static int parse_int(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return -1;
    p = s.find(':', p);
    if (p == std::string::npos) return -1;
    return atoi(s.c_str() + p + 1);
}
static bool parse_bool(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p);
    if (p == std::string::npos) return false;
    return strncmp(s.c_str() + p + 1, "true", 4) == 0;
}
static std::string parse_str(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return "";
    p = s.find(':', p);
    if (p == std::string::npos) return "";
    p = s.find('"', p);
    if (p == std::string::npos) return "";
    size_t q = s.find('"', p + 1);
    if (q == std::string::npos) return "";
    return s.substr(p + 1, q - p - 1);
}

static void open_shm(const std::string& name, int w, int h) {
    if (g_header) { UnmapViewOfFile(g_header); g_header = nullptr; g_slots = nullptr; }
    if (g_shm) { CloseHandle(g_shm); g_shm = nullptr; }
    g_w = w; g_h = h;
    size_t need = sizeof(BrowserFrameHeader) + (size_t)w * h * 4 * 2;
    g_shm = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!g_shm) { std::printf("[mock] open shm FAIL %s\n", name.c_str()); return; }
    void* v = MapViewOfFile(g_shm, FILE_MAP_ALL_ACCESS, 0, 0, need);
    if (!v) { CloseHandle(g_shm); g_shm = nullptr; std::printf("[mock] map FAIL\n"); return; }
    g_header = (BrowserFrameHeader*)v;
    g_slots = (uint8_t*)(g_header + 1);
    std::printf("[mock] shm OK %s %dx%d\n", name.c_str(), w, h);
    g_header->magic = kBrowserMagic;
    g_header->version = kBrowserVersion;
    g_header->width = w; g_header->height = h;
    g_header->slot_stride = w * 4;
    g_header->active_slot = 0;
    g_header->frame_seq = 0;
}

static void handle_line(const std::string& s) {
    if (s.find("\"shutdown\"") != std::string::npos) { g_run = false; return; }
    if (s.find("\"reload\"") != std::string::npos) { g_reload++; return; }
    if (s.find("\"config\"") != std::string::npos) {
        int w = parse_int(s, "width"); if (w > 0) g_w = w;
        int h = parse_int(s, "height"); if (h > 0) g_h = h;
        int f = parse_int(s, "fps"); if (f > 0) g_fps = f;
        g_audio_on = parse_bool(s, "control_audio");
        std::string shm = parse_str(s, "shm_name");
        if (!shm.empty()) open_shm(shm, g_w, g_h);
    }
}

static void ctrl_loop() {
    char buf[8192];
    std::string pending;
    while (g_run) {
        char tmp[4096]; DWORD n = 0;
        if (!ReadFile(g_ctrl, tmp, sizeof(tmp) - 1, &n, nullptr) || n == 0) { g_run = false; break; }
        tmp[n] = 0;
        pending += tmp;
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            if (!line.empty()) handle_line(line);
        }
    }
}

static void audio_loop() {
    if (!g_audio_on) return;
    const double two_pi = 6.283185307179586;
    double phase = 0;
    std::vector<float> buf(1024);
    while (g_run) {
        for (int i = 0; i < 1024; ++i) {
            float v = 0.2f * (float)std::sin(phase);
            buf[i] = v; phase += 440.0 * two_pi / 48000.0;
            if (phase > two_pi) phase -= two_pi;
        }
        DWORD wr = 0;
        if (g_audio != INVALID_HANDLE_VALUE)
            WriteFile(g_audio, buf.data(), (DWORD)(buf.size() * 4), &wr, nullptr);
        Sleep(10);
    }
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    std::string ctrl_name = argv[1], audio_name = argv[2], shm_name = argv[3];

    g_ctrl = CreateFileA(ctrl_name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (g_ctrl == INVALID_HANDLE_VALUE) return 1;
    if (!audio_name.empty())
        g_audio = CreateFileA(audio_name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    // 等 config 消息拿到正确宽高后再映射共享内存

    // 控制管道读线程（后台）
    std::thread ctrl_thread(ctrl_loop);
    ctrl_thread.detach();

    uint64_t seq = 0;
    int t = 0;
    while (g_run) {
        if (g_header && g_slots) {
            int w = g_header->width, h = g_header->height;
            uint32_t slot = 1 - g_header->active_slot.load();
            uint8_t* dst = g_slots + (size_t)slot * w * h * 4;
            memset(dst, 0, (size_t)w * h * 4);
            int box = w / 6;
            int bx = (t * 3) % (w > box ? (w - box) : 1);
            int by = h / 3;
            uint8_t r = (uint8_t)(64 + (g_reload * 47) % 191);
            uint8_t gg = 120, b = 220;
            for (int y = by; y < by + box && y < h; ++y)
                for (int x = bx; x < bx + box && x < w; ++x) {
                    uint32_t* px = (uint32_t*)(dst + (size_t)y * w * 4 + x * 4);
                    *px = 0xFF000000u | (r << 16) | (gg << 8) | b;
                }
            g_header->active_slot = slot;
            g_header->frame_seq = ++seq;
        }
        if (g_audio_on && g_audio != INVALID_HANDLE_VALUE) {
            float buf[512];
            for (int i = 0; i < 512; ++i) buf[i] = 0.2f * (float)std::sin(440.0 * 6.283185307179586 * (double)(t * 512 + i) / 48000.0);
            DWORD wr = 0;
            WriteFile(g_audio, buf, sizeof(buf), &wr, nullptr);
        }
        t++;
        Sleep(1000 / (g_fps > 0 ? g_fps : 30));
    }
    if (g_header) UnmapViewOfFile(g_header);
    if (g_shm) CloseHandle(g_shm);
    if (g_ctrl != INVALID_HANDLE_VALUE) CloseHandle(g_ctrl);
    if (g_audio != INVALID_HANDLE_VALUE) CloseHandle(g_audio);
    return 0;
}
