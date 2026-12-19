#pragma once
// Z2z 原生「文本」图层源：GDI+ 离屏渲染文本为 32bpp ARGB 位图并上传 D3D11 纹理。
// 仅在内容/样式/外部文件修改时间变化时重绘（零常规每帧开销）。
#include <Windows.h>
#include <d3d11.h>
#include <string>
#include "scene.h"

namespace z2z {

struct TextSource final : Z2ZSource {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* texture = nullptr;

    ~TextSource() override { release(); }
    void release();

    // 按需重绘（签名变化才重绘）；read_from_file 时每秒轮询 GetFileAttributesExW 热更新
    void ensure_updated(ID3D11DeviceContext* ctx, const TextProps& props);

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        if (!texture) return E_FAIL;
        srv = texture;
        return S_OK;
    }
    void end_read() override {}

private:
    void render(ID3D11DeviceContext* ctx, const std::string& effective_text, const TextProps& p);

    std::string sig_;               // 上次渲染签名（内容+样式+文件 mtime）
    std::string loaded_text_;       // 从文件读取的当前文本
    ULONGLONG last_poll_ms_ = 0;    // 上次文件轮询时间
    FILETIME last_mtime_{};
    bool have_mtime_ = false;
};

} // namespace z2z
