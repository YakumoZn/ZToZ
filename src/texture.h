#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <cstdint>
#include "image.h"

namespace z2z {

// 颜色约定：0xAABBGGRR（RGBA8，A 在高字节；alpha 全 0xFF 不透明 ⇒ 预乘 == 直通）。
// 返回 SRV，调用方负责 Release。
ID3D11ShaderResourceView* make_checkerboard(ID3D11Device* dev, int size,
                                            uint32_t colorA, uint32_t colorB);

// 纯色 1×1 纹理。color 同上（0xAABBGGRR），半透明请传入预乘后的值。
ID3D11ShaderResourceView* make_solid(ID3D11Device* dev, uint32_t color);

// 多帧 GIF 动态纹理：只创建 1 张 DEFAULT 纹理 + SRV，按真实 dt 推进，仅换帧时 UpdateSubresource。
// 返回的 SRV 交由调用方 Release；帧数据从 animation 移入管理器。
ID3D11ShaderResourceView* create_animated_texture(ID3D11Device* dev, ImageAnimation&& animation);

// 每个渲染帧调用一次；无动画纹理时立即返回。
bool tick_animated_textures(ID3D11DeviceContext* ctx);

// 与动图 SRV 生命周期配对（StaticSource 析构时调用），释放管理器内的纹理与帧数据。
void release_animated_texture(ID3D11ShaderResourceView* srv);

// 渲染器关闭时释放全部动态纹理。
void shutdown_animated_textures();

} // namespace z2z
