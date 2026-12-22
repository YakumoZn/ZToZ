#include "capture.h"
#include <cstdio>
#include <mutex>
#include <map>

namespace z2z {

static constexpr DWORD kAcquireTimeoutMs = 16;   // 采集轮询超时（静态画面复用上一帧）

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
    release_shared_textures();
    release_capture_device();
    consumer_dev_ = nullptr;
}

void DxgiDesktopCapture::capture_loop() {
    int consecutive_fail = 0;
    while (running_) {
        if (!dup_) {
            if (!create_duplication()) {
                active_ = false;
                Sleep(1000);   // 桌面不可用（远程会话/独占等），1s 后重试
                continue;
            }
        }

        DXGI_OUTDUPL_FRAME_INFO fi{};
        IDXGIResource* res = nullptr;
        HRESULT hr = dup_->AcquireNextFrame(kAcquireTimeoutMs, &fi, &res);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            // 画面静止：复用上一帧（已发布槽仍有效），不重拷贝
            active_ = true;
            consecutive_fail = 0;
            continue;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            std::printf("[capture] ACCESS_LOST, rebuilding duplication\n");
            last_error_ = hr;
            release_duplication();
            active_ = false;
            Sleep(200);
            continue;
        }
        if (hr == DXGI_ERROR_ACCESS_DENIED || hr == DXGI_ERROR_UNSUPPORTED || hr == E_ACCESSDENIED) {
            last_error_ = hr;
            release_duplication();
            active_ = false;
            Sleep(200);
            continue;
        }
        if (FAILED(hr)) {
            std::printf("[capture] AcquireNextFrame failed hr=0x%08X\n", (unsigned)hr);
            last_error_ = hr;
            if (res) res->Release();
            if (++consecutive_fail > 5) {   // 连续失败超 5 次：主动重建 duplication，绝不卡在旧帧
                std::printf("[capture] >5 consecutive failures, rebuilding duplication\n");
                release_duplication();
                consecutive_fail = 0;
                Sleep(200);
            } else {
                Sleep(100);
            }
            continue;
        }
        consecutive_fail = 0;

        // 元数据空帧（仅光标等更新，LastPresentTime==0）：跳过不拷贝
        if (fi.LastPresentTime.QuadPart == 0) {
            dup_->ReleaseFrame();
            continue;
        }

        ID3D11Texture2D* desktopTex = nullptr;
        res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&desktopTex);
        res->Release();
        if (desktopTex) {
            D3D11_TEXTURE2D_DESC d{};
            desktopTex->GetDesc(&d);
            if (!logged_frame_info_) {
                std::printf("[capture] desktop frame: %ux%u format=%d\n", d.Width, d.Height, (int)d.Format);
                logged_frame_info_ = true;
            }
            // 按实际格式/尺寸重建共享纹理（HDR 等避免 CopyResource 静默失败）
            if (ensure_shared_textures(d.Width, d.Height, d.Format)) {
                copy_to_shared(desktopTex);
                active_ = true;
            }
            desktopTex->Release();
        }
        dup_->ReleaseFrame();
    }
}

bool DxgiDesktopCapture::create_duplication() {
    // 枚举适配器，找到「有显示器输出」的那个（双显卡下默认适配器可能无输出）
    IDXGIFactory1* factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory);
    if (FAILED(hr)) {
        std::printf("[capture] CreateDXGIFactory1 failed hr=0x%08X\n", (unsigned)hr);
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
        std::printf("[capture] no adapter with a display output found\n");
        return false;
    }

    // 采集设备必须在「输出所属适配器」上创建（DuplicateOutput 要求同适配器）
    if (!devA_) {
        D3D_FEATURE_LEVEL fl{};
        hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                               nullptr, 0, D3D11_SDK_VERSION, &devA_, &fl, &ctxA_);
        if (FAILED(hr)) {
            std::printf("[capture] D3D11CreateDevice(adapter) failed hr=0x%08X\n", (unsigned)hr);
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
    output->QueryInterface(__uuidof(IDXGIOutput1), (void**)&output1);
    output->Release();
    if (!output1) {
        std::printf("[capture] QueryInterface(IDXGIOutput1) failed\n");
        adapter->Release();
        return false;
    }

    hr = output1->DuplicateOutput(devA_, &dup_);
    output1->Release();
    if (FAILED(hr)) {
        std::printf("[capture] DuplicateOutput failed hr=0x%08X (busy/session/exclusive?)\n", (unsigned)hr);
        last_error_ = hr;
        dup_ = nullptr;
        adapter->Release();
        return false;
    }

    adapter->Release();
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

    for (size_t s = 0; s < swap_.slots.size(); ++s) {
        auto& slot = swap_.slots[s];
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = format;   // 桌面帧实际格式（与 CopyResource 一致）
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

        HRESULT hr = devA_->CreateTexture2D(&td, nullptr, &slot.texA);
        if (FAILED(hr)) {
            std::printf("[capture] CreateTexture2D slot %zu failed hr=0x%08X\n", s, (unsigned)hr);
            return false;
        }
        hr = slot.texA->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&slot.mutexA);
        if (FAILED(hr)) {
            std::printf("[capture] QI mutexA slot %zu failed hr=0x%08X\n", s, (unsigned)hr);
            return false;
        }

        IDXGIResource* dxgiRes = nullptr;
        slot.texA->QueryInterface(__uuidof(IDXGIResource), (void**)&dxgiRes);
        HANDLE handle = nullptr;
        hr = dxgiRes->GetSharedHandle(&handle);
        dxgiRes->Release();
        if (FAILED(hr)) {
            std::printf("[capture] GetSharedHandle slot %zu failed hr=0x%08X\n", s, (unsigned)hr);
            return false;
        }

        // 设备 B 打开共享纹理（ID3D11Device 方法线程安全，可从采集线程调用）
        hr = consumer_dev_->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), (void**)&slot.texB);
        if (FAILED(hr)) {
            std::printf("[capture] OpenSharedResource slot %zu failed hr=0x%08X\n", s, (unsigned)hr);
            return false;
        }
        consumer_dev_->CreateShaderResourceView(slot.texB, nullptr, &slot.srvB);
        slot.texB->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&slot.mutexB);
    }
    width_ = w; height_ = h; format_ = format;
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

void DxgiDesktopCapture::copy_to_shared(ID3D11Texture2D* desktopTex) {
    SharedFrameSlot* slot = swap_.acquire_for_write();
    if (!slot || !slot->texA) return;   // 三槽在飞 / 未就绪，丢帧

    slot->mutexA->AcquireSync(SharedTextureSwapChain::kKey, INFINITE);   // 生产者可阻塞
    ctxA_->CopyResource(slot->texA, desktopTex);                          // GPU 零拷贝
    slot->mutexA->ReleaseSync(SharedTextureSwapChain::kKey);              // 写入完成
    swap_.end_write_and_publish(slot);
    if (!first_published_) {
        std::printf("[capture] first frame published\n");
        first_published_ = true;
    }
}

} // namespace z2z
