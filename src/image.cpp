#define NOMINMAX
#include "image.h"
#include "texture.h"
#include <wincodec.h>
#include <propvarutil.h>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <utility>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "propsys.lib")

namespace z2z {

namespace {

constexpr UINT kMaxImageDim = 16384;
constexpr UINT kMaxGifFrames = 2048;
constexpr uint64_t kMaxGifBytes = 256ull * 1024ull * 1024ull;

bool has_gif_extension(const wchar_t* path) {
    if (!path) return false;
    const wchar_t* dot = std::wcsrchr(path, L'.');
    if (!dot) return false;
    const wchar_t* e = dot + 1;
    if (std::wcslen(e) != 3) return false;
    auto low = [](wchar_t c) { return (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c; };
    return low(e[0]) == L'g' && low(e[1]) == L'i' && low(e[2]) == L'f';
}

bool read_meta_uint(IWICMetadataQueryReader* reader, const wchar_t* name, UINT& out) {
    if (!reader) return false;
    PROPVARIANT pv{};
    if (FAILED(reader->GetMetadataByName(name, &pv))) {
        PropVariantClear(&pv);
        return false;
    }
    bool ok = false;
    switch (pv.vt) {
    case VT_UI1: out = pv.bVal; ok = true; break;
    case VT_UI2: out = pv.uiVal; ok = true; break;
    case VT_UI4: out = pv.ulVal; ok = true; break;
    case VT_I1: out = (UINT)(int)pv.cVal; ok = true; break;
    case VT_I2: out = (UINT)(int)pv.iVal; ok = true; break;
    case VT_I4: out = (UINT)pv.lVal; ok = true; break;
    case VT_BOOL: out = pv.boolVal != VARIANT_FALSE ? 1u : 0u; ok = true; break;
    default: break;
    }
    PropVariantClear(&pv);
    return ok;
}

bool frame_to_bgra(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                   UINT& out_w, UINT& out_h, std::vector<uint8_t>& pixels,
                   uint64_t max_bytes = UINT64_MAX) {
    IWICFormatConverter* conv = nullptr;
    if (FAILED(factory->CreateFormatConverter(&conv)) || !conv) return false;
    HRESULT hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                  nullptr, 0.0f, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) { conv->Release(); return false; }
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > kMaxImageDim || h > kMaxImageDim) {
        conv->Release();
        return false;
    }
    if ((uint64_t)w * (uint64_t)h * 4u > max_bytes) {
        conv->Release();
        return false;
    }
    const UINT pitch = w * 4;
    const UINT size = w * h * 4;
    pixels.resize((size_t)w * h * 4);
    hr = conv->CopyPixels(nullptr, pitch, size, pixels.data());
    conv->Release();
    if (FAILED(hr)) {
        pixels.clear();
        return false;
    }
    out_w = w;
    out_h = h;
    return true;
}

void premultiply_bgra_inplace(std::vector<uint8_t>& pixels) {
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
        const uint32_t a = pixels[i + 3];
        pixels[i + 0] = (uint8_t)(pixels[i + 0] * a / 255);
        pixels[i + 1] = (uint8_t)(pixels[i + 1] * a / 255);
        pixels[i + 2] = (uint8_t)(pixels[i + 2] * a / 255);
    }
}

ID3D11ShaderResourceView* create_static_srv_from_bgra(ID3D11Device* dev, UINT w, UINT h,
                                                       std::vector<uint8_t>& pixels) {
    if (!dev || pixels.size() != (size_t)w * h * 4) return nullptr;
    premultiply_bgra_inplace(pixels);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels.data();
    init.SysMemPitch = w * 4;

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr)) {
        std::printf("[image] CreateTexture2D failed hr=0x%08X\n", (unsigned)hr);
        return nullptr;
    }
    ID3D11ShaderResourceView* srv = nullptr;
    hr = dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    if (FAILED(hr) || !srv) return nullptr;
    return srv;
}

ID3D11ShaderResourceView* make_static_from_frame(ID3D11Device* dev, IWICImagingFactory* factory,
                                                 IWICBitmapFrameDecode* frame,
                                                 int* out_w, int* out_h) {
    UINT w = 0, h = 0;
    std::vector<uint8_t> pixels;
    if (!frame_to_bgra(factory, frame, w, h, pixels)) return nullptr;
    ID3D11ShaderResourceView* srv = create_static_srv_from_bgra(dev, w, h, pixels);
    if (srv) {
        if (out_w) *out_w = (int)w;
        if (out_h) *out_h = (int)h;
    }
    return srv;
}

