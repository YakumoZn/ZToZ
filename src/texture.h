#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <cstdint>

namespace z2z {

// 颜色约定：0xAABBGGRR（RGBA8，A 在高字节；alpha 全 0xFF 不透明 ⇒ 预乘 == 直通）。
// 返回 SRV，调用方负责 Release。
ID3D11ShaderResourceView* make_checkerboard(ID3D11Device* dev, int size,
                                            uint32_t colorA, uint32_t colorB);

// 纯色 1×1 纹理。color 同上（0xAABBGGRR），半透明请传入预乘后的值。
ID3D11ShaderResourceView* make_solid(ID3D11Device* dev, uint32_t color);

} // namespace z2z
