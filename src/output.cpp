#include "output.h"
#include "mf_recorder.h"
#include "audio.h"
#include "ffmpeg_installer.h"
#include <cstring>
#include <cmath>
#include <filesystem>
#include <ctime>
#include <objbase.h>
#include <wincodec.h>
#include <vector>

namespace z2z {

static bool find_ffmpeg(std::wstring& out) {
    const wchar_t* common[] = {
        L"C:\\ffmpeg\\bin\\ffmpeg.exe",
        L"C:\\Program Files\\ffmpeg\\bin\\ffmpeg.exe",
    };
    for (auto& c : common) {
        if (GetFileAttributesW(c) != INVALID_FILE_ATTRIBUTES) { out = c; return true; }
    }
    wchar_t buf[MAX_PATH] = {};
    DWORD len = SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, buf, nullptr);
    if (len > 0 && len < MAX_PATH) { out = buf; return true; }
    return false;
}

bool FfmpegPipeOutput::start(const wchar_t* path, UINT width, UINT height, int fps,
                             const AppSettings& settings) {
    stop();

    std::wstring ffmpeg_path = resolve_ffmpeg_path(settings.ffmpeg_path);
    if (ffmpeg_path.empty()) {
        last_error_ = "ffmpeg.exe not found";
        std::printf("[output] ffmpeg.exe not found (install ffmpeg or set path)\n");
        return false;
    }

    std::wstring enc = wide_from_utf8(settings.encoder);
    std::wstring container = wide_from_utf8(settings.container);
    std::wstring rate = wide_from_utf8(settings.rate_control);

    std::wstring rate_params;
    if (rate == L"CBR") rate_params = L"-b:v " + std::to_wstring(settings.bitrate_kbps) + L"k";
    else rate_params = L"-crf " + std::to_wstring(settings.crf);
    std::wstring preset = (enc == L"libx264") ? L" -preset veryfast" : L"";

    // 音频命名管道（启动 FFmpeg 前创建）
    bool audio_on = settings.enable_audio_recording;
    if (audio_on) {
        static int seq = 0;
        audio_pipe_name_ = L"\\\\.\\pipe\\z2z_audio_" + std::to_wstring(GetCurrentProcessId())
                         + L"_" + std::to_wstring(seq++);
        audio_pipe_ = CreateNamedPipeW(audio_pipe_name_.c_str(), PIPE_ACCESS_OUTBOUND,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1, 65536, 65536, 0, nullptr);
        if (audio_pipe_ == INVALID_HANDLE_VALUE) audio_on = false;
    }

    // 视频 stdin 管道（读端可继承给 FFmpeg，写端父进程独占）
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE video_read = nullptr, video_write = nullptr;
    if (!CreatePipe(&video_read, &video_write, &sa, 0)) {
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        return false;
    }
    SetHandleInformation(video_write, HANDLE_FLAG_INHERIT, 0);   // 写端不可继承

    // 命令行（直接启动 ffmpeg.exe，不经 cmd.exe）
    // -thread_queue_size 1024：给视频/音频输入充足队列，避免探测延迟与音画起跑错位
    std::wstring cmdline = L"\"" + ffmpeg_path + L"\" -y "
        + L"-thread_queue_size 1024 -f rawvideo -pix_fmt rgba -s "
        + std::to_wstring(width) + L"x" + std::to_wstring(height)
        + L" -r " + std::to_wstring(fps) + L" -i -";
    if (audio_on) {
        cmdline += L" -thread_queue_size 1024 -f f32le -ar 48000 -ac 2 -i \"" + audio_pipe_name_ + L"\""
                 + L" -map 0:v:0 -map 1:a:0";
    }
    cmdline += L" -c:v " + enc + L" " + rate_params + L" -pix_fmt yuv420p" + preset;
    if (audio_on) cmdline += L" -c:a aac -b:a " + std::to_wstring(settings.audio_bitrate_kbps) + L"k";
    cmdline += L" \"" + std::wstring(path) + L"\"";

    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = video_read;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(ffmpeg_path.c_str(), cmd_buf.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &si, &pi)) {
        last_error_ = "failed to start ffmpeg";
        std::printf("[output] CreateProcessW failed (err=%lu)\n", GetLastError());
        CloseHandle(video_read);
        CloseHandle(video_write);
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        return false;
    }
    CloseHandle(video_read);            // 父进程关闭读端副本
    CloseHandle(pi.hThread);
    video_pipe_write_ = video_write;
    proc_ = pi.hProcess;

    frames_written_ = 0;
    queue_.clear();
    { std::lock_guard<std::mutex> lk(audio_mtx_); audio_q_.clear(); }
    last_frame_ = OutputFrame{};          // 清空最近帧缓冲
    paused_ = false;
    paused_duration_ = 0.0;
    target_fps_ = fps;
    rec_start_tp_ = std::chrono::steady_clock::now();   // t=0 统一时间基准
    running_ = true;
    audio_enabled_ = audio_on;
    video_thread_ = std::thread(&FfmpegPipeOutput::writer_loop, this);
    if (audio_on) audio_thread_ = std::thread(&FfmpegPipeOutput::audio_writer_loop, this);
    std::printf("[output] recording started (encoder=%ls, %ux%u@%d, %ls, audio=%d)\n",
                enc.c_str(), width, height, fps, container.c_str(), audio_on ? 1 : 0);
    return true;
}

