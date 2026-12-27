#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <cstdint>
#include <vector>

namespace z2z {

// GIF 动图帧：像素为预乘 Alpha 的 BGRA8，尺寸等于 ImageAnimation::width x height。
struct ImageAnimationFrame {
    std::vector<uint8_t> bgra;
    int delay_ms = 100;
};

struct ImageAnimation {
    int width = 0;
    int height = 0;
    std::vector<ImageAnimationFrame> frames;
};

// 用 WIC 加载 PNG/JPG/BMP/WebP/GIF 为 SRV（转预乘 Alpha，B8G8R8A8，与 ONE,INV_SRC_ALPHA 一致）。
// 多帧 GIF 返回由动态纹理管理器维护的单张纹理 SRV；静态图保持原有单帧路径。
// 返回 SRV（调用方 Release），out_w/out_h 输出像素尺寸（可为空）。
ID3D11ShaderResourceView* load_image_srv(ID3D11Device* dev, const wchar_t* path,
                                         int* out_w = nullptr, int* out_h = nullptr);

} // namespace z2z
