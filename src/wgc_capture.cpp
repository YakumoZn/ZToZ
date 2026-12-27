#include "wgc_capture.h"
#include <roapi.h>
#include <dxgi1_2.h>
#include <wrl/wrappers/corewrappers.h>
#include <algorithm>
#include <cstdio>

#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "dwmapi.lib")

namespace z2z {

namespace abi_capture  = ABI::Windows::Graphics::Capture;
namespace abi_directx  = ABI::Windows::Graphics::DirectX;
namespace abi_d3d11    = ABI::Windows::Graphics::DirectX::Direct3D11;

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;

bool WgcCapture::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HWND hwnd) {
    release_engine();
    consecutive_errors_ = 0;
    if (own_ctx_ && ctx_) { ctx_->Release(); ctx_ = nullptr; own_ctx_ = false; }
    dev_ = dev; ctx_ = ctx;
    if (!ctx_ && dev_) { dev_->GetImmediateContext(&ctx_); own_ctx_ = true; }
    hwnd_ = hwnd; monitor_ = nullptr;
    return create_engine();
}

bool WgcCapture::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, HMONITOR monitor) {
    release_engine();
    consecutive_errors_ = 0;
    if (own_ctx_ && ctx_) { ctx_->Release(); ctx_ = nullptr; own_ctx_ = false; }
    dev_ = dev; ctx_ = ctx;
    if (!ctx_ && dev_) { dev_->GetImmediateContext(&ctx_); own_ctx_ = true; }
    hwnd_ = nullptr; monitor_ = monitor;
    return create_engine();
}

void WgcCapture::shutdown() {
    release_engine();
    if (out_srv_) { out_srv_->Release(); out_srv_ = nullptr; }
    if (out_tex_) { out_tex_->Release(); out_tex_ = nullptr; }
    out_w_ = out_h_ = 0; src_w_ = src_h_ = 0;
    if (own_ctx_ && ctx_) { ctx_->Release(); }
    ctx_ = nullptr; own_ctx_ = false;
    dev_ = nullptr;
    if (ro_initialized_) { RoUninitialize(); ro_initialized_ = false; }
    hwnd_ = nullptr;
    monitor_ = nullptr;
    consecutive_errors_ = 0;
}

void WgcCapture::release_engine() {
    session_.Reset();
    pool_.Reset();
    item_.Reset();
    winrt_dev_.Reset();
}

bool WgcCapture::create_engine() {
    HRESULT hr;
    auto fail = [this]() { release_engine(); return false; };
    if (!ro_initialized_) {
        hr = RoInitialize(RO_INIT_MULTITHREADED);
        if (SUCCEEDED(hr)) ro_initialized_ = true;
    }
    // RPC_E_CHANGED_MODE 属正常（线程已在其它公寓初始化），绝不当失败处理

    // 开启多线程保护，防 WGC 内部线程并发操作 D3D11 冲突
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev_->QueryInterface(IID_PPV_ARGS(&mt)))) mt->SetMultithreadProtected(TRUE);

    ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(dev_->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) return fail();
    ComPtr<IInspectable> inspect;
    if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi_dev.Get(), &inspect))) return fail();
    if (FAILED(inspect.As(&winrt_dev_))) return fail();

    // 采集目标：GraphicsCaptureItem（经 IGraphicsCaptureItemInterop）
    HStringReference item_class(L"Windows.Graphics.Capture.GraphicsCaptureItem");
    ComPtr<IGraphicsCaptureItemInterop> interop;
    if (FAILED(RoGetActivationFactory(item_class.Get(), IID_PPV_ARGS(&interop)))) return fail();
    ComPtr<abi_capture::IGraphicsCaptureItem> item;
    if (hwnd_) hr = interop->CreateForWindow(hwnd_, IID_PPV_ARGS(&item));
    else       hr = interop->CreateForMonitor(monitor_, IID_PPV_ARGS(&item));
    if (FAILED(hr)) return fail();

    // FreeThreaded 帧池（免 DispatcherQueue）
    HStringReference pool_class(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
    ComPtr<abi_capture::IDirect3D11CaptureFramePoolStatics2> pool_stat;
    if (FAILED(RoGetActivationFactory(pool_class.Get(), IID_PPV_ARGS(&pool_stat)))) return fail();

    ABI::Windows::Graphics::SizeInt32 sz{};
    item->get_Size(&sz);
    if (sz.Width <= 0 || sz.Height <= 0) { sz.Width = 1920; sz.Height = 1080; }
    hr = pool_stat->CreateFreeThreaded(winrt_dev_.Get(),
                                       abi_directx::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                                       2, sz, &pool_);
    if (FAILED(hr)) return fail();

    if (FAILED(pool_->CreateCaptureSession(item.Get(), &session_))) return fail();
    apply_session_options();
    if (FAILED(session_->StartCapture())) return fail();

    item_ = item;
    src_w_ = (UINT)sz.Width; src_h_ = (UINT)sz.Height;
    return true;
}

void WgcCapture::apply_session_options() {
    if (!session_) return;
    ComPtr<abi_capture::IGraphicsCaptureSession2> s2;
    if (SUCCEEDED(session_.As(&s2))) s2->put_IsCursorCaptureEnabled(capture_cursor ? TRUE : FALSE);
    ComPtr<abi_capture::IGraphicsCaptureSession3> s3;
    if (SUCCEEDED(session_.As(&s3))) s3->put_IsBorderRequired(hide_border ? FALSE : TRUE);
}

