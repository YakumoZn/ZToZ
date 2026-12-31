// Z2z v0.4.0 阶段 1B —— 主程序虚拟摄像机输出后端实现。
// 双缓冲 staging 异步读回合帧（R8G8B8A8 = RGBA）→ BT.709 Limited NV12 → 三槽共享内存；
// 与 FFmpeg 本地录屏完全独立。含双位宽驱动注册状态检测与单次 UAC 注册/卸载。
#include "vcam_output.h"
#include "settings.h"
#include <shellapi.h>
#include <cstring>
#include <cstdio>
#include <cwchar>

namespace z2z {

namespace {

// 虚拟摄像机 CLSID（与 vcam/vcam_filter.h 的 CLSID_Z2zVirtualCam 一致）
// 直接读 HKLM\SOFTWARE\Classes（机器级全局注册，管理员 OBS 必能搜到），避开 HKCU 视图
const wchar_t* kClsidKey = L"SOFTWARE\\Classes\\CLSID\\{6B1D2C3A-4E5F-4A6B-8C7D-9E0F1A2B3C4D}\\InprocServer32";

// 大小写不敏感路径比较
bool same_path(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

// 检查 DLL 文件是否存在
bool dll_exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// 读取某视图（64/32）下 InprocServer32 默认值，严格裁剪末尾 \0 并去外层双引号
bool read_clsid_value(REGSAM sam, std::wstring& out) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kClsidKey, 0, KEY_READ | sam, &hk) != ERROR_SUCCESS)
        return false;
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf);
    LONG r = RegQueryValueExW(hk, nullptr, nullptr, nullptr, (BYTE*)buf, &sz);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return false;
    const size_t len = wcsnlen(buf, sizeof(buf) / sizeof(buf[0])); // 裁尾零
    std::wstring s(buf, len);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"')
        s = s.substr(1, s.size() - 2); // 去外层双引号
    out = s;
    return true;
}

// 当前进程是否已提权（管理员）
bool is_elevated() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION elev{};
    DWORD sz = 0;
    const BOOL ok = GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &sz);
    CloseHandle(tok);
    return ok && elev.TokenIsElevated != 0;
}

// CreateProcessW 直调单个 regsvr32（lpApplicationName=完整路径，绝不经过 cmd.exe）
bool run_regsvr_one(const std::wstring& regsvr, const std::wstring& dll, bool unregister) {
    std::wstring cmdline = L"regsvr32.exe /s ";
    if (unregister) cmdline += L"/u ";
    cmdline += L'"';
    cmdline += dll;
    cmdline += L'"';
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(regsvr.c_str(), buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

} // namespace

bool VcamOutput::init(ID3D11Device* dev) {
    dev_ = dev;
    return dev_ != nullptr;
}

void VcamOutput::shutdown() {
    stop();
    dev_ = nullptr;
}

std::wstring VcamOutput::vcam64_path() {
    return exe_dir() + L"\\z2z_vcam64.dll";
}

std::wstring VcamOutput::vcam32_path() {
    return exe_dir() + L"\\z2z_vcam32.dll";
}

bool VcamOutput::start() {
    if (running_) return true;
    if (!dev_) return false;

    // 创建/打开会话级命名共享内存（Local\Z2zVirtualCamVideo）
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                  0, z2z_vcam::kTotalBytes, z2z_vcam::kSharedMemName);
    if (!m) return false;
    void* p = MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, z2z_vcam::kTotalBytes);
    if (!p) { CloseHandle(m); return false; }

    mapping_ = m;
    header_ = (z2z_vcam::VcamHeader*)p;
    z2z_vcam::vcam_init_slots(header_);
    header_->state = z2z_vcam::kStateStreaming;

    sw_ = 0; sh_ = 0;            // 强制首帧重建 staging
    first_frame_ = true;
    write_slot_ = 0;
    running_ = true;
    return true;
}

void VcamOutput::stop() {
    if (header_) {
        header_->state = z2z_vcam::kStateStandby; // 让 OBS 平滑切回待机画面
        MemoryBarrier();
        UnmapViewOfFile(header_);
        header_ = nullptr;
    }
    if (mapping_) { CloseHandle(mapping_); mapping_ = nullptr; }
    running_ = false;
    out_w_ = 0; out_h_ = 0;
    for (int i = 0; i < 2; ++i) {
        if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; }
    }
    sw_ = 0; sh_ = 0;
}

