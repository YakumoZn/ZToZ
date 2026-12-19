#include "image.h"
#include <wincodec.h>
#include <vector>
#include <cstdio>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace z2z {

ID3D11ShaderResourceView* load_image_srv(ID3D11Device* dev, const wchar_t* path,
                                         int* out_w, int* out_h) {
    HRESULT hr;

    IWICImagingFactory* factory = nullptr;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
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
        factory->Release(); return nullptr;
    }

    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr)) {
        std::printf("[image] GetFrame failed hr=0x%08X\n", (unsigned)hr);
        decoder->Release(); factory->Release(); return nullptr;
    }

    IWICFormatConverter* conv = nullptr;
    hr = factory->CreateFormatConverter(&conv);
    if (FAILED(hr)) {
        frame->Release(); decoder->Release(); factory->Release(); return nullptr;
    }
    hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                          nullptr, 0.0f, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        std::printf("[image] FormatConverter initialize failed hr=0x%08X\n", (unsigned)hr);
        conv->Release(); frame->Release(); decoder->Release(); factory->Release(); return nullptr;
    }

    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        std::printf("[image] bad size %ux%u\n", w, h);
        conv->Release(); frame->Release(); decoder->Release(); factory->Release(); return nullptr;
    }

    std::vector<uint32_t> pixels((size_t)w * h);
    hr = conv->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)pixels.data());
    if (FAILED(hr)) {
        std::printf("[image] CopyPixels failed hr=0x%08X\n", (unsigned)hr);
        conv->Release(); frame->Release(); decoder->Release(); factory->Release(); return nullptr;
    }

    conv->Release(); frame->Release(); decoder->Release(); factory->Release();

    // 预乘 Alpha：WIC 32bppBGRA 读作 uint32 为 0xAARRGGBB（内存 B,G,R,A）
    for (uint32_t& p : pixels) {
        uint32_t a = (p >> 24) & 0xFF;
        uint32_t r = ((p >> 16) & 0xFF) * a / 255;
        uint32_t g = ((p >> 8) & 0xFF) * a / 255;
        uint32_t b = (p & 0xFF) * a / 255;
        p = (a << 24) | (r << 16) | (g << 8) | b;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   // 与 WIC BGRA 内存布局一致
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels.data();
    init.SysMemPitch = w * 4;

    ID3D11Texture2D* tex = nullptr;
    hr = dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr)) {
        std::printf("[image] CreateTexture2D failed hr=0x%08X\n", (unsigned)hr);
        return nullptr;
    }

    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();

    if (out_w) *out_w = (int)w;
    if (out_h) *out_h = (int)h;
    return srv;
}

} // namespace z2z
