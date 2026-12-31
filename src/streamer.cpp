// Z2z v0.4.0 —— 原生 RTMP 推流后端实现。
// 独立双缓冲 Staging 异步读回 + 有界发送队列（防网络背压）+ FFmpeg 管道；
// 与 Recorder / VcamOutput 完全解耦。安全铁律：绝不打印明文 rtmp_key。
#include "streamer.h"
#include "ffmpeg_installer.h"
#include <cstring>
#include <cstdio>

namespace z2z {

namespace {

// 脱敏：把推流码替换为 ***
std::string mask_key(const std::string& s, const std::string& key) {
    if (key.empty()) return s;
    std::string out = s;
    size_t pos = 0;
    while ((pos = out.find(key, pos)) != std::string::npos) {
        out.replace(pos, key.size(), "***");
        pos += 3;
    }
    return out;
}

// 掩码后的完整 URL（把最后一段路径即推流码替换为 ***）
std::string masked_url(const std::string& full_url) {
    const size_t slash = full_url.find_last_of('/');
    if (slash == std::string::npos || slash + 1 >= full_url.size()) return full_url;
    return full_url.substr(0, slash + 1) + "***";
}

} // namespace

bool Streamer::init(ID3D11Device* dev) {
    dev_ = dev;
    return dev_ != nullptr;
}

void Streamer::shutdown() {
    stop();
    dev_ = nullptr;
}

bool Streamer::start(const AppSettings& settings, const Scene* scene) {
    stop();

    if (settings.rtmp_url.empty() || settings.rtmp_key.empty()) {
        last_error_ = "rtmp url/key not set";
        return false;
    }
    std::wstring ffmpeg_path = resolve_ffmpeg_path(settings.ffmpeg_path);
    if (ffmpeg_path.empty()) {
        last_error_ = "ffmpeg.exe not found";
        std::printf("[stream] ffmpeg.exe not found\n");
        return false;
    }

    int w = 1280, h = 720, fps = 30;
    if (scene && settings.follow_scene_resolution && scene->width > 0 && scene->height > 0) {
        w = scene->width; h = scene->height; fps = scene->fps;
    } else {
        w = settings.canvas_width; h = settings.canvas_height; fps = settings.fps;
    }
    w &= ~1; h &= ~1;
    if (w < 2) w = 2; if (h < 2) h = 2;
    if (fps <= 0) fps = 30;
    fps_ = fps;

    // 完整推流 URL（处理末尾 /），并保存 key 用于脱敏
    std::string url = settings.rtmp_url;
    if (!url.empty() && url.back() != '/') url += '/';
    url += settings.rtmp_key;
    rtmp_key_ = settings.rtmp_key;

    // 音频命名管道
    bool audio_on = settings.enable_audio_recording;
    if (audio_on) {
        static int seq = 0;
        audio_pipe_name_ = L"\\\\.\\pipe\\z2z_stream_" + std::to_wstring(GetCurrentProcessId())
                         + L"_" + std::to_wstring(seq++);
        audio_pipe_ = CreateNamedPipeW(audio_pipe_name_.c_str(), PIPE_ACCESS_OUTBOUND,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1, 65536, 65536, 0, nullptr);
        if (audio_pipe_ == INVALID_HANDLE_VALUE) audio_on = false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE video_read = nullptr, video_write = nullptr;
    HANDLE err_read = nullptr, err_write = nullptr;
    if (!CreatePipe(&video_read, &video_write, &sa, 0)) {
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        last_error_ = "create video pipe failed";
        return false;
    }
    SetHandleInformation(video_write, HANDLE_FLAG_INHERIT, 0);   // 写端父进程独占
    if (!CreatePipe(&err_read, &err_write, &sa, 0)) {
        CloseHandle(video_read); CloseHandle(video_write);
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        last_error_ = "create stderr pipe failed";
        return false;
    }
    SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);      // 读端父进程独占

    // 编码器映射（直播低延迟 + CBR）
    std::string enc = settings.encoder;
    std::string enc_params;
    if (enc == "libx264") enc_params = "-preset veryfast -tune zerolatency";
    else if (enc == "h264_nvenc") enc_params = "-preset p4 -tune ll -rc cbr";
    else if (enc == "h264_amf") enc_params = "-rc cbr";
    else if (enc == "h264_qsv") enc_params = "-preset veryfast";
    else { enc = "libx264"; enc_params = "-preset veryfast -tune zerolatency"; }

    const int vk = settings.stream_video_bitrate_kbps;
    const int g = fps * 2;   // 2 秒关键帧

    // FFmpeg 命令行（直接启动，不经 cmd.exe）
    std::wstring cmdline = L"\"" + ffmpeg_path + L"\" -y "
        + L"-thread_queue_size 1024 -f rawvideo -pix_fmt rgba -s "
        + std::to_wstring(w) + L"x" + std::to_wstring(h)
        + L" -r " + std::to_wstring(fps) + L" -i -";
    if (audio_on) {
        cmdline += L" -thread_queue_size 1024 -f f32le -ar 48000 -ac 2 -i \"" + audio_pipe_name_ + L"\""
                 + L" -map 0:v:0 -map 1:a:0";
    }
    cmdline += L" -c:v " + wide_from_utf8(enc)
             + L" -b:v " + std::to_wstring(vk) + L"k -maxrate " + std::to_wstring(vk) + L"k -bufsize " + std::to_wstring(vk * 2) + L"k"
             + L" -pix_fmt yuv420p -g " + std::to_wstring(g) + L" -keyint_min " + std::to_wstring(g)
             + L" " + wide_from_utf8(enc_params);
    if (audio_on) cmdline += L" -c:a aac -b:a " + std::to_wstring(settings.stream_audio_bitrate_kbps) + L"k -ar 48000 -ac 2";
    cmdline += L" -f flv \"" + wide_from_utf8(url) + L"\"";

    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = video_read;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = err_write;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(ffmpeg_path.c_str(), cmd_buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        last_error_ = "failed to start ffmpeg";
        std::printf("[stream] CreateProcessW failed (err=%lu)\n", GetLastError());
        CloseHandle(video_read); CloseHandle(video_write);
        CloseHandle(err_read); CloseHandle(err_write);
        if (audio_pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(audio_pipe_); audio_pipe_ = INVALID_HANDLE_VALUE; }
        return false;
    }
    CloseHandle(video_read);
    CloseHandle(err_write);
    CloseHandle(pi.hThread);
    video_write_ = video_write;
    err_read_ = err_read;
    proc_ = pi.hProcess;

    { std::lock_guard<std::mutex> lk(vq_mtx_); video_q_.clear(); }
    { std::lock_guard<std::mutex> lk(aq_mtx_); audio_q_.clear(); }
    dropped_frames_ = 0;
    frames_written_ = 0;
    last_error_.clear();
    sw_ = sh_ = 0;          // 强制首帧重建 staging
    cur_ = 0;
    first_frame_ = true;
    running_ = true;
    audio_enabled_ = audio_on;
    state_ = StreamState::Connecting;
    start_time_ = std::chrono::steady_clock::now();
    next_capture_ = start_time_;

    try {
        video_thread_ = std::thread(&Streamer::writer_loop, this);
        if (audio_on) audio_thread_ = std::thread(&Streamer::audio_writer_loop, this);
        monitor_thread_ = std::thread(&Streamer::monitor_loop, this);
    } catch (...) {
        last_error_ = "failed to start stream threads";
        stop();
        return false;
    }

    std::printf("[stream] streaming to %s (%dx%d@%d, %s, %dkbps, audio=%d)\n",
                masked_url(url).c_str(), w, h, fps, enc.c_str(), vk, audio_on ? 1 : 0);
    return true;
}

void Streamer::stop() {
    if (!running_ && !proc_) return;   // 幂等
    running_ = false;
    audio_enabled_ = false;
    if (audio_thread_.joinable()) CancelSynchronousIo((HANDLE)audio_thread_.native_handle());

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
            std::printf("[stream] ffmpeg not exiting, terminating\n");
            TerminateProcess(proc_, 1);
        }
        CloseHandle(proc_);
        proc_ = nullptr;
    }
    if (monitor_thread_.joinable()) monitor_thread_.join();   // FFmpeg 退出后 stderr 管道关闭，monitor 自然结束

    { std::lock_guard<std::mutex> lk(vq_mtx_); video_q_.clear(); }
    { std::lock_guard<std::mutex> lk(aq_mtx_); audio_q_.clear(); }
    if (err_read_ != INVALID_HANDLE_VALUE) { CloseHandle(err_read_); err_read_ = INVALID_HANDLE_VALUE; }
    for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
    sw_ = sh_ = 0;
    state_ = StreamState::Idle;
}