void FfmpegPipeOutput::stop() {
    if (!running_ && !audio_enabled_ && !proc_) return;   // 幂等
    running_ = false;
    audio_enabled_ = false;

    // 唤醒可能卡在 ConnectNamedPipe 的音频线程（FFmpeg 启动失败退出/从未连上）
    if (audio_thread_.joinable())
        CancelSynchronousIo((HANDLE)audio_thread_.native_handle());

    bool video_done = !video_thread_.joinable();
    bool audio_done = !audio_thread_.joinable();
    const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!(video_done && audio_done) && std::chrono::steady_clock::now() < wait_deadline) {
        if (!video_done) {
            video_done = WaitForSingleObject((HANDLE)video_thread_.native_handle(), 50) == WAIT_OBJECT_0;
        } else if (!audio_done) {
            audio_done = WaitForSingleObject((HANDLE)audio_thread_.native_handle(), 50) == WAIT_OBJECT_0;
        }
        if (!audio_done) {
            audio_done = WaitForSingleObject((HANDLE)audio_thread_.native_handle(), 0) == WAIT_OBJECT_0;
            if (!audio_done) CancelSynchronousIo((HANDLE)audio_thread_.native_handle());
        }
    }
    if (!video_done && video_thread_.joinable())
        video_done = WaitForSingleObject((HANDLE)video_thread_.native_handle(), 0) == WAIT_OBJECT_0;
    if (!audio_done && audio_thread_.joinable())
        audio_done = WaitForSingleObject((HANDLE)audio_thread_.native_handle(), 0) == WAIT_OBJECT_0;
    const bool writers_done = video_done && audio_done;
    if (!writers_done) {
        if (!video_done && video_thread_.joinable()) CancelSynchronousIo((HANDLE)video_thread_.native_handle());
        if (!audio_done && audio_thread_.joinable()) CancelSynchronousIo((HANDLE)audio_thread_.native_handle());
        if (proc_) TerminateProcess(proc_, 1);
    }
    if (video_thread_.joinable()) video_thread_.join();
    if (audio_thread_.joinable()) audio_thread_.join();

    if (proc_) {
        if (writers_done && WaitForSingleObject(proc_, 5000) == WAIT_TIMEOUT) {
            std::printf("[output] ffmpeg not exiting, terminating\n");
            TerminateProcess(proc_, 1);
        }
        CloseHandle(proc_);
        proc_ = nullptr;
    }
}

bool FfmpegPipeOutput::push_frame(OutputFrame&& frame) {
    if (!running_) return false;
    return queue_.try_push(std::move(frame));
}

void FfmpegPipeOutput::push_audio(const float* samples, size_t frames) {
    if (!audio_enabled_) return;
    std::lock_guard<std::mutex> lk(audio_mtx_);
    if (audio_q_.size() >= 32) return;   // 有界，防积压
    audio_q_.emplace_back(samples, samples + frames * 2);
}

void FfmpegPipeOutput::set_paused(bool p) {
    bool was = paused_.exchange(p);
    if (p && !was) {
        pause_start_tp_ = std::chrono::steady_clock::now();
    } else if (!p && was) {
        paused_duration_.fetch_add(
            std::chrono::duration<double>(std::chrono::steady_clock::now() - pause_start_tp_).count());
    }
}

