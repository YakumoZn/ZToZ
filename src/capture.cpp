#include "capture.h"
#include <cstdio>
#include <mutex>
#include <map>
#include <vector>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#pragma comment(lib, "d3dcompiler.lib")

namespace z2z {

static constexpr DWORD kAcquireTimeoutMs = 16;   // 采集轮询超时（静态画面复用上一帧）
static constexpr DWORD kRebuildBackoffMs = 500;  // AcquireNextFrame 失败后的重建冷却（>=500ms）
static constexpr DWORD kDuplicateRetryMs = 1000; // 无可用输出时等待重试

void DxgiDesktopCapture::log_error_once(HRESULT hr, const char* msg) {
    if (last_logged_error_ == hr) return;
    last_logged_error_ = hr;
    std::printf("[capture] %s (hr=0x%08X)\n", msg, (unsigned)hr);
    fflush(stdout);
}

// ---- 同进程共享 DXGI 采集池 ----
static HMONITOR normalize_monitor(HMONITOR monitor) {
    if (monitor) return monitor;
    POINT p{0, 0};
    return MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
}
static std::mutex g_dxgi_pool_mutex;
static std::map<HMONITOR, std::weak_ptr<DxgiDesktopCapture>> g_dxgi_pool;

std::shared_ptr<DxgiDesktopCapture> acquire_shared_dxgi_capture(ID3D11Device* consumer_dev, HMONITOR monitor) {
    HMONITOR key = normalize_monitor(monitor);
    std::lock_guard<std::mutex> lk(g_dxgi_pool_mutex);
    auto it = g_dxgi_pool.find(key);
    if (it != g_dxgi_pool.end()) {
        if (auto sp = it->second.lock()) return sp;   // 复用同显示器实例，绝不再建 DuplicateOutput
        g_dxgi_pool.erase(it);
    }
    std::shared_ptr<DxgiDesktopCapture> sp(
        new DxgiDesktopCapture(),
        [key](DxgiDesktopCapture* p) {
            p->shutdown();
            delete p;
            std::lock_guard<std::mutex> lk2(g_dxgi_pool_mutex);
            g_dxgi_pool.erase(key);
        });
    sp->init(consumer_dev, key);
    g_dxgi_pool[key] = sp;
    return sp;
}

bool DxgiDesktopCapture::init(ID3D11Device* consumerDevice) {
    consumer_dev_ = consumerDevice;
    monitor_ = nullptr;
    running_ = true;
    thread_ = std::thread(&DxgiDesktopCapture::capture_loop, this);
    return true;
}

bool DxgiDesktopCapture::init(ID3D11Device* consumerDevice, HMONITOR monitor) {
    consumer_dev_ = consumerDevice;
    monitor_ = monitor;
    running_ = true;
    thread_ = std::thread(&DxgiDesktopCapture::capture_loop, this);
    return true;
}

void DxgiDesktopCapture::shutdown() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    release_duplication();
    release_cursor_rs();
    release_shared_textures();
    release_capture_device();
    hdr_ = false;
    consumer_dev_ = nullptr;
}

