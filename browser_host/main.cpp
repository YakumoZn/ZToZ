// Z2z Browser Source —— CEF 离屏渲染子进程（阶段 2）。
#include <windows.h>
#include <shellapi.h>
#include <atomic>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <mutex>
#include <cwchar>

#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_render_handler.h"
#include "include/cef_load_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_audio_handler.h"
#include "include/cef_command_line.h"
#include "include/wrapper/cef_helpers.h"

#include "browser_ipc.h"
#include "nlohmann/json.hpp"

using namespace z2z;
using json = nlohmann::json;

// ---- 全局状态 ----
static std::atomic<bool> g_running{true};
static CefRefPtr<CefBrowser> g_browser;

static HANDLE g_ctrl = INVALID_HANDLE_VALUE;
static HANDLE g_audio = INVALID_HANDLE_VALUE;
static HANDLE g_shm = nullptr;
static BrowserFrameHeader* g_header = nullptr;
static uint8_t* g_slots = nullptr;
static std::string g_shm_name;
static uint64_t g_frame_seq = 0;

static int g_w = 800, g_h = 600, g_fps = 30;
static bool g_control_audio = false;
static int g_channels = 0;
static std::string g_url = "about:blank";
static std::string g_custom_css;
static bool g_local_file = false;

static std::string g_ctrl_name, g_audio_name;

// ---- 工具 ----
static void blog(const char*, ...) {}
static std::string local_file_to_url(const std::string& path) {
    std::string p;
    for (char c : path) p += (c == '\\') ? '/' : c;
    std::string out = "file:///";
    for (unsigned char c : p) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '/' || c == ':' || c == '.' || c == '-' || c == '_' || c == '~') {
            out += (char)c;
        } else {
            char hx[4]; snprintf(hx, sizeof(hx), "%%%02X", c); out += hx;
        }
    }
    return out;
}

static std::string js_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c == '\'') o += "\\'";
        else if (c == '"') o += "\\\"";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o += c;
    }
    return o;
}

static void inject_css() {
    if (!g_browser || g_custom_css.empty()) return;
    std::string js =
        "(function(){var s=document.getElementById('z2z-custom-css');"
        "if(!s){s=document.createElement('style');s.id='z2z-custom-css';document.head.appendChild(s);}"
        "s.textContent='" + js_escape(g_custom_css) + "';})();";
    g_browser->GetMainFrame()->ExecuteJavaScript(js, "", 0);
}

// ---- 共享内存 ----
static void open_shm(const std::string& name, int w, int h) {
    if (g_header) { UnmapViewOfFile(g_header); g_header = nullptr; g_slots = nullptr; }
    if (g_shm) { CloseHandle(g_shm); g_shm = nullptr; }
    g_w = w; g_h = h;
    size_t need = sizeof(BrowserFrameHeader) + (size_t)w * h * 4 * 2;
    g_shm = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!g_shm) return;
    void* v = MapViewOfFile(g_shm, FILE_MAP_ALL_ACCESS, 0, 0, need);
    if (!v) { CloseHandle(g_shm); g_shm = nullptr; return; }
    g_header = (BrowserFrameHeader*)v;
    g_slots = (uint8_t*)(g_header + 1);
    if (g_header->magic != kBrowserMagic) {   // 仅校验 magic，不重置 frame_seq
        UnmapViewOfFile(v); g_header = nullptr; g_slots = nullptr;
        CloseHandle(g_shm); g_shm = nullptr;
    }
}

static void paint_to_shm(const void* buffer, int w, int h) {
    if (!g_header || !g_slots) return;
    if (w != g_header->width || h != g_header->height) return;   // 校验尺寸，防越界
    uint32_t slot = 1 - g_header->active_slot.load(std::memory_order_acquire);
    uint8_t* dst = g_slots + (size_t)slot * w * h * 4;
    memcpy(dst, buffer, (size_t)w * h * 4);
    g_header->active_slot.store(slot, std::memory_order_release);
    g_header->frame_seq.store(++g_frame_seq, std::memory_order_release);
}

// ---- 音频写入 ----
static void write_audio_planar(const float* const* data, int frames) {
    if (g_audio == INVALID_HANDLE_VALUE) return;
    if (!data || g_channels < 1) return;
    static std::vector<float> inter;
    inter.resize((size_t)frames * 2);
    if (g_channels >= 2) {
        for (int i = 0; i < frames; ++i) { inter[i * 2] = data[0][i]; inter[i * 2 + 1] = data[1][i]; }
    } else {   // 单声道兼容
        for (int i = 0; i < frames; ++i) { inter[i * 2] = data[0][i]; inter[i * 2 + 1] = data[0][i]; }
    }
    DWORD wr = 0;
    WriteFile(g_audio, inter.data(), (DWORD)(inter.size() * 4), &wr, nullptr);
}

