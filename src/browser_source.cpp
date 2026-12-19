#define NOMINMAX
#include "browser_source.h"
#include "settings.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <shellapi.h>

namespace z2z {

static HANDLE g_job = nullptr;

static bool is_ascii(const std::wstring& s) {
    for (wchar_t c : s) if ((unsigned)c > 0x7F) return false;
    return true;
}

// CEF 158 在非 ASCII 路径下 DIR_EXE 解析失败（CHECK 崩溃），
// 把运行库部署到 %LOCALAPPDATA%\z2z\browser 后从那里拉起。
static std::wstring ensure_ascii_browser(const std::wstring& src_exe) {
    if (is_ascii(src_exe)) return src_exe;
    wchar_t base[MAX_PATH] = {};
    DWORD bn = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (bn == 0 || bn >= MAX_PATH) return src_exe;
    std::wstring dst_dir = std::wstring(base) + L"\\z2z\\browser";
    std::wstring dst_exe = dst_dir + L"\\z2z_browser.exe";
    std::wstring dst_cef = dst_dir + L"\\libcef.dll";

    // 运行库只在 libcef.dll 缺失时整体复制一次（绝不重复搬 366 MB）
    if (GetFileAttributesW(dst_cef.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring src_dir = src_exe.substr(0, src_exe.find_last_of(L'\\'));
        CreateDirectoryW(dst_dir.c_str(), nullptr);
        std::wstring cmd = L"robocopy \"" + src_dir + L"\" \"" + dst_dir + L"\" /E /XO /NFL /NDL /NJH /NJS";
        _wsystem(cmd.c_str());
    }

    // 每次比较源/目标 exe 的大小与修改时间，不同则覆盖更新
    WIN32_FILE_ATTRIBUTE_DATA sa{}, da{};
    bool same = false;
    if (GetFileAttributesExW(src_exe.c_str(), GetFileExInfoStandard, &sa) &&
        GetFileAttributesExW(dst_exe.c_str(), GetFileExInfoStandard, &da)) {
        same = (sa.nFileSizeLow == da.nFileSizeLow && sa.nFileSizeHigh == da.nFileSizeHigh &&
                CompareFileTime(&sa.ftLastWriteTime, &da.ftLastWriteTime) == 0);
    }
    if (!same) CopyFileW(src_exe.c_str(), dst_exe.c_str(), FALSE);

    return GetFileAttributesW(dst_exe.c_str()) != INVALID_FILE_ATTRIBUTES ? dst_exe : src_exe;
}

static HANDLE ensure_job() {
    if (g_job) return g_job;
    g_job = CreateJobObjectW(nullptr, nullptr);
    if (g_job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK | JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
        SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    return g_job;
}

static std::wstring find_browser_exe(bool* ok) {
    // 1) 环境变量 Z2Z_BROWSER_HOST 优先
    wchar_t env[1024] = {};
    DWORD n = GetEnvironmentVariableW(L"Z2Z_BROWSER_HOST", env, 1024);
    if (n > 0 && n < 1024) {
        std::wstring e = ensure_ascii_browser(env);
        *ok = GetFileAttributesW(e.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (*ok) return e;
    }
    // 2) 便携目录 exe_dir\browser（非 ASCII 则同步到 %LOCALAPPDATA%\z2z\browser）
    std::wstring p = exe_dir() + L"\\browser\\z2z_browser.exe";
    p = ensure_ascii_browser(p);
    *ok = GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (*ok) return p;
    // 3) 默认安装目录 %LOCALAPPDATA%\z2z\browser
    wchar_t base[MAX_PATH] = {};
    DWORD bn = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (bn > 0 && bn < MAX_PATH) {
        std::wstring d = std::wstring(base) + L"\\z2z\\browser\\z2z_browser.exe";
        *ok = GetFileAttributesW(d.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (*ok) return d;
    }
    *ok = false;
    return p;
}

static std::string json_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back(c); }
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else o.push_back(c);
    }
    return o;
}

bool BrowserSource::init(ID3D11Device* dev, const BrowserProps& props) {
    shutdown();
    dev_ = dev;
    props_ = props;
    instance_id_ = (int)(uintptr_t)this & 0xFFFF;
    bool ok = false;
    std::wstring exe = find_browser_exe(&ok);
    available_ = ok;
    if (!ok) return false;
    gen_ = 1;
    char b[256];
    browser_ctrl_pipe_name(GetCurrentProcessId(), instance_id_, b, sizeof(b));
    ctrl_name_ = b;
    browser_audio_pipe_name(GetCurrentProcessId(), instance_id_, b, sizeof(b));
    audio_name_ = b;
    browser_shm_name(GetCurrentProcessId(), instance_id_, gen_, b, sizeof(b));
    shm_name_ = b;
    if (!spawn()) { shutdown(); return false; }
    return true;
}

void BrowserSource::shutdown() {
    if (ctrl_pipe_ != INVALID_HANDLE_VALUE) ctrl_write("{\"type\":\"shutdown\"}\n");
    running_ = false;
    if (proc_) WaitForSingleObject(proc_, 800);   // 给 CEF 优雅退出时间
    if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
    if (audio_thread_.joinable()) audio_thread_.join();
    kill_child();
    release_shm();
    dev_ = nullptr;
}

void BrowserSource::kill_child() {
    if (ctrl_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(ctrl_pipe_); ctrl_pipe_ = INVALID_HANDLE_VALUE; }
    if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
    if (proc_) {
        TerminateProcess(proc_, 1);
        WaitForSingleObject(proc_, 500);
        CloseHandle(proc_);
        proc_ = nullptr;
    }
}

void BrowserSource::stop_audio_thread() {
    running_ = false;
    if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
    if (audio_thread_.joinable()) { audio_thread_.join(); audio_thread_ = std::thread(); }
}

void BrowserSource::release_shm() {
    if (header_) { UnmapViewOfFile(header_); header_ = nullptr; slots_ = nullptr; }
    if (shm_) { CloseHandle(shm_); shm_ = nullptr; }
    shm_size_ = 0;
    last_frame_seq_ = 0;
}

void BrowserSource::ensure_shm(int w, int h) {
    if (w <= 0 || h <= 0) return;
    size_t slot = (size_t)w * h * 4;
    size_t need = sizeof(BrowserFrameHeader) + slot * 2;
    if (header_ && shm_size_ == need && header_->width == w && header_->height == h) return;
    release_shm();
    shm_size_ = need;
    std::wstring wn = wide_from_utf8(shm_name_);
    shm_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)need, wn.c_str());
    if (!shm_) return;
    void* v = MapViewOfFile(shm_, FILE_MAP_ALL_ACCESS, 0, 0, need);
    if (!v) { CloseHandle(shm_); shm_ = nullptr; return; }
    header_ = (BrowserFrameHeader*)v;
    slots_ = (uint8_t*)(header_ + 1);
    header_->magic = kBrowserMagic;
    header_->version = kBrowserVersion;
    header_->width = w; header_->height = h;
    header_->slot_stride = (uint32_t)(w * 4);
    header_->active_slot = 0;
    header_->frame_seq = 0;
}

