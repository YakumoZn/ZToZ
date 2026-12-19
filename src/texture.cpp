#include "texture.h"
#include <vector>

namespace z2z {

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