// ---- CEF 处理器 ----
class RenderHandler : public CefRenderHandler {
public:
    void GetViewRect(CefRefPtr<CefBrowser> b, CefRect& rect) override { rect = CefRect(0, 0, g_w, g_h); }
    void OnPaint(CefRefPtr<CefBrowser> b, PaintElementType t, const RectList& r,
                 const void* buffer, int w, int h) override {
        if (t == PET_VIEW) paint_to_shm(buffer, w, h);
    }
    IMPLEMENT_REFCOUNTING(RenderHandler);
};

class AudioHandler : public CefAudioHandler {
public:
    bool GetAudioParameters(CefRefPtr<CefBrowser> b, CefAudioParameters& p) override {
        if (!g_control_audio) return false;
        p.channel_layout = CEF_CHANNEL_LAYOUT_STEREO;
        p.sample_rate = 48000;
        p.frames_per_buffer = 1024;
        return true;
    }
    void OnAudioStreamStarted(CefRefPtr<CefBrowser> b, const CefAudioParameters& p, int channels) override { g_channels = channels; }
    void OnAudioStreamPacket(CefRefPtr<CefBrowser> b, const float** data, int frames, int64_t pts) override {
        write_audio_planar(data, frames);
    }
    void OnAudioStreamStopped(CefRefPtr<CefBrowser> b) override {}
    void OnAudioStreamError(CefRefPtr<CefBrowser> b, const CefString& message) override {}
    IMPLEMENT_REFCOUNTING(AudioHandler);
};

class LoadHandler : public CefLoadHandler {
public:
    void OnLoadEnd(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> f, int code) override {
        if (f->IsMain()) inject_css();
    }
    IMPLEMENT_REFCOUNTING(LoadHandler);
};

class LifeSpanHandler : public CefLifeSpanHandler {
public:
    void OnAfterCreated(CefRefPtr<CefBrowser> b) override { g_browser = b; }
    bool DoClose(CefRefPtr<CefBrowser> b) override { return false; }
    void OnBeforeClose(CefRefPtr<CefBrowser> b) override {
        g_browser = nullptr;
        CefQuitMessageLoop();
    }
    IMPLEMENT_REFCOUNTING(LifeSpanHandler);
};

class Client : public CefClient {
public:
    Client()
        : render_(new RenderHandler()), load_(new LoadHandler()),
          life_(new LifeSpanHandler()), audio_(new AudioHandler()) {}
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return render_; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return load_; }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return life_; }
    CefRefPtr<CefAudioHandler> GetAudioHandler() override { return audio_; }
private:
    CefRefPtr<RenderHandler> render_;
    CefRefPtr<LoadHandler> load_;
    CefRefPtr<LifeSpanHandler> life_;
    CefRefPtr<AudioHandler> audio_;
    IMPLEMENT_REFCOUNTING(Client);
};

class App : public CefApp {
public:
    IMPLEMENT_REFCOUNTING(App);
};

// ---- 跨线程命令（UI 线程执行） ----
struct Cfg {
    std::string url, css, shm;
    int w = 0, h = 0, fps = 0;
    bool control_audio = false, local_file = false;
};

static std::mutex g_cmd_mtx;
static std::vector<Cfg> g_cmdq;

// 在 UI 线程应用配置：仅变化项才触发对应动作
static void apply_cfg(const Cfg& c) {
    bool url_changed = (c.url != g_url);
    bool css_changed = (c.css != g_custom_css);
    bool dims_changed = (c.w != g_w || c.h != g_h || c.shm != g_shm_name);
    bool fps_changed = (c.fps != g_fps);

    g_url = c.url; g_local_file = c.local_file; g_custom_css = c.css; g_control_audio = c.control_audio;

    if (dims_changed) {
        g_w = c.w; g_h = c.h; g_shm_name = c.shm;
        open_shm(c.shm, c.w, c.h);
        if (g_browser) g_browser->GetHost()->WasResized();
    }
    if (fps_changed) {
        g_fps = c.fps;
        if (g_browser) g_browser->GetHost()->SetWindowlessFrameRate(c.fps);
    }
    if (url_changed && g_browser) g_browser->GetMainFrame()->LoadURL(c.url);
    if (css_changed) inject_css();
}

