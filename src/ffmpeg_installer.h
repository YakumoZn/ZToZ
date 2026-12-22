#pragma once
#include <string>
#include <atomic>
#include <thread>

namespace z2z {

// FFmpeg 自动安装状态（线程安全快照）
struct FfmpegInstallState {
    int status = 0;               // 0=Idle 1=Downloading 2=Extracting 3=Done 4=Failed 5=Cancelled
    long long downloaded = 0;     // 已下载字节
    long long total = 0;          // 总字节（未知为 -1）
    std::string error;            // 失败信息
};

// 安装目录：%LOCALAPPDATA%\z2z\ffmpeg\ffmpeg.exe
std::wstring ffmpeg_install_dir();
std::wstring ffmpeg_install_exe();

// 后台线程启动下载+解压（幂等：进行中忽略重复调用）
void start_ffmpeg_install();
void cancel_ffmpeg_install();
FfmpegInstallState ffmpeg_install_state();

// 统一查找 ffmpeg.exe（5 级优先级），返回空串=未找到
std::wstring resolve_ffmpeg_path(const std::string& custom_path);

} // namespace z2z