void DxgiDesktopCapture::capture_loop() {
    int consecutive_fail = 0;
    HRESULT last_acquire_logged = S_OK;
    while (running_) {
        if (device_reset_pending_) {
            if (swap_.any_reading()) { Sleep(50); continue; }
            release_cursor_rs();
            release_shared_textures();
            release_capture_device();
            device_reset_pending_ = false;
        }
        if (!dup_) {
            if (!create_duplication()) {
                active_ = false;
                Sleep(kDuplicateRetryMs);   // 桌面不可用（远程会话/独占等），1s 后重试
                continue;
            }
            last_acquire_logged = S_OK;
        }

        DXGI_OUTDUPL_FRAME_INFO fi{};
        IDXGIResource* res = nullptr;
        HRESULT hr = dup_->AcquireNextFrame(kAcquireTimeoutMs, &fi, &res);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            // 画面静止：复用上一帧（仅当共享槽仍有效时）
            active_ = swap_.slots[0].texA != nullptr;
            consecutive_fail = 0;
            last_acquire_logged = S_OK;
            continue;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            if (last_acquire_logged != hr)
                std::printf("[capture] ACCESS_LOST, rebuilding duplication\n");
            last_acquire_logged = hr;
            last_error_ = hr;
            if (res) { res->Release(); res = nullptr; }
            release_duplication();
            active_ = false;
            Sleep(kRebuildBackoffMs);
            continue;
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            if (last_acquire_logged != hr)
                std::printf("[capture] capture device removed/reset hr=0x%08X, rebuilding\n", (unsigned)hr);
            last_acquire_logged = hr;
            last_error_ = hr;
            if (res) { res->Release(); res = nullptr; }
            release_duplication();
            active_ = false;
            device_reset_pending_ = true;   // 等读端退出后再释放设备侧共享纹理
            Sleep(kDuplicateRetryMs);
            continue;
        }
        if (hr == DXGI_ERROR_ACCESS_DENIED || hr == DXGI_ERROR_UNSUPPORTED || hr == E_ACCESSDENIED) {
            last_error_ = hr;
            if (res) { res->Release(); res = nullptr; }
            release_duplication();
            active_ = false;
            Sleep(kRebuildBackoffMs);
            continue;
        }
        if (FAILED(hr)) {
            if (last_acquire_logged != hr)
                std::printf("[capture] AcquireNextFrame failed hr=0x%08X\n", (unsigned)hr);
            last_acquire_logged = hr;
            last_error_ = hr;
            if (res) { res->Release(); res = nullptr; }
            if (++consecutive_fail > 5) {   // 连续失败超 5 次：主动重建 duplication，绝不卡在旧帧
                release_duplication();
                consecutive_fail = 0;
                Sleep(kRebuildBackoffMs);
            } else {
                Sleep(100);
            }
            continue;
        }
        consecutive_fail = 0;
        last_acquire_logged = S_OK;

        const bool has_new_desktop = (fi.LastPresentTime.QuadPart != 0);
        const bool cursor_updated = (fi.LastMouseUpdateTime.QuadPart != 0) || (fi.PointerShapeBufferSize > 0);
        if (capture_cursor_ && (has_new_desktop || cursor_updated)) update_cursor_shape(dup_, fi);

        ID3D11Texture2D* desktopTex = nullptr;
        if (has_new_desktop) {
            res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&desktopTex);
        }
        res->Release();
        if (desktopTex) {
            D3D11_TEXTURE2D_DESC d{};
            desktopTex->GetDesc(&d);
            if (!logged_frame_info_) {
                std::printf("[capture] desktop frame: %ux%u format=%d\n", d.Width, d.Height, (int)d.Format);
                logged_frame_info_ = true;
            }
            if (ensure_shared_textures(d.Width, d.Height, d.Format)) {
                ensure_cursor_rs(d.Width, d.Height);
                composite_cursor(desktopTex);
                active_ = true;
            }
            desktopTex->Release();
        } else if (cursor_updated && clean_tex_) {
            // 仅鼠标移动/形状变化：基于干净桌面重新合成并发布（杜绝光标停住不刷新）
            composite_cursor(clean_tex_);
            active_ = true;
        }
        dup_->ReleaseFrame();
    }
}

