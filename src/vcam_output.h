#pragma once
// Z2z v0.4.0 阶段 1B —— 主程序虚拟摄像机输出后端。
// 双缓冲 D3D11 Staging 异步读回合帧 → RGBA→BT.709 Limited NV12 → 写入跨位宽共享内存，
// 与 FFmpeg 本地录屏完全独立并行。含双位宽驱动注册状态检测与单次 UAC 注册/卸载。
#include <Windows.h>
#include <d3d11.h>
#include <vector>
#include <string>
#include <cstdint>

#include "vcam_ipc.h"

namespace z2z {

// 虚拟摄像机驱动注册状态
enum class VcamRegState {
    MissingDll,     // 同级目录缺失 DLL 文件
    NotRegistered,  // 未注册
    StalePath,      // 已注册但指向旧路径（需更新）
    Ready,          // x64 与 x86 均指向当前目录 DLL
};

class VcamOutput {
public:
    bool init(ID3D11Device* dev);
    void shutdown();

    // 启动/停止虚拟摄像机（start 创建映射并 state=1；stop 置 state=0 并解除映射）
    bool start();
    void stop();
    bool running() const { return running_; }

    // 每帧调用：双缓冲 staging 读回 scene_tex，RGBA→NV12，写入三槽共享内存
    void capture_frame(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_tex,
                       int w, int h, int fps);

    // 驱动注册状态与单次 UAC 双位宽注册/卸载
    VcamRegState check_registration() const;
    bool register_drivers();    // 单次 UAC：64 位 + 32 位 regsvr32 /s
    bool unregister_drivers();  // 单次 UAC：64 位 + 32 位 regsvr32 /s /u

    // 当前 exe 目录下的 DLL 路径
    static std::wstring vcam64_path();
    static std::wstring vcam32_path();

    // 最近一次注册/卸载失败的可读原因（区分：用户取消 UAC / regsvr32 非 0 / 路径不匹配）
    const std::string& last_error() const { return last_error_; }

private:
    bool ensure_mapping(UINT w, UINT h);
    void rebuild_staging(UINT w, UINT h);
    void rgba_to_nv12(const uint8_t* rgba, UINT row_pitch, UINT w, UINT h, uint8_t* nv12);
    bool run_regsvr32(bool unregister);

    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* staging_[2] = { nullptr, nullptr };
    int cur_ = 0;
    bool first_frame_ = true;
    UINT sw_ = 0, sh_ = 0;         // staging 纹理尺寸（= 画布，与 scene_tex 一致）

    HANDLE mapping_ = nullptr;
    z2z_vcam::VcamHeader* header_ = nullptr;
    std::vector<uint8_t> nv12_;    // 当前帧 NV12（偶数分辨率）
    UINT out_w_ = 0, out_h_ = 0;  // 输出偶数宽高
    bool running_ = false;
    uint32_t write_slot_ = 0;      // 轮转槽 0..2
    std::string last_error_;
};

// 静默直调 regsvr32（不经 cmd.exe）：依次 CreateProcessW 执行 64 位 + 32 位 regsvr32。
// 供 main() 入口的 --vcam-register / --vcam-unregister 自提权流程调用。
bool vcam_exec_regsvr_direct(bool unregister);

} // namespace z2z