void VcamOutput::rebuild_staging(UINT w, UINT h) {
    for (int i = 0; i < 2; ++i) {
        if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; }
    }
    sw_ = sh_ = 0;
    if (!dev_ || w == 0 || h == 0) return;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   // 与 scene_tex 一致（RGBA）
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int i = 0; i < 2; ++i)
        dev_->CreateTexture2D(&td, nullptr, &staging_[i]);
    if (!staging_[0] || !staging_[1]) {
        for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
        return;
    }
    sw_ = w; sh_ = h;
}

// RGBA (R8G8B8A8, 内存序 R,G,B,A) → BT.709 Limited Range NV12（Y 16..235, UV 16..240）
void VcamOutput::rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12) {
    uint8_t* yp = nv12;
    uint8_t* uvp = nv12 + (size_t)w * h;

    // 亮度：逐像素（定点 ×4096）
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* row = rgba + (size_t)y * row_pitch;
        uint8_t* yrow = yp + (size_t)y * w;
        for (UINT x = 0; x < w; ++x) {
            const int r = row[x * 4 + 0];
            const int g = row[x * 4 + 1];
            const int b = row[x * 4 + 2];
            int Y = (748 * r + 2516 * g + 254 * b + 65536 + 2048) >> 12; // +16<<12
            if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
            yrow[x] = (uint8_t)Y;
        }
    }

    // 色度：2x2 块平均 RGB 后转 UV
    for (UINT by = 0; by < h / 2; ++by) {
        for (UINT bx = 0; bx < w / 2; ++bx) {
            const UINT x0 = bx * 2, y0 = by * 2;
            int sr = 0, sg = 0, sb = 0;
            for (UINT dy = 0; dy < 2; ++dy) {
                const uint8_t* row = rgba + (size_t)(y0 + dy) * row_pitch;
                for (UINT dx = 0; dx < 2; ++dx) {
                    sr += row[(x0 + dx) * 4 + 0];
                    sg += row[(x0 + dx) * 4 + 1];
                    sb += row[(x0 + dx) * 4 + 2];
                }
            }
            const int ar = sr / 4, ag = sg / 4, ab = sb / 4;
            int U = (-412 * ar - 1387 * ag + 1799 * ab + 524288 + 2048) >> 12; // +128<<12
            int V = (1799 * ar - 1634 * ag - 165 * ab + 524288 + 2048) >> 12;
            if (U < 16) U = 16; else if (U > 240) U = 240;
            if (V < 16) V = 16; else if (V > 240) V = 240;
            uint8_t* uv = uvp + (size_t)by * w + bx * 2;
            uv[0] = (uint8_t)U;
            uv[1] = (uint8_t)V;
        }
    }
}

void VcamOutput::capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex,
                               int w, int h, int fps) {
    if (!running_ || !header_ || !ctx || !scene_tex) return;
    if (w <= 0 || h <= 0) return;
    D3D11_TEXTURE2D_DESC sd{};
    scene_tex->GetDesc(&sd);
    const UINT cw = sd.Width, ch = sd.Height;
    if (cw == 0 || ch == 0 || sd.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;

    // 画布尺寸变化：按 scene_tex 真实尺寸重建 staging（虚拟摄像机允许热跟随）。
    if (cw != sw_ || ch != sh_) {
        rebuild_staging(cw, ch);
        if (sw_ != cw || sh_ != ch || !staging_[0] || !staging_[1]) return;
        out_w_ = cw & ~1u;  // 宽高向下取偶
        out_h_ = ch & ~1u;
        if (out_w_ < 2) out_w_ = 2;
        if (out_h_ < 2) out_h_ = 2;
        if (out_w_ > z2z_vcam::kMaxWidth)  out_w_ = z2z_vcam::kMaxWidth;
        if (out_h_ > z2z_vcam::kMaxHeight) out_h_ = z2z_vcam::kMaxHeight;
        nv12_.resize((size_t)out_w_ * out_h_ * 3 / 2);
    }
    if (!staging_[0] || !staging_[1]) return;

    // 双缓冲异步读回：本帧 CopyResource 写槽 N，Map 读上一帧已就绪槽 N^1
    const int prev = 1 - cur_;
    ctx->CopyResource(staging_[cur_], scene_tex);
    if (!first_frame_) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging_[prev], 0, D3D11_MAP_READ, 0, &mapped))) {
            // 只转换偶数子区域（忽略可能存在的奇数列/行）
            rgba_to_nv12((const uint8_t*)mapped.pData, mapped.RowPitch, out_w_, out_h_, nv12_.data());
            ctx->Unmap(staging_[prev], 0);

            // 写入三槽协议（无锁）：写像素 -> 槽元信息 -> 屏障 -> 序号；状态=1
            write_slot_ = (write_slot_ + 1) % z2z_vcam::kSlotCount;
            header_->state = z2z_vcam::kStateStreaming;
            const uint32_t interval = (fps > 0) ? (uint32_t)((10000000LL + fps / 2) / fps) : 333333u;
            z2z_vcam::vcam_publish(header_, write_slot_, nv12_.data(), out_w_, out_h_, interval);
        }
    }
    first_frame_ = false;
    cur_ = 1 - cur_;
}