double Streamer::elapsed_seconds() const {
    if (state_.load() == StreamState::Idle) return 0.0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time_).count();
}

bool Streamer::try_push_frame(StreamFrame&& f) {
    std::lock_guard<std::mutex> lk(vq_mtx_);
    if (video_q_.size() >= kVideoQCap) return false;
    video_q_.push_back(std::move(f));
    return true;
}
bool Streamer::try_pop_frame(StreamFrame& f) {
    std::lock_guard<std::mutex> lk(vq_mtx_);
    if (video_q_.empty()) return false;
    f = std::move(video_q_.front());
    video_q_.pop_front();
    return true;
}
bool Streamer::try_push_audio(std::vector<float>&& a) {
    std::lock_guard<std::mutex> lk(aq_mtx_);
    if (audio_q_.size() >= kAudioQCap) return false;
    audio_q_.push_back(std::move(a));
    return true;
}
bool Streamer::try_pop_audio(std::vector<float>& a) {
    std::lock_guard<std::mutex> lk(aq_mtx_);
    if (audio_q_.empty()) return false;
    a = std::move(audio_q_.front());
    audio_q_.pop_front();
    return true;
}

void Streamer::capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex, int w, int h, int) {
    const StreamState s = state_.load();
    if (s != StreamState::Live && s != StreamState::Connecting) return;
    if (!ctx || !scene_tex) return;
    auto now = std::chrono::steady_clock::now();
    if (now < next_capture_) return;   // 定频节拍，避免高刷屏撑爆推流

    if (w <= 0 || h <= 0) return;
    D3D11_TEXTURE2D_DESC sd{};
    scene_tex->GetDesc(&sd);
    const UINT cw = sd.Width, ch = sd.Height;
    if (cw == 0 || ch == 0 || sd.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;
    // 推流 FFmpeg 的 -s 首帧后固定：只允许初次按 scene_tex 实际尺寸建立 staging，之后尺寸变化安全跳过，绝不重建喂错尺寸。
    if (sw_ == 0) {
        if (!dev_ || cw != (UINT)w || ch != (UINT)h) return;
        for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = cw; td.Height = ch; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int i = 0; i < 2; ++i) dev_->CreateTexture2D(&td, nullptr, &staging_[i]);
        if (!staging_[0] || !staging_[1]) {
            for (int i = 0; i < 2; ++i) { if (staging_[i]) { staging_[i]->Release(); staging_[i] = nullptr; } }
            return;
        }
        sw_ = cw; sh_ = ch;
    } else if (cw != sw_ || ch != sh_) {
        return;   // 运行中画布尺寸变化：不重建 staging，跳过直到推流重启
    }

    const int prev = 1 - cur_;
    ctx->CopyResource(staging_[cur_], scene_tex);
    if (!first_frame_) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging_[prev], 0, D3D11_MAP_READ, 0, &mapped))) {
            StreamFrame f;
            f.w = cw; f.h = ch;
            f.data.resize((size_t)cw * ch * 4);
            for (UINT row = 0; row < ch; ++row)
                std::memcpy(f.data.data() + (size_t)row * cw * 4,
                            (const uint8_t*)mapped.pData + (size_t)row * mapped.RowPitch,
                            (size_t)cw * 4);
            ctx->Unmap(staging_[prev], 0);
            if (!try_push_frame(std::move(f))) dropped_frames_.fetch_add(1);   // 队列满：丢帧，绝不阻塞
        }
    }
    first_frame_ = false;
    cur_ = 1 - cur_;

    const auto frame_dt = std::chrono::nanoseconds(1000000000LL / fps_);
    next_capture_ += frame_dt;
    if (next_capture_ < now) next_capture_ = now + frame_dt;
}

