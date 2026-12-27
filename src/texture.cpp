#include "texture.h"
#include <vector>
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace z2z {

namespace {

struct AnimatedTexture {
    ID3D11Texture2D* tex = nullptr;
    int width = 0;
    int height = 0;
    std::vector<ImageAnimationFrame> frames;
    int frame_index = 0;
    double elapsed_ms = 0.0;
    std::chrono::steady_clock::time_point last_tick{};
    bool has_last_tick = false;
};

std::mutex g_anim_mutex;
std::unordered_map<ID3D11ShaderResourceView*, AnimatedTexture> g_anim_textures;
std::atomic<int> g_anim_count{0};

} // namespace

ID3D11ShaderResourceView* make_checkerboard(ID3D11Device* dev, int size,
                                            uint32_t colorA, uint32_t colorB) {
    const int n = size;
    std::vector<uint32_t> px(n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            bool c = ((x / 32) + (y / 32)) & 1;
            px[y * n + x] = c ? colorA : colorB;   // alpha 全 0xFF，不透明
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = n; td.Height = n; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = px.data();
    init.SysMemPitch = n * 4;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;

    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

ID3D11ShaderResourceView* create_animated_texture(ID3D11Device* dev, ImageAnimation&& animation) {
    if (!dev || animation.width <= 0 || animation.height <= 0 ||
        animation.width > 16384 || animation.height > 16384 || animation.frames.size() < 2) {
        return nullptr;
    }
    const uint64_t frame_bytes = (uint64_t)animation.width * (uint64_t)animation.height * 4u;
    const uint64_t max_bytes = 256ull * 1024ull * 1024ull;
    if (frame_bytes == 0 || frame_bytes > max_bytes ||
        frame_bytes * (uint64_t)animation.frames.size() > max_bytes) {
        return nullptr;
    }
    for (const auto& f : animation.frames) {
        if (f.bgra.size() != (size_t)frame_bytes) return nullptr;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)animation.width;
    td.Height = (UINT)animation.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = animation.frames[0].bgra.data();
    init.SysMemPitch = (UINT)animation.width * 4;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv)) || !srv) {
        tex->Release();
        return nullptr;
    }

    AnimatedTexture a;
    a.tex = tex;
    a.width = animation.width;
    a.height = animation.height;
    a.frames = std::move(animation.frames);
    a.frame_index = 0;
    a.last_tick = std::chrono::steady_clock::now();
    a.has_last_tick = true;

    {
        std::lock_guard<std::mutex> lk(g_anim_mutex);
        auto it = g_anim_textures.find(srv);
        if (it != g_anim_textures.end()) {
            if (it->second.tex) it->second.tex->Release();
            g_anim_textures.erase(it);
        }
        g_anim_textures.emplace(srv, std::move(a));
        g_anim_count.store((int)g_anim_textures.size(), std::memory_order_relaxed);
    }
    return srv;
}

bool tick_animated_textures(ID3D11DeviceContext* ctx) {
    if (!ctx || g_anim_count.load(std::memory_order_relaxed) == 0) return false;
    std::lock_guard<std::mutex> lk(g_anim_mutex);
    const auto now = std::chrono::steady_clock::now();
    bool any_changed = false;
    for (auto& kv : g_anim_textures) {
        AnimatedTexture& a = kv.second;
        const int count = (int)a.frames.size();
        if (!a.tex || count < 2) continue;
        if (!a.has_last_tick) {
            a.last_tick = now;
            a.has_last_tick = true;
            continue;
        }
        const double dt = std::chrono::duration<double, std::milli>(now - a.last_tick).count();
        a.last_tick = now;
        if (dt <= 0.0) continue;
        a.elapsed_ms += dt;
        bool changed = false;
        int guard = 0;
        while (a.elapsed_ms > 0.0) {
            const int delay = a.frames[a.frame_index].delay_ms > 0 ? a.frames[a.frame_index].delay_ms : 100;
            if (a.elapsed_ms < (double)delay) break;
            a.elapsed_ms -= (double)delay;
            a.frame_index = (a.frame_index + 1) % count;
            changed = true;
            if (++guard > count * 2) {
                a.elapsed_ms = 0.0;
                break;
            }
        }
        if (changed) {
            const ImageAnimationFrame& f = a.frames[a.frame_index];
            if (f.bgra.size() == (size_t)a.width * (size_t)a.height * 4u)
                ctx->UpdateSubresource(a.tex, 0, nullptr, f.bgra.data(), (UINT)a.width * 4, 0);
            any_changed = true;
        }
    }
    return any_changed;
}

void release_animated_texture(ID3D11ShaderResourceView* srv) {
    if (!srv) return;
    std::lock_guard<std::mutex> lk(g_anim_mutex);
    auto it = g_anim_textures.find(srv);
    if (it == g_anim_textures.end()) return;
    if (it->second.tex) it->second.tex->Release();
    g_anim_textures.erase(it);
    g_anim_count.store((int)g_anim_textures.size(), std::memory_order_relaxed);
}

void shutdown_animated_textures() {
    std::lock_guard<std::mutex> lk(g_anim_mutex);
    for (auto& kv : g_anim_textures) {
        if (kv.second.tex) kv.second.tex->Release();
    }
    g_anim_textures.clear();
    g_anim_count.store(0, std::memory_order_relaxed);
}

ID3D11ShaderResourceView* make_solid(ID3D11Device* dev, uint32_t color) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = &color;
    init.SysMemPitch = 4;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;

    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

} // namespace z2z