// 写一帧原始 RGBA 到 FFmpeg stdin，并递增已写帧计数
void FfmpegPipeOutput::write_video_frame(const OutputFrame& f) {
    DWORD written = 0;
    if (!WriteFile(video_pipe_write_, f.data.data(), (DWORD)f.data.size(), &written, nullptr)
        || written != f.data.size()) {
        std::printf("[output] ffmpeg video pipe write failed, aborting\n");
        running_ = false;
        return;
    }
    frames_written_.fetch_add(1);
}

void FfmpegPipeOutput::audio_writer_loop() {
    HANDLE h = audio_pipe_;
    if (h == INVALID_HANDLE_VALUE) { audio_enabled_ = false; return; }
    bool connected = (ConnectNamedPipe(h, nullptr) != FALSE) || (GetLastError() == ERROR_PIPE_CONNECTED);
    if (connected) {
        while (true) {
            std::vector<float> chunk;
            bool enabled = true;
            {
                std::lock_guard<std::mutex> lk(audio_mtx_);
                if (!audio_q_.empty()) { chunk = std::move(audio_q_.front()); audio_q_.pop_front(); }
                enabled = audio_enabled_.load();
            }
            if (!chunk.empty()) {
                DWORD written = 0;
                if (!WriteFile(h, chunk.data(), (DWORD)(chunk.size() * sizeof(float)), &written, nullptr))
                    break;
            } else if (!enabled) {
                break;
            } else {
                Sleep(1);
            }
        }
    }
    // 音频线程独占收尾
    if (audio_pipe_ == h) {
        FlushFileBuffers(h);
        DisconnectNamedPipe(h);
        CloseHandle(h);
        audio_pipe_ = INVALID_HANDLE_VALUE;
    }
    audio_enabled_ = false;
}

void FfmpegPipeOutput::writer_loop() {
    while (running_) {
        if (paused_) { Sleep(1); continue; }   // 暂停期间冻结，不推进帧

        OutputFrame f;
        if (queue_.try_pop(f)) {
            last_frame_ = std::move(f);   // 更新最近帧（供补帧，move 免深拷贝）

            // 按真实耗时计算目标帧数（t=0 对齐，排除暂停）
            double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - rec_start_tp_).count()
                - paused_duration_.load();
            int64_t target = (int64_t)std::floor(elapsed * (double)target_fps_);
            int64_t written = frames_written_.load();

            if (written > target) continue;   // 超速：丢弃本帧
            write_video_frame(last_frame_);
            if (!running_) break;

            // 掉帧补齐：用最近帧连续补写差值，直到帧数追平目标（单次上限 2 秒防写爆）
            while (running_ && frames_written_.load() < target) {
                int64_t gap = target - frames_written_.load();
                if (gap > (int64_t)target_fps_ * 2) break;
                write_video_frame(last_frame_);
            }
        } else {
            Sleep(1);
        }
    }
    // 停止：把队列里剩余帧写掉（不再补帧）
    OutputFrame f;
    while (queue_.try_pop(f)) {
        DWORD written = 0;
        if (!WriteFile(video_pipe_write_, f.data.data(), (DWORD)f.data.size(), &written, nullptr)
            || written != f.data.size()) break;
        frames_written_.fetch_add(1);
    }
    // 视频线程独占关闭写入端，向 FFmpeg 发送 EOF
    if (video_pipe_write_ != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(video_pipe_write_);
        CloseHandle(video_pipe_write_);
        video_pipe_write_ = INVALID_HANDLE_VALUE;
    }
    std::printf("[output] recording stopped (%lld frames)\n",
                (long long)frames_written_.load());
}

// ---- Recorder ----

Recorder::~Recorder() = default;

uint64_t Recorder::frame_count() const {
    return backend_ == 0 ? mf_->frame_count() : output_.frame_count();
}

bool Recorder::init(ID3D11Device* dev) {
    dev_ = dev;
    if (!mf_) { mf_ = new MfRecorder(); mf_->init(dev); }
    return true;
}

void Recorder::shutdown() {
    stop();
    if (mf_) { mf_->shutdown(); delete mf_; mf_ = nullptr; }
    dev_ = nullptr;
}