bool DxgiDesktopCapture::create_duplication() {
    // 枚举适配器，找到「有显示器输出」的那个（双显卡下默认适配器可能无输出）
    hdr_ = false;
    IDXGIFactory1* factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory);
    if (FAILED(hr)) {
        log_error_once(hr, "CreateDXGIFactory1 failed");
        return false;
    }

    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput* output = nullptr;
    for (UINT i = 0; ; ++i) {
        IDXGIAdapter1* a = nullptr;
        HRESULT e = factory->EnumAdapters1(i, &a);
        if (e == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(e)) continue;
        // 遍历该适配器所有输出，匹配目标显示器（monitor_ == nullptr 时取首个）
        for (UINT j = 0; ; ++j) {
            IDXGIOutput* o = nullptr;
            if (a->EnumOutputs(j, &o) == DXGI_ERROR_NOT_FOUND) break;
            if (!o) continue;
            if (monitor_ != nullptr) {
                DXGI_OUTPUT_DESC od{};
                o->GetDesc(&od);
                if (od.Monitor != monitor_) { o->Release(); continue; }
            }
            adapter = a; output = o;   // 找到（不释放）
            break;
        }
        if (output) break;
        a->Release();
    }
    factory->Release();

    if (!adapter || !output) {
        log_error_once(DXGI_ERROR_NOT_FOUND, "no adapter with a display output found");
        return false;
    }

    // 当前输出是否 HDR10（IDXGIOutput6；不支持则静默忽略）
    {
        IDXGIOutput6* output6 = nullptr;
        if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), (void**)&output6)) && output6) {
            DXGI_OUTPUT_DESC1 od1{};
            if (SUCCEEDED(output6->GetDesc1(&od1)))
                hdr_ = (od1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
            output6->Release();
        }
    }

    // 采集设备必须在「输出所属适配器」上创建（DuplicateOutput 要求同适配器）
    if (!devA_) {
        D3D_FEATURE_LEVEL fl{};
        hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                               nullptr, 0, D3D11_SDK_VERSION, &devA_, &fl, &ctxA_);
        if (FAILED(hr)) {
            log_error_once(hr, "D3D11CreateDevice(adapter) failed");
            output->Release(); adapter->Release();
            return false;
        }
    }

    DXGI_OUTPUT_DESC od{};
    output->GetDesc(&od);
    UINT w = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    UINT h = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
    // 共享纹理延迟到首帧按实际 Format/尺寸创建（见 capture_loop）

    // DuplicateOutput 在 IDXGIOutput1 上（不是 IDXGIOutput）
    IDXGIOutput1* output1 = nullptr;
    hr = output->QueryInterface(__uuidof(IDXGIOutput1), (void**)&output1);
    output->Release();
    if (FAILED(hr) || !output1) {
        log_error_once(FAILED(hr) ? hr : E_FAIL, "QueryInterface(IDXGIOutput1) failed");
        adapter->Release();
        return false;
    }

    hr = output1->DuplicateOutput(devA_, &dup_);
    output1->Release();
    if (FAILED(hr)) {
        log_error_once(hr, "DuplicateOutput failed (busy/session/exclusive?)");
        last_error_ = hr;
        dup_ = nullptr;
        adapter->Release();
        return false;
    }

    adapter->Release();
    last_logged_error_ = S_OK;
    std::printf("[capture] duplication OK %ux%u\n", w, h);
    return true;
}

void DxgiDesktopCapture::release_duplication() {
    if (dup_) { dup_->Release(); dup_ = nullptr; }
}

bool DxgiDesktopCapture::ensure_shared_textures(UINT w, UINT h, DXGI_FORMAT format) {
    // 尺寸/格式不变且已创建 → 复用
    if (swap_.slots[0].texA && width_ == w && height_ == h && format_ == format) return true;
    // 等待消费端释放所有在读槽（防 srvB 使用期间被 Release 导致卡死/崩溃）；500ms 超时则本帧跳过
    for (int i = 0; i < 500 && swap_.any_reading(); ++i) Sleep(1);
    if (swap_.any_reading()) return false;   // 超时保护：绝不无限空转
    release_shared_textures();
    auto fail = [this]() {
        release_shared_textures();
        active_ = false;
        return false;
    };

    for (size_t s = 0; s < swap_.slots.size(); ++s) {
        auto& slot = swap_.slots[s];
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = format;   // 桌面帧实际格式（与 CopyResource 一致）
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;   // 供光标合成渲染
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

        HRESULT hr = devA_->CreateTexture2D(&td, nullptr, &slot.texA);
        if (FAILED(hr)) {
            log_error_once(hr, "CreateTexture2D failed");
            return fail();
        }
        hr = slot.texA->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&slot.mutexA);
        if (FAILED(hr)) {
            log_error_once(hr, "QueryInterface(IDXGIKeyedMutex) failed");
            return fail();
        }

        IDXGIResource* dxgiRes = nullptr;
        slot.texA->QueryInterface(__uuidof(IDXGIResource), (void**)&dxgiRes);
        HANDLE handle = nullptr;
        hr = dxgiRes->GetSharedHandle(&handle);
        dxgiRes->Release();
        if (FAILED(hr)) {
            log_error_once(hr, "GetSharedHandle failed");
            return fail();
        }

        // 设备 B 打开共享纹理（ID3D11Device 方法线程安全，可从采集线程调用）
        hr = consumer_dev_->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), (void**)&slot.texB);
        if (FAILED(hr)) {
            log_error_once(hr, "OpenSharedResource failed");
            return fail();
        }
        consumer_dev_->CreateShaderResourceView(slot.texB, nullptr, &slot.srvB);
        slot.texB->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&slot.mutexB);
    }
    width_ = w; height_ = h; format_ = format;
    last_logged_error_ = S_OK;
    return true;
}