void Streamer::push_audio_pcm(const float* samples, size_t frames) {
    if (!audio_enabled_.load()) return;
    if (frames == 0) return;
    try_push_audio(std::vector<float>(samples, samples + frames * 2));
}

void Streamer::writer_loop() {
    while (running_) {
        StreamFrame f;
        if (try_pop_frame(f)) {
            DWORD written = 0;
            if (!WriteFile(video_write_, f.data.data(), (DWORD)f.data.size(), &written, nullptr)
                || written != f.data.size()) {
                if (running_) { state_ = StreamState::Error; last_error_ = "video pipe write failed"; }
                break;
            }
            if (frames_written_.fetch_add(1) == 0) state_ = StreamState::Live;   // 首帧写成功 → Live
        } else {
            Sleep(1);
        }
    }
    if (video_write_ != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(video_write_);
        CloseHandle(video_write_);
        video_write_ = INVALID_HANDLE_VALUE;
    }
}

void Streamer::audio_writer_loop() {
    HANDLE h = audio_pipe_;
    if (h == INVALID_HANDLE_VALUE) { audio_enabled_ = false; return; }
    const bool connected = (ConnectNamedPipe(h, nullptr) != FALSE) || (GetLastError() == ERROR_PIPE_CONNECTED);
    if (connected) {
        while (true) {
            std::vector<float> chunk;
            bool enabled = true;
            {
                std::lock_guard<std::mutex> lk(aq_mtx_);
                if (!audio_q_.empty()) { chunk = std::move(audio_q_.front()); audio_q_.pop_front(); }
                enabled = audio_enabled_.load();
            }
            if (!chunk.empty()) {
                DWORD written = 0;
                if (!WriteFile(h, chunk.data(), (DWORD)(chunk.size() * sizeof(float)), &written, nullptr)) break;
            } else if (!enabled) break;
            else Sleep(1);
        }
    }
    if (audio_pipe_ == h) {
        FlushFileBuffers(h);
        DisconnectNamedPipe(h);
        CloseHandle(h);
        audio_pipe_ = INVALID_HANDLE_VALUE;
    }
    audio_enabled_ = false;
}

void Streamer::monitor_loop() {
    char buf[4096];
    std::string cur, last_line;
    DWORD read = 0;
    while (ReadFile(err_read_, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
        buf[read] = 0;
        cur += buf;
        size_t nl;
        while ((nl = cur.find('\n')) != std::string::npos) {
            std::string line = cur.substr(0, nl);
            cur.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) last_line = line;
        }
    }
    if (!cur.empty()) last_line = cur;
    if (err_read_ != INVALID_HANDLE_VALUE) { CloseHandle(err_read_); err_read_ = INVALID_HANDLE_VALUE; }

    // FFmpeg 已退出；若仍在推流中则为异常退出
    if (running_.load()) {
        running_ = false;
        const StreamState s = state_.load();
        if (s == StreamState::Live || s == StreamState::Connecting) {
            state_ = StreamState::Error;
            last_error_ = last_line.empty() ? "ffmpeg exited unexpectedly"
                                            : mask_key(last_line, rtmp_key_);
            std::printf("[stream] ffmpeg exited: %s\n", last_error_.c_str());
        }
    }
}

} // namespace z2z