bool Recorder::start(const wchar_t* path, const AppSettings& settings) {
    if (started_) stop();

    backend_ = settings.recording_backend;
    if (backend_ == 0) {
        // 原生 Media Foundation 后端（fMP4 防崩丢档，硬件 H.264 优先）
        if (!mf_->start(path, settings)) {
            last_error_ = mf_->last_error();
            return false;
        }
        current_path_ = mf_->current_path();
        paused_ = false;
        paused_duration_ = 0.0;
        start_time_ = std::chrono::steady_clock::now();
        pause_start_ = start_time_;
        started_ = true;
        return true;
    }

    if (!dev_ || settings.canvas_width <= 0 || settings.canvas_height <= 0) {
        last_error_ = "invalid canvas size/device";
        return false;
    }
    width_ = (UINT)settings.canvas_width;
    height_ = (UINT)settings.canvas_height;
    fps_ = settings.fps > 0 ? settings.fps : 60;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_; td.Height = height_; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    for (int i = 0; i < 2; ++i) {
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &staging_[i]))) {
            last_error_ = "create staging texture failed";
            std::printf("[output] create staging texture failed\n");
            for (int j = 0; j < 2; ++j) { if (staging_[j]) { staging_[j]->Release(); staging_[j] = nullptr; } }
            return false;
        }
    }

    if (!output_.start(path, width_, height_, fps_, settings)) {
        last_error_ = output_.last_error();
        for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
        return false;
    }

    first_frame_ = true;
    cur_ = 0;
    paused_ = false;
    paused_duration_ = 0.0;
    audio_on_ = settings.enable_audio_recording;
    start_time_ = std::chrono::steady_clock::now();
    last_audio_tp_ = start_time_;
    next_capture_ = start_time_;
    current_path_ = path;
    started_ = true;
    return true;
}

void Recorder::stop() {
    paused_ = false;
    if (backend_ == 0) {
        mf_->stop();
    } else {
        output_.stop();
        for (int i = 0; i < 2; ++i) {
            if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; }
        }
    }
    started_ = false;
    current_path_.clear();
}

void Recorder::pause() {
    if (!started_ || paused_) return;
    paused_ = true;
    pause_start_ = std::chrono::steady_clock::now();
    if (backend_ == 0) mf_->pause();
    else output_.set_paused(true);
}

void Recorder::resume() {
    if (!started_ || !paused_) return;
    paused_duration_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - pause_start_).count();
    paused_ = false;
    // 恢复时重置首帧与节拍器，避免灌入暂停期间的过期帧/音频
    first_frame_ = true;
    next_capture_ = std::chrono::steady_clock::now();
    last_audio_tp_ = next_capture_;
    if (backend_ == 0) mf_->resume();
    else output_.set_paused(false);
}

void Recorder::toggle_pause() {
    if (paused_) resume(); else pause();
}

void Recorder::push_audio(const float* mix, const float* desktop, const float* mic, size_t frames) {
    if (!started_ || paused_) return;
    if (backend_ == 0) { mf_->push_audio(mix, desktop, mic, frames); return; }
    output_.push_audio(mix, frames);   // FFmpeg 回退：继续单轨主混音
}

void Recorder::capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex) {
    if (!started_ || paused_) return;   // 暂停期间不推视频
    if (backend_ == 0) { mf_->capture_frame(ctx, scene_tex); return; }

    auto now = std::chrono::steady_clock::now();

    // 固定节拍器：高刷屏下只在 1/fps 时间片捕获视频
    if (now < next_capture_) return;
    if (!ctx || !scene_tex || !staging_[0] || !staging_[1]) return;
    D3D11_TEXTURE2D_DESC sd{};
    scene_tex->GetDesc(&sd);
    if (sd.Width != width_ || sd.Height != height_ || sd.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;   // 画布/录制分辨率不一致安全跳过

    int prev = 1 - cur_;
    ctx->CopyResource(staging_[cur_], scene_tex);

    if (!first_frame_) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging_[prev], 0, D3D11_MAP_READ, 0, &mapped))) {
            OutputFrame f;
            f.width = width_; f.height = height_;
            f.data.resize((size_t)width_ * height_ * 4);
            for (UINT row = 0; row < height_; ++row) {
                std::memcpy(f.data.data() + (size_t)row * width_ * 4,
                            (const uint8_t*)mapped.pData + (size_t)row * mapped.RowPitch,
                            (size_t)width_ * 4);
            }
            ctx->Unmap(staging_[prev], 0);
            output_.push_frame(std::move(f));   // 视频补帧/抽帧由 writer 线程按 CFR 处理
        }
    }

    first_frame_ = false;
    cur_ = 1 - cur_;

    auto frame_dt = std::chrono::nanoseconds(1000000000LL / fps_);
    next_capture_ += frame_dt;
    if (next_capture_ < now) next_capture_ = now + frame_dt;
}