void DxgiDesktopCapture::release_shared_textures() {
    for (auto& slot : swap_.slots) {
        if (slot.srvB)   slot.srvB->Release();
        if (slot.mutexB) slot.mutexB->Release();
        if (slot.texB)   slot.texB->Release();
        if (slot.mutexA) slot.mutexA->Release();
        if (slot.texA)   slot.texA->Release();
        slot = SharedFrameSlot{};
    }
    width_ = height_ = 0;
    format_ = DXGI_FORMAT_UNKNOWN;
}

void DxgiDesktopCapture::release_capture_device() {
    if (ctxA_) { ctxA_->Release(); ctxA_ = nullptr; }
    if (devA_) { devA_->Release(); devA_ = nullptr; }
}

static const char* kCursorHLSL = R"(
cbuffer CB : register(b0) {
    float2 cursorOrigin;
    float2 cursorSize;
    int cursorType;   // 2=COLOR 1=MONO 4=MASKED（DXGI_OUTDUPL_POINTER_SHAPE_TYPE）
    int pad;
}
Texture2D cleanTex : register(t0);
Texture2D cursorTex : register(t1);
SamplerState samp : register(s0);
struct VSOut { float4 pos : SV_POSITION; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    return o;
}
float4 PS(VSOut i) : SV_TARGET {
    float2 px = i.pos.xy;
    float4 bg = cleanTex.Load(int3((int)px.x, (int)px.y, 0));
    float2 rel = px - cursorOrigin;
    if (rel.x < 0.0 || rel.y < 0.0 || rel.x >= cursorSize.x || rel.y >= cursorSize.y) return bg;
    float4 c = cursorTex.Load(int3((int)rel.x, (int)rel.y, 0));   // 1:1 像素采样
    if (cursorType == 2) {   // COLOR：straight alpha（c.a==0 原样返回 bg，杜绝黑框）
        float3 rgb = bg.rgb * (1.0 - c.a) + c.rgb * c.a;
        return float4(rgb, bg.a);
    } else if (cursorType == 1) {   // MONOCHROME：R=AND, G=XOR
        if (c.g > 0.5) return (c.r > 0.5) ? float4(1,1,1,1) - bg : float4(1,1,1,1);
        else return (c.r > 0.5) ? bg : float4(0,0,0,1);
    } else {   // MASKED_COLOR (4)
        if (c.a > 0.5) return float4(bg.rgb + c.rgb, bg.a);   // XOR
        else return float4(c.rgb, bg.a);                       // cover
    }
}
)";