void BrowserSource::ctrl_write(const std::string& json) {
    if (ctrl_pipe_ == INVALID_HANDLE_VALUE) return;
    OVERLAPPED ov{}; ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    if (!WriteFile(ctrl_pipe_, json.data(), (DWORD)json.size(), &written, &ov)) {
        if (GetLastError() == ERROR_IO_PENDING) {
            if (!GetOverlappedResult(ctrl_pipe_, &ov, &written, TRUE)) written = 0;
        } else {
            written = 0;
        }
    }
    CloseHandle(ov.hEvent);
}

void BrowserSource::send_config() {
    char c[8192];
    std::snprintf(c, sizeof(c),
        "{\"type\":\"config\",\"url\":\"%s\",\"local_file\":%s,\"width\":%d,\"height\":%d,\"fps\":%d,\"custom_css\":\"%s\",\"control_audio\":%s,\"shm_name\":\"%s\"}\n",
        json_escape(props_.url).c_str(),
        props_.local_file ? "true" : "false",
        props_.width, props_.height,
        props_.use_custom_fps ? props_.fps : 30,
        json_escape(props_.custom_css).c_str(),
        json_escape(props_.control_audio ? "true" : "false").c_str(),
        json_escape(shm_name_).c_str());
    ctrl_write(c);
}

