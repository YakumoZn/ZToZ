#pragma once
#include <Windows.h>
#include <d3d11.h>

namespace z2z {

// 用 WIC 加载 PNG/JPG/BMP 为 SRV（转预乘 Alpha，B8G8R8A8，与 ONE,INV_SRC_ALPHA 一致）。
// 返回 SRV（调用方 Release），out_w/out_h 输出像素尺寸（可为空）。
ID3D11ShaderResourceView* load_image_srv(ID3D11Device* dev, const wchar_t* path,
                                         int* out_w = nullptr, int* out_h = nullptr);

} // namespace z2z