bool DxgiDesktopCapture::ensure_cursor_rs(UINT w, UINT h) {
    if (clean_tex_ && width_ == w && height_ == h) return true;
    release_cursor_rs();

    D3D11_TEXTURE2D_DESC cd{};
    cd.Width = w; cd.Height = h; cd.MipLevels = 1; cd.ArraySize = 1;
    cd.Format = format_; cd.SampleDesc.Count = 1;
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(devA_->CreateTexture2D(&cd, nullptr, &clean_tex_))) return false;
    devA_->CreateShaderResourceView(clean_tex_, nullptr, &clean_srv_);
    devA_->CreateRenderTargetView(clean_tex_, nullptr, &clean_rtv_);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = 256; td.Height = 256; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    devA_->CreateTexture2D(&td, nullptr, &cursor_tex_);
    devA_->CreateShaderResourceView(cursor_tex_, nullptr, &cursor_srv_);

    ID3DBlob* vs = nullptr, * ps = nullptr, * err = nullptr;
    if (FAILED(D3DCompile(kCursorHLSL, (SIZE_T)strlen(kCursorHLSL), nullptr, nullptr, nullptr, "VS", "vs_4_0", 0, 0, &vs, &err))) { if (err) err->Release(); return false; }
    if (FAILED(D3DCompile(kCursorHLSL, (SIZE_T)strlen(kCursorHLSL), nullptr, nullptr, nullptr, "PS", "ps_4_0", 0, 0, &ps, &err))) { if (err) err->Release(); vs->Release(); return false; }
    devA_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &cursor_vs_);
    devA_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &cursor_ps_);
    vs->Release(); ps->Release();

    D3D11_BUFFER_DESC bd{}; bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    devA_->CreateBuffer(&bd, nullptr, &cursor_cb_);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    devA_->CreateSamplerState(&sd, &cursor_samp_);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;   // 关键：全屏三角形默认 CULL_BACK 会被整体剔除
    rd.FrontCounterClockwise = false;
    devA_->CreateRasterizerState(&rd, &cursor_rs_);
    std::printf("[capture] cursor pipeline OK\n");
    fflush(stdout);
    return true;
}

void DxgiDesktopCapture::release_cursor_rs() {
    if (cursor_rs_) { cursor_rs_->Release(); cursor_rs_ = nullptr; }
    if (cursor_samp_) { cursor_samp_->Release(); cursor_samp_ = nullptr; }
    if (cursor_cb_) { cursor_cb_->Release(); cursor_cb_ = nullptr; }
    if (cursor_ps_) { cursor_ps_->Release(); cursor_ps_ = nullptr; }
    if (cursor_vs_) { cursor_vs_->Release(); cursor_vs_ = nullptr; }
    if (cursor_srv_) { cursor_srv_->Release(); cursor_srv_ = nullptr; }
    if (cursor_tex_) { cursor_tex_->Release(); cursor_tex_ = nullptr; }
    if (clean_rtv_) { clean_rtv_->Release(); clean_rtv_ = nullptr; }
    if (clean_srv_) { clean_srv_->Release(); clean_srv_ = nullptr; }
    if (clean_tex_) { clean_tex_->Release(); clean_tex_ = nullptr; }
}