VcamRegState VcamOutput::check_registration() const {
    const std::wstring p64 = vcam64_path();
    const std::wstring p32 = vcam32_path();
    if (!dll_exists(p64) || !dll_exists(p32)) return VcamRegState::MissingDll;

    std::wstring r64, r32;
    const bool ok64 = read_clsid_value(KEY_WOW64_64KEY, r64);
    const bool ok32 = read_clsid_value(KEY_WOW64_32KEY, r32);
    if (!ok64 || !ok32) return VcamRegState::NotRegistered;
    if (!same_path(r64, p64) || !same_path(r32, p32)) return VcamRegState::StalePath;
    return VcamRegState::Ready;
}

bool VcamOutput::run_regsvr32(bool unregister) {
    last_error_.clear();
    if (!dll_exists(vcam64_path()) || !dll_exists(vcam32_path())) {
        last_error_ = "DLL missing";
        return false;
    }

    if (is_elevated()) {
        // 已提权：直接静默直调，不弹任何 UAC
        if (!vcam_exec_regsvr_direct(unregister)) {
            last_error_ = "regsvr32 returned non-zero exit code";
            std::printf("[vcam] regsvr: %s\n", last_error_.c_str());
        }
    } else {
        // 未提权：单次 UAC 自提权重启自身（带 --vcam-register / --vcam-unregister）
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring param = unregister ? L"--vcam-unregister" : L"--vcam-register";

        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = exe;                 // 自身 exe（char 数组，生命周期覆盖调用）
        sei.lpParameters = param.c_str(); // std::wstring 生命周期覆盖调用
        sei.nShow = SW_HIDE;

        if (!ShellExecuteExW(&sei)) {
            last_error_ = (GetLastError() == ERROR_CANCELLED)
                              ? "user cancelled UAC"
                              : "ShellExecuteEx(runas) failed";
            std::printf("[vcam] regsvr: %s\n", last_error_.c_str());
            return false;
        }
        if (sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 15000);
            CloseHandle(sei.hProcess);
        }
    }

    // 读回真实状态（绝不假成功）
    const VcamRegState st = check_registration();
    if (unregister) {
        if (st != VcamRegState::NotRegistered && last_error_.empty())
            last_error_ = "unregister: CLSID still present";
        return st == VcamRegState::NotRegistered;
    }
    if (st != VcamRegState::Ready && last_error_.empty())
        last_error_ = "register: path mismatch or not registered";
    return st == VcamRegState::Ready;
}

bool VcamOutput::register_drivers() {
    return run_regsvr32(false);
}

bool VcamOutput::unregister_drivers() {
    return run_regsvr32(true);
}

// 静默直调 regsvr32（不经 cmd.exe）：依次执行 64 位 + 32 位 regsvr32，均须退出码 0。
bool vcam_exec_regsvr_direct(bool unregister) {
    const std::wstring p64 = exe_dir() + L"\\z2z_vcam64.dll";
    const std::wstring p32 = exe_dir() + L"\\z2z_vcam32.dll";
    if (!dll_exists(p64) || !dll_exists(p32)) {
        std::printf("[vcam] regsvr: DLL missing\n");
        return false;
    }

    wchar_t win_dir[MAX_PATH] = {};
    GetWindowsDirectoryW(win_dir, MAX_PATH);
    const std::wstring reg64 = std::wstring(win_dir) + L"\\System32\\regsvr32.exe";
    const std::wstring reg32 = std::wstring(win_dir) + L"\\SysWOW64\\regsvr32.exe";

    if (!run_regsvr_one(reg64, p64, unregister)) {
        std::printf("[vcam] regsvr: x64 regsvr32 failed\n");
        return false;
    }
    if (!run_regsvr_one(reg32, p32, unregister)) {
        std::printf("[vcam] regsvr: x86 regsvr32 failed\n");
        return false;
    }
    return true;
}

} // namespace z2z