float Recorder::elapsed_seconds() const {
    if (!started_) return 0.0f;
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - start_time_).count() - paused_duration_;
    if (paused_) secs -= std::chrono::duration<double>(now - pause_start_).count();
    return (float)secs;
}

static std::wstring exe_dir() {
    wchar_t exe[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = L".";
    if (n > 0 && n < MAX_PATH) {
        std::wstring p(exe, n);
        size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir = p.substr(0, slash);
    }
    return dir;
}

std::wstring recordings_dir(const AppSettings& s) {
    std::wstring dir = s.recording_dir.empty() ? default_recordings_dir()
                                               : wide_from_utf8(s.recording_dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::wstring make_recording_path(const AppSettings& s) {
    std::wstring dir = recordings_dir(s);
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    wchar_t ts[64] = {};
    swprintf(ts, 64, L"%04d-%02d-%02d_%02d-%02d-%02d",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    std::wstring ext = s.container.empty() ? L"mp4" : wide_from_utf8(s.container);
    return dir + L"\\" + ts + L"." + ext;
}

bool save_screenshot_png(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex,
                         UINT w, UINT h, const wchar_t* path) {
    if (!ctx || !scene_tex || w == 0 || h == 0) return false;
    D3D11_TEXTURE2D_DESC sd{};
    scene_tex->GetDesc(&sd);
    if (sd.Width != w || sd.Height != h || sd.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return false;   // 截屏目标与 scene_tex 实际尺寸不符时安全失败

    ID3D11Device* dev = nullptr;
    ctx->GetDevice(&dev);
    if (!dev) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) { dev->Release(); return false; }
    dev->Release();

    ctx->CopyResource(staging, scene_tex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) { staging->Release(); return false; }

    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IWICImagingFactory, (void**)&factory))) {
        IWICStream* stream = nullptr;
        if (SUCCEEDED(factory->CreateStream(&stream))) {
            if (SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE))) {
                IWICBitmapEncoder* encoder = nullptr;
                if (SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) {
                    if (SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) {
                        IWICBitmapFrameEncode* frame = nullptr;
                        IPropertyBag2* props = nullptr;
                        if (SUCCEEDED(encoder->CreateNewFrame(&frame, &props))) {
                            if (SUCCEEDED(frame->Initialize(props))) {
                                if (SUCCEEDED(frame->SetSize(w, h))) {
                                    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
                                    if (SUCCEEDED(frame->SetPixelFormat(&fmt))) {
                                        // R8G8B8A8 (RGBA) → BGRA（交换 R/B）
                                        std::vector<uint8_t> bgra((size_t)w * h * 4);
                                        for (UINT y = 0; y < h; ++y) {
                                            const uint8_t* src = (const uint8_t*)mapped.pData + (size_t)y * mapped.RowPitch;
                                            uint8_t* dst = bgra.data() + (size_t)y * w * 4;
                                            for (UINT x = 0; x < w; ++x) {
                                                dst[x * 4 + 0] = src[x * 4 + 2]; // B
                                                dst[x * 4 + 1] = src[x * 4 + 1]; // G
                                                dst[x * 4 + 2] = src[x * 4 + 0]; // R
                                                dst[x * 4 + 3] = src[x * 4 + 3]; // A
                                            }
                                        }
                                        if (SUCCEEDED(frame->WritePixels(h, w * 4, (UINT)bgra.size(), bgra.data()))) {
                                            if (SUCCEEDED(frame->Commit())) ok = true;
                                        }
                                    }
                                }
                            }
                            frame->Release();
                        }
                        if (props) props->Release();
                        if (ok) encoder->Commit();
                    }
                    encoder->Release();
                }
            }
            stream->Release();
        }
        factory->Release();
    }

    ctx->Unmap(staging, 0);
    staging->Release();
    return ok;
}

} // namespace z2z