void DxgiDesktopCapture::update_cursor_shape(IDXGIOutputDuplication* dup, const DXGI_OUTDUPL_FRAME_INFO& fi) {
    // 仅当指针确实更新时才刷新缓存；静止时 LastMouseUpdateTime==0，保留上一帧可见性（防光标停住消失）
    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        cursor_pos_x_ = fi.PointerPosition.Position.x;
        cursor_pos_y_ = fi.PointerPosition.Position.y;
        cursor_visible_ = fi.PointerPosition.Visible != FALSE;
    }
    if (fi.PointerShapeBufferSize == 0) return;
    UINT need = fi.PointerShapeBufferSize;
    std::vector<uint8_t> buf(need);
    UINT got = 0;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO psi{};
    HRESULT sshr = dup->GetFramePointerShape(need, buf.data(), &got, &psi);
    if (sshr == DXGI_ERROR_MORE_DATA) {   // 缓冲区不足：按返回所需大小重试一次
        buf.resize(got > need ? got : need * 2);
        sshr = dup->GetFramePointerShape((UINT)buf.size(), buf.data(), &got, &psi);
    }
    if (FAILED(sshr)) {
        static int serr = 0;
        if (serr++ < 5) { char m[128]; snprintf(m, sizeof(m), "[capture] cursor shape ERR hr=0x%08X\n", (unsigned)sshr); std::printf("%s", m); fflush(stdout); OutputDebugStringA(m); }
        return;
    }

    cursor_type_ = (int)psi.Type;
    cursor_w_ = (int)psi.Width; cursor_h_ = (int)psi.Height;
    cursor_hot_x_ = (int)psi.HotSpot.x; cursor_hot_y_ = (int)psi.HotSpot.y;
    cursor_pitch_ = psi.Pitch;

    const int w = cursor_w_, h = cursor_h_;
    if (w <= 0 || h <= 0 || w > 256 || h > 512) { cursor_w_ = cursor_h_ = 0; return; }

    if (psi.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
        // BGRA → RGBA（R/B 交换，保留 Alpha），匹配 R8G8B8A8 光标纹理
        cursor_rgba_.resize((size_t)w * h * 4);
        for (int row = 0; row < h; ++row) {
            const uint8_t* s = buf.data() + (size_t)row * cursor_pitch_;
            uint8_t* px = cursor_rgba_.data() + (size_t)row * w * 4;
            for (int col = 0; col < w; ++col) {
                px[col * 4 + 0] = s[col * 4 + 2];   // R
                px[col * 4 + 1] = s[col * 4 + 1];   // G
                px[col * 4 + 2] = s[col * 4 + 0];   // B
                px[col * 4 + 3] = s[col * 4 + 3];   // A
            }
        }
    } else if (psi.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        const int half_h = h / 2;   // 上半 AND，下半 XOR；可见高度 = h/2
        cursor_rgba_.resize((size_t)w * half_h * 4);
        for (int row = 0; row < half_h; ++row) {
            const uint8_t* and_row = buf.data() + (size_t)row * cursor_pitch_;
            const uint8_t* xor_row = buf.data() + (size_t)(row + half_h) * cursor_pitch_;
            for (int col = 0; col < w; ++col) {
                const uint8_t andb = (and_row[col / 8] >> (7 - (col % 8))) & 1;
                const uint8_t xorb = (xor_row[col / 8] >> (7 - (col % 8))) & 1;
                uint8_t* px = cursor_rgba_.data() + ((size_t)row * w + col) * 4;
                px[0] = andb ? 255 : 0;
                px[1] = xorb ? 255 : 0;
                px[2] = 0; px[3] = 255;
            }
        }
        cursor_h_ = half_h;   // 可见高度修正（h=96 → 48）
    } else if (psi.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        cursor_rgba_.resize((size_t)w * h * 4);
        for (int row = 0; row < h; ++row) {
            const uint8_t* src = buf.data() + (size_t)row * cursor_pitch_;
            for (int col = 0; col < w; ++col) {
                const uint8_t* s = src + (size_t)col * 4;
                uint8_t* px = cursor_rgba_.data() + ((size_t)row * w + col) * 4;
                px[0] = s[2]; px[1] = s[1]; px[2] = s[0];   // BGR → RGB（与 COLOR 一致）
                px[3] = (s[3] & 0xFF) ? 255 : 0;
            }
        }
    } else {
        cursor_w_ = cursor_h_ = 0;
        return;
    }
    cursor_shape_dirty_ = true;

    // 形状日志：仅当 (type,w,h,hot) 变化时打印，且累计 ≤ 5 次，杜绝刷屏
    static int shape_log_count = 0;
    static int last_sig[5] = {-1, -1, -1, -1, -1};
    int sig[5] = {(int)psi.Type, cursor_w_, cursor_h_, cursor_hot_x_, cursor_hot_y_};
    if ((sig[0] != last_sig[0] || sig[1] != last_sig[1] || sig[2] != last_sig[2] ||
         sig[3] != last_sig[3] || sig[4] != last_sig[4]) && shape_log_count < 5) {
        char smsg[192];
        snprintf(smsg, sizeof(smsg), "[capture] cursor shape: type=%u %ux%u hot=(%d,%d) pitch=%u hr=0x%08X\n",
                 (unsigned)psi.Type, (unsigned)cursor_w_, (unsigned)cursor_h_, cursor_hot_x_, cursor_hot_y_, (unsigned)cursor_pitch_, (unsigned)sshr);
        std::printf("%s", smsg); fflush(stdout); OutputDebugStringA(smsg);
        last_sig[0] = sig[0]; last_sig[1] = sig[1]; last_sig[2] = sig[2]; last_sig[3] = sig[3]; last_sig[4] = sig[4];
        shape_log_count++;
    }
}