bool BrowserSource::spawn() {
    running_ = true;
    ctrl_pipe_ = CreateNamedPipeA(ctrl_name_.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                  1, 4096, 4096, 0, nullptr);
    if (ctrl_pipe_ == INVALID_HANDLE_VALUE) return false;
    if (props_.control_audio) {
        audio_pipe_ = CreateNamedPipeA(audio_name_.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1, 65536, 65536, 0, nullptr);
    }

    bool ok = false;
    std::wstring exe = find_browser_exe(&ok);
    if (!ok) { CloseHandle(ctrl_pipe_); ctrl_pipe_ = INVALID_HANDLE_VALUE; return false; }

    ensure_shm(props_.width, props_.height);

    // 命名参数（与 Start-Process 底层一致的 ShellExecuteExW 拉起）
    std::wstring params = L"--z2z-ctrl=" + wide_from_utf8(ctrl_name_)
                        + L" --z2z-audio=" + wide_from_utf8(audio_name_)
                        + L" --z2z-shm=" + wide_from_utf8(shm_name_);
    std::wstring exe_dir = exe.substr(0, exe.find_last_of(L'\\'));

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.lpDirectory = exe_dir.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        CloseHandle(ctrl_pipe_); ctrl_pipe_ = INVALID_HANDLE_VALUE;
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        return false;
    }
    proc_ = sei.hProcess;
    if (HANDLE j = ensure_job()) AssignProcessToJobObject(j, proc_);   // 失败不中断

    // 等待子进程连接控制管道（OVERLAPPED + 同时监听子进程句柄，10 秒超时防死锁）
    OVERLAPPED ov{}; ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    BOOL conn = ConnectNamedPipe(ctrl_pipe_, &ov);
    if (!conn) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            HANDLE h2[2] = { ov.hEvent, proc_ };
            DWORD r = WaitForMultipleObjects(2, h2, FALSE, 10000);
            if (r == WAIT_OBJECT_0) conn = TRUE;
            else {
                DWORD cec = 0; GetExitCodeProcess(proc_, &cec);
                fprintf(stderr, "[HOST] ConnectNamedPipe fail r=%lu child_exit=%lu\n", (unsigned long)r, (unsigned long)cec);
                CloseHandle(ov.hEvent); kill_child(); return false;
            }
        } else if (err == ERROR_PIPE_CONNECTED) {
            conn = TRUE;
        }
    }
    CloseHandle(ov.hEvent);

    send_config();

    if (props_.control_audio && audio_pipe_ != INVALID_HANDLE_VALUE) {
        ring_.resize(kRingFloats);
        audio_thread_ = std::thread(&BrowserSource::audio_thread, this);
    }
    return true;
}