bool WgcCapture::ensure_output(UINT w, UINT h) {
    if (out_tex_ && out_w_ == w && out_h_ == h) return true;
    if (out_srv_) { out_srv_->Release(); out_srv_ = nullptr; }
    if (out_tex_) { out_tex_->Release(); out_tex_ = nullptr; }
    if (w == 0 || h == 0) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &out_tex_))) return false;
    dev_->CreateShaderResourceView(out_tex_, nullptr, &out_srv_);
    out_w_ = w; out_h_ = h;
    return out_srv_ != nullptr;
}

HRESULT WgcCapture::acquire_frame(ID3D11ShaderResourceView*& srv, int& out_w, int& out_h) {
    srv = nullptr; out_w = 0; out_h = 0;
    if (!pool_ || !ctx_) return E_FAIL;

    // 三态语义：S_OK=收到新帧；S_FALSE=无新帧/重建/0尺寸但有缓存帧（常驻不闪烁）；E_FAIL=真正无帧
    auto return_cached = [&]() -> HRESULT {
        if (out_srv_) { srv = out_srv_; out_w = (int)out_w_; out_h = (int)out_h_; return S_FALSE; }
        return E_FAIL;
    };

    // 连续抽干帧队列，只保留最新帧，避免延迟堆积。
    // 铁律：TryGetNextFrame 队列为空时返回 S_OK 且 *frame == nullptr，
    // 必须显式判空 + 硬上限（最多抽 8 帧），否则高刷窗口会死循环饿死主线程。
    ComPtr<abi_capture::IDirect3D11CaptureFrame> latest;
    for (int i = 0; i < 8; ++i) {
        ComPtr<abi_capture::IDirect3D11CaptureFrame> frame;
        HRESULT hr = pool_->TryGetNextFrame(frame.GetAddressOf());
        if (FAILED(hr)) { ++consecutive_errors_; break; }
        if (!frame) { consecutive_errors_ = 0; break; }   // 队列空：立即非阻塞返回
        latest = frame;
        consecutive_errors_ = 0;
    }
    if (!latest) return return_cached();

    ComPtr<abi_d3d11::IDirect3DSurface> surface;
    if (FAILED(latest->get_Surface(surface.GetAddressOf()))) return return_cached();
    ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
    if (FAILED(surface.As(&access))) return return_cached();
    ComPtr<IDXGISurface> dxgi_surface;
    if (FAILED(access->GetInterface(IID_PPV_ARGS(&dxgi_surface)))) return return_cached();
    ComPtr<ID3D11Texture2D> frame_tex;
    if (FAILED(dxgi_surface.As(&frame_tex))) return return_cached();

    // 底层纹理真实宽高（可能大于 ContentSize，杜绝 CopyResource 尺寸不匹配黑屏）
    D3D11_TEXTURE2D_DESC fdesc{};
    frame_tex->GetDesc(&fdesc);
    UINT fw = fdesc.Width, fh = fdesc.Height;

    ABI::Windows::Graphics::SizeInt32 csz{};
    latest->get_ContentSize(&csz);
    int sw = csz.Width, sh = csz.Height;
    if (sw <= 0 || sh <= 0) return return_cached();

    // 内容尺寸变化 → Recreate 帧池；本帧丢弃，下一帧取新尺寸
    if ((UINT)sw != src_w_ || (UINT)sh != src_h_) {
        ABI::Windows::Graphics::SizeInt32 nsz{ sw, sh };
        HRESULT rehr = pool_->Recreate(winrt_dev_.Get(), abi_directx::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, nsz);
        if (FAILED(rehr)) {
            ++consecutive_errors_;
            return return_cached();
        }
        src_w_ = (UINT)sw; src_h_ = (UINT)sh;
        return return_cached();
    }

    // 裁剪区域：默认整窗，client_area 时取客户区；统一严格 clamp 到 [0, fdesc.Width/Height]
    UINT l = 0, t = 0, r = fw, b = fh;
    if (client_area && hwnd_) {
        RECT ext{}, cli{};
        if (DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext)) == S_OK &&
            GetClientRect(hwnd_, &cli) && cli.right > 0 && cli.bottom > 0) {
            POINT pt{0, 0}; ClientToScreen(hwnd_, &pt);
            LONG lx = pt.x - ext.left, ty = pt.y - ext.top;
            LONG rx = lx + (cli.right - cli.left), by = ty + (cli.bottom - cli.top);
            lx = lx < 0 ? 0 : (lx > (LONG)fw ? (LONG)fw : lx);
            ty = ty < 0 ? 0 : (ty > (LONG)fh ? (LONG)fh : ty);
            rx = rx < lx ? lx : (rx > (LONG)fw ? (LONG)fw : rx);
            by = by < ty ? ty : (by > (LONG)fh ? (LONG)fh : by);
            l = (UINT)lx; t = (UINT)ty; r = (UINT)rx; b = (UINT)by;
        }
    }
    UINT ow = r - l, oh = b - t;
    if (ow == 0 || oh == 0) return return_cached();

    if (!ensure_output(ow, oh)) return return_cached();

    // 统一 CopySubresourceRegion（不再用要求尺寸完全一致的 CopyResource）
    D3D11_BOX box{ l, t, 0, r, b, 1 };
    ctx_->CopySubresourceRegion(out_tex_, 0, 0, 0, 0, frame_tex.Get(), 0, &box);

    srv = out_srv_; out_w = (int)ow; out_h = (int)oh;
    return S_OK;
}

} // namespace z2z