class CmdTask : public CefTask {
public:
    void Execute() override {
        for (;;) {
            Cfg c;
            { std::lock_guard<std::mutex> lk(g_cmd_mtx);
              if (g_cmdq.empty()) return;
              c = g_cmdq.front(); g_cmdq.erase(g_cmdq.begin()); }
            apply_cfg(c);
        }
    }
    IMPLEMENT_REFCOUNTING(CmdTask);
};

static void post_cfg(Cfg c) {
    { std::lock_guard<std::mutex> lk(g_cmd_mtx); g_cmdq.push_back(std::move(c)); }
    CefPostTask(TID_UI, new CmdTask());
}

class ReloadTask : public CefTask {
public:
    void Execute() override { if (g_browser) g_browser->ReloadIgnoreCache(); }
    IMPLEMENT_REFCOUNTING(ReloadTask);
};

class ShutdownTask : public CefTask {
public:
    void Execute() override { if (g_browser) g_browser->GetHost()->CloseBrowser(true); else CefQuitMessageLoop(); }
    IMPLEMENT_REFCOUNTING(ShutdownTask);
};

// ---- 控制管道 ----
static Cfg parse_cfg_line(const std::string& line, const Cfg& cur) {
    Cfg c = cur;
    json j = json::parse(line, nullptr, false);
    if (j.is_discarded() || j.value("type", "") != "config") return c;
    c.w = j.value("width", cur.w);
    c.h = j.value("height", cur.h);
    c.fps = j.value("fps", cur.fps);
    c.control_audio = j.value("control_audio", cur.control_audio);
    c.shm = j.value("shm_name", cur.shm);
    c.css = j.value("custom_css", cur.css);
    c.local_file = j.value("local_file", cur.local_file);
    if (j.contains("url")) {
        std::string u = j.value("url", std::string());
        c.url = c.local_file ? local_file_to_url(u) : u;
    }
    return c;
}

static void ctrl_thread() {
    char buf[16384];
    std::string pending;
    while (g_running) {
        char tmp[4096]; DWORD n = 0;
        if (!ReadFile(g_ctrl, tmp, sizeof(tmp) - 1, &n, nullptr) || n == 0) break;
        tmp[n] = 0; pending += tmp;
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            if (line.empty()) continue;
            json j = json::parse(line, nullptr, false);
            if (j.is_discarded()) continue;
            std::string type = j.value("type", "");
            if (type == "config") {
                Cfg cur; cur.url = g_url; cur.css = g_custom_css; cur.shm = g_shm_name;
                cur.w = g_w; cur.h = g_h; cur.fps = g_fps; cur.control_audio = g_control_audio; cur.local_file = g_local_file;
                post_cfg(parse_cfg_line(line, cur));
            } else if (type == "reload") {
                CefPostTask(TID_UI, new ReloadTask());
            } else if (type == "shutdown") {
                g_running = false;
                CefPostTask(TID_UI, new ShutdownTask());
            }
        }
    }
}

// ---- 入口 ----
static std::string named_arg(const wchar_t* name) {
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::string v;
    std::wstring prefix = std::wstring(L"--") + name + L"=";
    for (int i = 0; i < argc; ++i) {
        std::wstring a(argv[i]);
        if (a.rfind(prefix, 0) == 0) { v.assign(a.begin() + prefix.size(), a.end()); break; }
    }
    if (argv) LocalFree(argv);
    return v;
}