void DxgiDesktopCapture::composite_cursor(ID3D11Texture2D* src) {
    SharedFrameSlot* slot = swap_.acquire_for_write();
    if (!slot || !slot->texA) return;
    slot->mutexA->AcquireSync(SharedTextureSwapChain::kKey, INFINITE);
    if (src != clean_tex_) ctxA_->CopyResource(clean_tex_, src);
    ctxA_->CopyResource(slot->texA, clean_tex_);   // 先拷贝干净桌面，杜绝光标鬼影

    if (capture_cursor_ && cursor_visible_ && cursor_w_ > 0 && cursor_h_ > 0 && cursor_srv_) {
        if (cursor_shape_dirty_ && !cursor_rgba_.empty()) {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctxA_->Map(cursor_tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                for (int row = 0; row < cursor_h_; ++row)
                    std::memcpy((uint8_t*)m.pData + (size_t)row * m.RowPitch, cursor_rgba_.data() + (size_t)row * cursor_w_ * 4, (size_t)cursor_w_ * 4);
                ctxA_->Unmap(cursor_tex_, 0);
            }
            cursor_shape_dirty_ = false;
        }
        ID3D11RenderTargetView* rtv = nullptr;
        devA_->CreateRenderTargetView(slot->texA, nullptr, &rtv);
        if (rtv) {
            struct CB { float origin[2]; float size[2]; int type; int pad; } cb;
            cb.origin[0] = (float)(cursor_pos_x_ - cursor_hot_x_);
            cb.origin[1] = (float)(cursor_pos_y_ - cursor_hot_y_);
            cb.size[0] = (float)cursor_w_; cb.size[1] = (float)cursor_h_;
            cb.type = cursor_type_; cb.pad = 0;
            ctxA_->UpdateSubresource(cursor_cb_, 0, nullptr, &cb, 0, 0);
            ctxA_->OMSetRenderTargets(1, &rtv, nullptr);
            D3D11_VIEWPORT vp{ 0, 0, (float)width_, (float)height_, 0.0f, 1.0f };
            ctxA_->RSSetViewports(1, &vp);
            ctxA_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctxA_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctxA_->IASetInputLayout(nullptr);
            ctxA_->VSSetShader(cursor_vs_, nullptr, 0);
            ctxA_->PSSetShader(cursor_ps_, nullptr, 0);
            ctxA_->VSSetConstantBuffers(0, 1, &cursor_cb_);
            ctxA_->PSSetConstantBuffers(0, 1, &cursor_cb_);
            ctxA_->PSSetShaderResources(0, 1, &clean_srv_);
            ctxA_->PSSetShaderResources(1, 1, &cursor_srv_);
            ctxA_->PSSetSamplers(0, 1, &cursor_samp_);
            ctxA_->RSSetState(cursor_rs_);   // CULL_NONE：防全屏三角形被默认 CULL_BACK 剔除
            ctxA_->Draw(3, 0);
            // 显式解绑 RTV 与 SRV，杜绝下一帧 CopyResource 触发 D3D11 hazard
            ID3D11ShaderResourceView* nulls[2] = { nullptr, nullptr };
            ctxA_->PSSetShaderResources(0, 2, nulls);
            ctxA_->OMSetRenderTargets(0, nullptr, nullptr);
            rtv->Release();
            static int draw_log = 0;
            if (draw_log++ < 5) {
                char msg[256];
                snprintf(msg, sizeof(msg), "[capture] cursor draw: pos=(%d,%d) vis=%d has_shape=%d tex=%ux%u slot=%d\n",
                         cursor_pos_x_, cursor_pos_y_, cursor_visible_ ? 1 : 0, 1, width_, height_, 0);
                std::printf("%s", msg); fflush(stdout); OutputDebugStringA(msg);
            }
        }
    } else {
        static int skip_log = 0;
        if (capture_cursor_ && skip_log++ < 5) {
            char msg[256];
            snprintf(msg, sizeof(msg), "[capture] cursor skipped: vis=%d w=%d h=%d\n",
                     cursor_visible_ ? 1 : 0, cursor_w_, cursor_h_);
            std::printf("%s", msg); fflush(stdout); OutputDebugStringA(msg);
        }
    }
    ctxA_->Flush();   // 提交 CopyResource + Draw，确保 GPU 完成后再释放互斥锁
    slot->mutexA->ReleaseSync(SharedTextureSwapChain::kKey);
    swap_.end_write_and_publish(slot);
    if (!first_published_) {
        std::printf("[capture] first frame published\n");
        first_published_ = true;
    }
}

} // namespace z2z