void BrowserSource::audio_thread() {
    if (audio_pipe_ == INVALID_HANDLE_VALUE) return;
    OVERLAPPED ov{}; ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    BOOL c = ConnectNamedPipe(audio_pipe_, &ov);
    if (!c) {
        DWORD e = GetLastError();
        if (e == ERROR_IO_PENDING) {
            for (;;) {
                if (!running_) { CloseHandle(ov.hEvent); return; }
                DWORD r = WaitForSingleObject(ov.hEvent, 50);
                if (r == WAIT_OBJECT_0) { c = TRUE; break; }
                if (r == WAIT_FAILED) { CloseHandle(ov.hEvent); return; }
            }
        } else if (e == ERROR_PIPE_CONNECTED) c = TRUE;
        else { CloseHandle(ov.hEvent); return; }
    }
    CloseHandle(ov.hEvent);

    float buf[4096];
    while (running_) {
        DWORD n = 0;
        if (!ReadFile(audio_pipe_, buf, sizeof(buf), &n, nullptr) || n == 0) break;
        size_t samples = n / 4;
        float peakL = 0, peakR = 0;
        std::lock_guard<std::mutex> lk(ring_mtx_);
        size_t cap = ring_.size();
        for (size_t i = 0; i < samples; ++i) {
            size_t wp = (ring_head_ + ring_count_) % cap;
            ring_[wp] = buf[i];
            if (ring_count_ < cap) ring_count_++;
            else ring_head_ = (ring_head_ + 1) % cap;
            if ((i & 1) == 0) { if (buf[i] > peakL) peakL = buf[i]; }
            else { if (buf[i] > peakR) peakR = buf[i]; }
        }
        level_l_ = level_l_.load() * 0.9f < peakL ? peakL : level_l_.load() * 0.9f;
        level_r_ = level_r_.load() * 0.9f < peakR ? peakR : level_r_.load() * 0.9f;
    }
}

void BrowserSource::set_active(bool a) {
    bool was = active_.exchange(a);
    if (a) {
        if (!proc_) spawn();   // shutdown_when_inactive 关闭后重新拉起
        if (!was && props_.refresh_on_activate) reload();
    } else {
        if (props_.shutdown_when_inactive) {
            stop_audio_thread();
            kill_child();
        }
    }
}

void BrowserSource::apply_props(const BrowserProps& p) {
    BrowserProps old = props_;
    bool audio_changed = (p.control_audio != old.control_audio);
    bool dims_changed = (p.width != old.width || p.height != old.height);
    props_ = p;
    if (dims_changed) {
        gen_++;
        char b[256];
        browser_shm_name(GetCurrentProcessId(), instance_id_, gen_, b, sizeof(b));
        shm_name_ = b;
    }
    if (dims_changed || audio_changed) {
        // 需要重启子进程
        if (proc_) {
            stop_audio_thread();
            kill_child();
        }
        if (active_) spawn();
    } else {
        // 仅 URL/CSS/FPS 变化：发完整 config，不重启
        send_config();
    }
}

void BrowserSource::reload() {
    if (ctrl_pipe_ != INVALID_HANDLE_VALUE) ctrl_write("{\"type\":\"reload\"}\n");
}

void BrowserSource::present(ID3D11DeviceContext* ctx) {
    if (!header_ || !slots_ || !ctx) return;
    uint64_t seq = header_->frame_seq.load(std::memory_order_acquire);
    if (seq == last_frame_seq_) return;
    last_frame_seq_ = seq;
    uint32_t slot = header_->active_slot.load(std::memory_order_acquire);
    int w = header_->width, h = header_->height;
    if (w <= 0 || h <= 0) return;
    const uint8_t* src = slots_ + (size_t)slot * (size_t)w * h * 4;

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
    if (!tex_) return;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        for (int row = 0; row < h; ++row)
            std::memcpy((uint8_t*)m.pData + (size_t)row * m.RowPitch, src + (size_t)row * w * 4, (size_t)w * 4);
        ctx->Unmap(tex_, 0);
    }
    width = w; height = h;
}

void BrowserSource::read_audio(float* dst, size_t frames) {
    size_t need = frames * 2;
    std::lock_guard<std::mutex> lk(ring_mtx_);
    size_t got = need < ring_count_ ? need : ring_count_;
    size_t cap = ring_.size();
    for (size_t i = 0; i < got; ++i) dst[i] = ring_[(ring_head_ + i) % cap];
    ring_head_ = (ring_head_ + got) % cap;
    ring_count_ -= got;
    for (size_t i = got; i < need; ++i) dst[i] = 0.0f;
}

} // namespace z2z