static void blog_abs(const char* fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    wchar_t mod[MAX_PATH]; GetModuleFileNameW(nullptr, mod, MAX_PATH);
    std::wstring d(mod); size_t s = d.find_last_of(L'\\'); if (s != std::wstring::npos) d = d.substr(0, s);
    size_t s2 = d.find_last_of(L'\\'); if (s2 != std::wstring::npos) d = d.substr(0, s2);
    std::wstring p = d + L"\\boot.log";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, 0, OPEN_ALWAYS, 0, 0);
    if (h != INVALID_HANDLE_VALUE) {
        SetFilePointer(h, 0, 0, FILE_END);
        DWORD w = 0; WriteFile(h, b, (DWORD)strlen(b), &w, 0); WriteFile(h, "\n", 1, &w, 0); CloseHandle(h);
    }
}

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int) {
    (void)hInstance;
    g_ctrl_name = named_arg(L"z2z-ctrl");
    g_audio_name = named_arg(L"z2z-audio");
    g_shm_name = named_arg(L"z2z-shm");

    wchar_t modpath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, modpath, MAX_PATH);
    std::wstring exe_dir(modpath);
    size_t sl = exe_dir.find_last_of(L'\\');
    if (sl != std::wstring::npos) exe_dir = exe_dir.substr(0, sl);
    // z2z 根目录 = exe 目录的父目录（不依赖 LOCALAPPDATA 环境变量）
    std::wstring z2zdir = exe_dir;
    size_t sl2 = z2zdir.find_last_of(L'\\');
    if (sl2 != std::wstring::npos) z2zdir = z2zdir.substr(0, sl2);
    CreateDirectoryW(z2zdir.c_str(), nullptr);
    blog_abs("[0] enter ctrl=%s shm=%s", g_ctrl_name.c_str(), g_shm_name.c_str());

    CefMainArgs main_args(hInstance);
    CefRefPtr<App> app = new App();

    int exit_code = CefExecuteProcess(main_args, app.get(), nullptr);
    blog_abs("[1] CefExecuteProcess=%d", exit_code);
    if (exit_code >= 0) return exit_code;

    // ---- 握手提前：CefInitialize 之前连接控制管道并读首行 config（1ms 完成）----
    if (!g_ctrl_name.empty()) {
        g_ctrl = CreateFileA(g_ctrl_name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        blog_abs("[2] ctrl handle=%p err=%lu", (void*)g_ctrl, (unsigned long)GetLastError());
    }
    Cfg init;
    init.url = g_url; init.css = g_custom_css; init.shm = g_shm_name;
    init.w = g_w; init.h = g_h; init.fps = g_fps; init.control_audio = g_control_audio; init.local_file = g_local_file;
    if (g_ctrl != INVALID_HANDLE_VALUE) {
        char first[8192]; std::string line;
        DWORD n = 0;
        if (ReadFile(g_ctrl, first, sizeof(first) - 1, &n, nullptr) && n > 0) {
            first[n] = 0; line = first;
            size_t nl = line.find('\n');
            if (nl != std::string::npos) line = line.substr(0, nl);
            init = parse_cfg_line(line, init);
        }
    }
    g_url = init.url; g_local_file = init.local_file; g_custom_css = init.css;
    g_control_audio = init.control_audio; g_w = init.w; g_h = init.h; g_fps = init.fps; g_shm_name = init.shm;
    blog_abs("[3] pre-init url=%s w=%d h=%d fps=%d audio=%d", g_url.c_str(), g_w, g_h, g_fps, (int)g_control_audio);

    CefSettings settings;
    settings.windowless_rendering_enabled = true;
    settings.no_sandbox = true;
    settings.multi_threaded_message_loop = false;
    settings.log_severity = LOGSEVERITY_WARNING;
    CefString(&settings.log_file).FromWString((exe_dir + L"\\cef.log").c_str());

    CefString(&settings.resources_dir_path).FromWString(exe_dir.c_str());
    CefString(&settings.locales_dir_path).FromWString((exe_dir + L"\\locales").c_str());
    CefString(&settings.browser_subprocess_path).FromWString(modpath);

    // root_cache_path：exe_dir 下的 cache（纯 ASCII，无环境变量依赖）
    std::wstring cachedir = exe_dir + L"\\cache";
    std::wstring cache = cachedir + L"\\p_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(cachedir.c_str(), nullptr);
    CreateDirectoryW(cache.c_str(), nullptr);
    CefString(&settings.root_cache_path).FromWString(cache.c_str());
    CefString(&settings.cache_path).FromString("");

    blog_abs("[4] calling CefInitialize");
    if (!CefInitialize(main_args, settings, app.get(), nullptr)) {
        blog_abs("[4] CefInitialize FAILED exit=%d", CefGetExitCode());
        return 1;
    }
    blog_abs("[4] CefInitialize OK");

    open_shm(g_shm_name, g_w, g_h);
    if (g_control_audio && !g_audio_name.empty())
        g_audio = CreateFileA(g_audio_name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);

    CefWindowInfo info;
    info.SetAsWindowless(nullptr);
    info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
    CefBrowserSettings bs;
    bs.background_color = 0;
    bs.windowless_frame_rate = g_fps;
    CefRefPtr<Client> client = new Client();
    CefBrowserHost::CreateBrowser(info, client.get(), g_url, bs, nullptr, nullptr);

    std::thread ctrl(ctrl_thread);
    CefRunMessageLoop();

    g_running = false;
    if (g_ctrl != INVALID_HANDLE_VALUE) { CloseHandle(g_ctrl); g_ctrl = INVALID_HANDLE_VALUE; }
    if (ctrl.joinable()) ctrl.join();
    if (g_audio != INVALID_HANDLE_VALUE) { CloseHandle(g_audio); g_audio = INVALID_HANDLE_VALUE; }
    CefShutdown();
    if (g_header) { UnmapViewOfFile(g_header); g_header = nullptr; g_slots = nullptr; }
    if (g_shm) { CloseHandle(g_shm); g_shm = nullptr; }
    return 0;
}