bool decode_gif_animation(IWICImagingFactory* factory, IWICBitmapDecoder* decoder,
                          UINT frame_count, ImageAnimation& out) {
    if (!factory || !decoder || frame_count < 2 || frame_count > kMaxGifFrames) return false;

    UINT canvas_w = 0, canvas_h = 0;
    IWICMetadataQueryReader* global_meta = nullptr;
    if (SUCCEEDED(decoder->GetMetadataQueryReader(&global_meta)) && global_meta) {
        read_meta_uint(global_meta, L"/logscrdesc/Width", canvas_w);
        read_meta_uint(global_meta, L"/logscrdesc/Height", canvas_h);
        global_meta->Release();
    }

    if (canvas_w == 0 || canvas_h == 0) {
        for (UINT i = 0; i < frame_count; ++i) {
            IWICBitmapFrameDecode* frame = nullptr;
            if (FAILED(decoder->GetFrame(i, &frame)) || !frame) return false;
            UINT fw = 0, fh = 0;
            frame->GetSize(&fw, &fh);
            UINT left = 0, top = 0;
            IWICMetadataQueryReader* fm = nullptr;
            if (SUCCEEDED(frame->GetMetadataQueryReader(&fm)) && fm) {
                read_meta_uint(fm, L"/imgdesc/Left", left);
                read_meta_uint(fm, L"/imgdesc/Top", top);
                fm->Release();
            }
            frame->Release();
            if (fw > kMaxImageDim || fh > kMaxImageDim) return false;
            canvas_w = std::max(canvas_w, left + fw);
            canvas_h = std::max(canvas_h, top + fh);
        }
    }

    if (canvas_w == 0 || canvas_h == 0 || canvas_w > kMaxImageDim || canvas_h > kMaxImageDim)
        return false;

    const uint64_t frame_bytes = (uint64_t)canvas_w * (uint64_t)canvas_h * 4u;
    if (frame_bytes == 0 || frame_bytes > kMaxGifBytes ||
        frame_bytes * ((uint64_t)frame_count + 3u) > kMaxGifBytes) {
        return false;
    }

    out.width = (int)canvas_w;
    out.height = (int)canvas_h;
    out.frames.clear();
    out.frames.reserve(frame_count);

    std::vector<uint8_t> canvas((size_t)frame_bytes, 0);
    std::vector<uint8_t> previous;
    std::vector<uint8_t> frame_pixels;

    for (UINT i = 0; i < frame_count; ++i) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (FAILED(decoder->GetFrame(i, &frame)) || !frame) return false;

        UINT left = 0, top = 0, delay_units = 0, disposal = 0;
        IWICMetadataQueryReader* fm = nullptr;
        if (SUCCEEDED(frame->GetMetadataQueryReader(&fm)) && fm) {
            read_meta_uint(fm, L"/imgdesc/Left", left);
            read_meta_uint(fm, L"/imgdesc/Top", top);
            read_meta_uint(fm, L"/grctlext/Delay", delay_units);
            read_meta_uint(fm, L"/grctlext/Disposal", disposal);
            fm->Release();
        }

        UINT fw = 0, fh = 0;
        if (!frame_to_bgra(factory, frame, fw, fh, frame_pixels, frame_bytes)) {
            frame->Release();
            return false;
        }
        frame->Release();

        if (disposal == 3) previous = canvas;

        if (left < canvas_w && top < canvas_h) {
            const UINT copy_w = std::min(fw, canvas_w - left);
            const UINT copy_h = std::min(fh, canvas_h - top);
            for (UINT y = 0; y < copy_h; ++y) {
                const uint8_t* src = frame_pixels.data() + (size_t)y * fw * 4;
                uint8_t* dst = canvas.data() + ((size_t)(top + y) * canvas_w + left) * 4;
                for (UINT x = 0; x < copy_w; ++x) {
                    const uint8_t a = src[x * 4 + 3];
                    if (a == 0) continue;
                    dst[x * 4 + 0] = src[x * 4 + 0];
                    dst[x * 4 + 1] = src[x * 4 + 1];
                    dst[x * 4 + 2] = src[x * 4 + 2];
                    dst[x * 4 + 3] = a;
                }
            }
        }

        ImageAnimationFrame out_frame;
        out_frame.bgra = canvas;
        out_frame.delay_ms = (int)delay_units * 10;
        if (out_frame.delay_ms < 20) out_frame.delay_ms = 100;
        premultiply_bgra_inplace(out_frame.bgra);
        out.frames.push_back(std::move(out_frame));

        if (disposal == 2) {
            if (left < canvas_w && top < canvas_h) {
                const UINT clear_w = std::min(fw, canvas_w - left);
                const UINT clear_h = std::min(fh, canvas_h - top);
                for (UINT y = 0; y < clear_h; ++y) {
                    uint8_t* dst = canvas.data() + ((size_t)(top + y) * canvas_w + left) * 4;
                    std::memset(dst, 0, (size_t)clear_w * 4);
                }
            }
        } else if (disposal == 3) {
            canvas.swap(previous);
        }
    }
    return out.frames.size() >= 2;
}

} // namespace

ID3D11ShaderResourceView* load_image_srv(ID3D11Device* dev, const wchar_t* path,
                                         int* out_w, int* out_h) {
    if (!dev || !path) return nullptr;

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IWICImagingFactory), (void**)&factory);
    if (FAILED(hr)) {
        std::printf("[image] CoCreateInstance(WIC) failed hr=0x%08X\n", (unsigned)hr);
        return nullptr;
    }

    IWICBitmapDecoder* decoder = nullptr;
    hr = factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) {
        std::printf("[image] CreateDecoderFromFilename failed hr=0x%08X\n", (unsigned)hr);
        factory->Release();
        return nullptr;
    }

    // 仅 GIF 才进入多帧检查；PNG/JPG/BMP/WebP 保持原单帧静态路径，不读取帧表。
    if (has_gif_extension(path)) {
        UINT count = 0;
        if (SUCCEEDED(decoder->GetFrameCount(&count)) && count > 1) {
            ImageAnimation animation;
            if (decode_gif_animation(factory, decoder, count, animation)) {
                const int aw = animation.width;
                const int ah = animation.height;
                ID3D11ShaderResourceView* animated = create_animated_texture(dev, std::move(animation));
                if (animated) {
                    if (out_w) *out_w = aw;
                    if (out_h) *out_h = ah;
                    decoder->Release();
                    factory->Release();
                    return animated;
                }
            }
        }
    }

    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr)) {
        std::printf("[image] GetFrame failed hr=0x%08X\n", (unsigned)hr);
        decoder->Release();
        factory->Release();
        return nullptr;
    }

    ID3D11ShaderResourceView* srv = make_static_from_frame(dev, factory, frame, out_w, out_h);
    frame->Release();
    decoder->Release();
    factory->Release();
    return srv;
}

} // namespace z2z
