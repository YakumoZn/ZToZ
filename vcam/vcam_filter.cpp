// ============================================================================
// Z2z 虚拟摄像机 —— DirectShow 源 Filter 实现
// 零 ATL / 零 MFC / 零 streams.h：纯 Windows SDK COM，单 DLL 零外部运行库依赖。
// ============================================================================
#include "vcam_filter.h"

// CLSID_Z2zVirtualCam 唯一一次定义（头文件里为 extern 声明）
// {6B1D2C3A-4E5F-4A6B-8C7D-9E0F1A2B3C4D}
EXTERN_C const CLSID CLSID_Z2zVirtualCam =
    { 0x6b1d2c3a, 0x4e5f, 0x4a6b, { 0x8c, 0x7d, 0x9e, 0x0f, 0x1a, 0x2b, 0x3c, 0x4d } };

namespace {

// ---- 媒体类型工具（strmbase 的 FreeMediaType/CopyMediaType 自实现）----
void free_media_type(AM_MEDIA_TYPE* pmt) {
    if (!pmt) return;
    if (pmt->cbFormat && pmt->pbFormat) CoTaskMemFree(pmt->pbFormat);
    if (pmt->pUnk) pmt->pUnk->Release();
    CoTaskMemFree(pmt);
}

AM_MEDIA_TYPE* copy_media_type(const AM_MEDIA_TYPE* src) {
    if (!src) return nullptr;
    AM_MEDIA_TYPE* dst = (AM_MEDIA_TYPE*)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
    if (!dst) return nullptr;
    ZeroMemory(dst, sizeof(*dst));
    *dst = *src;
    dst->pbFormat = nullptr;
    dst->pUnk = nullptr;
    if (src->cbFormat && src->pbFormat) {
        dst->pbFormat = (BYTE*)CoTaskMemAlloc(src->cbFormat);
        if (dst->pbFormat) memcpy(dst->pbFormat, src->pbFormat, src->cbFormat);
    }
    if (src->pUnk) { src->pUnk->AddRef(); dst->pUnk = src->pUnk; }
    return dst;
}

uint32_t frame_bytes(uint32_t w, uint32_t h, uint32_t fmt) {
    switch (fmt) {
    case 0: return w * h * 3u / 2u; // NV12
    case 1: return w * h * 2u;      // YUY2
    default: return w * h * 4u;     // RGB32
    }
}

const GUID* subtype_of(uint32_t fmt) {
    switch (fmt) {
    case 0: return &MEDIASUBTYPE_NV12;
    case 1: return &MEDIASUBTYPE_YUY2;
    default: return &MEDIASUBTYPE_RGB32;
    }
}

// ---- 高精度时间（100ns 单位）----
LONGLONG now_100ns() {
    static LARGE_INTEGER freq = { 0 };
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    if (freq.QuadPart == 0) return 0;
    return c.QuadPart * 10000000LL / freq.QuadPart;
}

// ---- 内置待机 Logo 字体：5x7 位图（MSB=最左列），非对称 Z / 2 / z 便于 1 秒辨方向 ----
const uint8_t kGlyphZ[7] = {
    0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b11111
};
const uint8_t kGlyph2[7] = {
    0b11111, 0b00001, 0b00001, 0b11111, 0b10000, 0b10000, 0b11111
};
const uint8_t kGlyphz[7] = {
    0b00000, 0b00000, 0b11111, 0b00010, 0b00100, 0b01000, 0b11111
};

void draw_glyph(uint8_t* y, uint32_t w, uint32_t h, int x0, int y0, int scale, const uint8_t* glyph) {
    for (int gy = 0; gy < 7; ++gy) {
        for (int gx = 0; gx < 5; ++gx) {
            if (!(glyph[gy] & (1 << (4 - gx)))) continue;
            for (int sy = 0; sy < scale; ++sy) {
                for (int sx = 0; sx < scale; ++sx) {
                    const int px = x0 + gx * scale + sx;
                    const int py = y0 + gy * scale + sy;
                    if (px >= 0 && px < (int)w && py >= 0 && py < (int)h)
                        y[py * w + px] = 235; // 白
                }
            }
        }
    }
}

} // namespace

// ============================================================================
// Filter
// ============================================================================
CVcamFilter::CVcamFilter()
    : refs_(1), state_(State_Stopped), clock_(nullptr), pin_(nullptr) {
    ZeroMemory(&info_, sizeof(info_));
    InitializeCriticalSection(&lock_);
    pin_ = new CVcamOutputPin(this);
}

CVcamFilter::~CVcamFilter() {
    if (pin_) { pin_->Release(); pin_ = nullptr; }
    if (clock_) clock_->Release();
    DeleteCriticalSection(&lock_);
}

STDMETHODIMP CVcamFilter::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IPersist || riid == IID_IMediaFilter || riid == IID_IBaseFilter)
        *ppv = static_cast<IBaseFilter*>(this);
    else if (riid == IID_IAMFilterMiscFlags)
        *ppv = static_cast<IAMFilterMiscFlags*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) CVcamFilter::AddRef() { return InterlockedIncrement(&refs_); }

STDMETHODIMP_(ULONG) CVcamFilter::Release() {
    const ULONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP CVcamFilter::GetClassID(CLSID* pClassID) {
    if (!pClassID) return E_POINTER;
    *pClassID = CLSID_Z2zVirtualCam;
    return S_OK;
}

STDMETHODIMP CVcamFilter::Stop() {
    lock();
    if (state_ != State_Stopped) {
        pin_->Inactive();
        state_ = State_Stopped;
    }
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::Pause() {
    lock();
    if (state_ == State_Stopped) {
        pin_->Active();
        state_ = State_Paused;
    }
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::Run(REFERENCE_TIME) {
    lock();
    if (state_ != State_Running) {
        if (state_ == State_Stopped) pin_->Active();
        state_ = State_Running;
    }
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::GetState(DWORD, FILTER_STATE* pState) {
    if (!pState) return E_POINTER;
    *pState = state_;
    return (state_ == State_Paused) ? VFW_S_CANT_CUE : S_OK;
}

STDMETHODIMP CVcamFilter::SetSyncSource(IReferenceClock* pClock) {
    lock();
    if (clock_) clock_->Release();
    clock_ = pClock;
    if (clock_) clock_->AddRef();
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::GetSyncSource(IReferenceClock** ppClock) {
    if (!ppClock) return E_POINTER;
    lock();
    *ppClock = clock_;
    if (clock_) clock_->AddRef();
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::EnumPins(IEnumPins** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = new CVcamEnumPins(this, nullptr);
    return S_OK;
}

STDMETHODIMP CVcamFilter::FindPin(LPCWSTR Id, IPin** ppPin) {
    if (!ppPin) return E_POINTER;
    *ppPin = nullptr;
    if (!Id) return E_INVALIDARG;
    if (lstrcmpW(Id, L"Output") == 0) {
        *ppPin = static_cast<IPin*>(pin_);
        pin_->AddRef();
        return S_OK;
    }
    return VFW_E_NOT_FOUND;
}

STDMETHODIMP CVcamFilter::QueryFilterInfo(FILTER_INFO* pInfo) {
    if (!pInfo) return E_POINTER;
    lock();
    *pInfo = info_;
    if (info_.pGraph) info_.pGraph->AddRef();
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) {
    lock();
    info_.pGraph = pGraph; // 弱指针，不 AddRef/Release，防与 FilterGraph 循环引用泄漏
    if (pName) lstrcpynW(info_.achName, pName, MAX_FILTER_NAME);
    else info_.achName[0] = 0;
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamFilter::QueryVendorInfo(LPWSTR* pVendorInfo) {
    if (!pVendorInfo) return E_POINTER;
    const wchar_t vendor[] = L"Z2z";
    *pVendorInfo = (LPWSTR)CoTaskMemAlloc(sizeof(vendor));
    if (!*pVendorInfo) return E_OUTOFMEMORY;
    memcpy(*pVendorInfo, vendor, sizeof(vendor));
    return S_OK;
}

STDMETHODIMP_(ULONG) CVcamFilter::GetMiscFlags() {
    return AM_FILTER_MISC_FLAGS_IS_SOURCE;
}

// ============================================================================
// IEnumPins
// ============================================================================
CVcamEnumPins::CVcamEnumPins(CVcamFilter* filter, CVcamEnumPins* clone_of)
    : refs_(1), filter_(filter), pos_(0) {
    if (clone_of) pos_ = clone_of->pos_;
    filter_->AddRef();
}

CVcamEnumPins::~CVcamEnumPins() { filter_->Release(); }

STDMETHODIMP CVcamEnumPins::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IEnumPins) *ppv = static_cast<IEnumPins*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) CVcamEnumPins::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) CVcamEnumPins::Release() {
    const ULONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP CVcamEnumPins::Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched) {
    if (pcFetched) *pcFetched = 0;
    if (!ppPins) return E_POINTER;
    if (pos_ >= 1) return S_FALSE; // 仅一个输出 Pin
    if (cPins < 1) return S_FALSE;
    ppPins[0] = static_cast<IPin*>(filter_->output_pin());
    ppPins[0]->AddRef();
    pos_ = 1;
    if (pcFetched) *pcFetched = 1;
    return S_OK;
}
STDMETHODIMP CVcamEnumPins::Skip(ULONG cPins) {
    if (pos_ + cPins > 1) pos_ = 1;
    else pos_ += cPins;
    return S_OK;
}
STDMETHODIMP CVcamEnumPins::Reset() { pos_ = 0; return S_OK; }
STDMETHODIMP CVcamEnumPins::Clone(IEnumPins** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = new CVcamEnumPins(filter_, this);
    return S_OK;
}

// ============================================================================
// IEnumMediaTypes
// ============================================================================
CVcamEnumMediaTypes::CVcamEnumMediaTypes(CVcamOutputPin* pin, CVcamEnumMediaTypes* clone_of)
    : refs_(1), pin_(pin), pos_(0) {
    if (clone_of) pos_ = clone_of->pos_;
    pin_->AddRef();
}

CVcamEnumMediaTypes::~CVcamEnumMediaTypes() { pin_->Release(); }

STDMETHODIMP CVcamEnumMediaTypes::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes) *ppv = static_cast<IEnumMediaTypes*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) CVcamEnumMediaTypes::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) CVcamEnumMediaTypes::Release() {
    const ULONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP CVcamEnumMediaTypes::Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes, ULONG* pcFetched) {
    if (pcFetched) *pcFetched = 0;
    if (!ppMediaTypes) return E_POINTER;
    ULONG fetched = 0;
    while (fetched < cMediaTypes) {
        AM_MEDIA_TYPE* pmt = nullptr;
        if (FAILED(pin_->caps_media_type((int)pos_, &pmt))) break;
        ppMediaTypes[fetched] = pmt;
        ++fetched;
        ++pos_;
    }
    if (pcFetched) *pcFetched = fetched;
    return (fetched == cMediaTypes) ? S_OK : S_FALSE;
}
STDMETHODIMP CVcamEnumMediaTypes::Skip(ULONG cMediaTypes) { pos_ += cMediaTypes; return S_OK; }
STDMETHODIMP CVcamEnumMediaTypes::Reset() { pos_ = 0; return S_OK; }
STDMETHODIMP CVcamEnumMediaTypes::Clone(IEnumMediaTypes** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = new CVcamEnumMediaTypes(pin_, this);
    return S_OK;
}

// ============================================================================
// Output Pin
// ============================================================================
CVcamOutputPin::CVcamOutputPin(CVcamFilter* filter)
    : refs_(1), filter_(filter), peer_(nullptr), mem_input_(nullptr), allocator_(nullptr),
      mt_(nullptr), frame_interval_(333333), out_w_(1280), out_h_(720), out_fmt_(0),
      out_top_down_(true), mapping_(nullptr), header_(nullptr),
      thread_(nullptr), running_(false), stop_event_(nullptr), stream_time_(0) {
    InitializeCriticalSection(&lock_);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); // 手动重置
    nv12_native_.resize(z2z_vcam::kNv12MaxBytes);
    build_caps();
}

CVcamOutputPin::~CVcamOutputPin() {
    Inactive();
    if (mt_) { free_media_type(mt_); mt_ = nullptr; }
    if (peer_) peer_->Release();
    if (mem_input_) mem_input_->Release();
    if (allocator_) allocator_->Release();
    if (mapping_) { CloseHandle(mapping_); mapping_ = nullptr; }
    if (stop_event_) CloseHandle(stop_event_);
    DeleteCriticalSection(&lock_);
}

STDMETHODIMP CVcamOutputPin::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IPin)
        *ppv = static_cast<IPin*>(this);
    else if (riid == IID_IAMStreamConfig)
        *ppv = static_cast<IAMStreamConfig*>(this);
    else if (riid == IID_IQualityControl)
        *ppv = static_cast<IQualityControl*>(this);
    else if (riid == IID_IKsPropertySet)
        *ppv = static_cast<IKsPropertySet*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) CVcamOutputPin::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) CVcamOutputPin::Release() {
    const ULONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
}

// ---- IPin ----
STDMETHODIMP CVcamOutputPin::Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) {
    if (!pReceivePin) return E_POINTER;
    lock();
    if (peer_) { unlock(); return VFW_E_ALREADY_CONNECTED; }

    AM_MEDIA_TYPE* chosen = nullptr;

    // 1) 完整 pmt：FORMAT_VideoInfo + 完整格式块，先验 QueryAccept 再握手
    if (pmt && pmt->formattype == FORMAT_VideoInfo && pmt->pbFormat &&
        pmt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
        if (QueryAccept(pmt) == S_OK) {
            chosen = copy_media_type(pmt);
            if (pReceivePin->ReceiveConnection(static_cast<IPin*>(this), pmt) != S_OK) {
                free_media_type(chosen);
                chosen = nullptr;
            }
        }
    }

    // 2) 空/部分 pmt：先试 SetFormat 设好的 mt_（若与 pmt 兼容）
    if (!chosen && mt_ && QueryAccept(mt_) == S_OK &&
        (!pmt || pmt->subtype == GUID_NULL || pmt->subtype == mt_->subtype)) {
        AM_MEDIA_TYPE* cand = copy_media_type(mt_);
        if (pReceivePin->ReceiveConnection(static_cast<IPin*>(this), cand) == S_OK)
            chosen = cand;
        else
            free_media_type(cand);
    }

    // 3) 遍历能力表逐一尝试，直到下游返回 S_OK
    if (!chosen) {
        for (int i = 0; i < caps_count(); ++i) {
            AM_MEDIA_TYPE* cand = nullptr;
            if (FAILED(caps_media_type(i, &cand))) continue;
            if (pReceivePin->ReceiveConnection(static_cast<IPin*>(this), cand) == S_OK) {
                chosen = cand;
                break;
            }
            free_media_type(cand);
        }
    }

    if (!chosen) { unlock(); return VFW_E_NO_ACCEPTABLE_TYPES; }

    // 保存协商结果
    if (mt_) free_media_type(mt_);
    mt_ = chosen;
    parse_negotiated(mt_, &out_w_, &out_h_, &out_fmt_, &frame_interval_, &out_top_down_);
    nv12_scaled_.resize(out_w_ * out_h_ * 3u / 2u);

    peer_ = pReceivePin;
    peer_->AddRef();
    peer_->QueryInterface(IID_IMemInputPin, (void**)&mem_input_);

    // 分配器协商（DecideAllocator 标准流程）
    HRESULT hr = S_OK;
    if (mem_input_) {
        // 先取下游分配器；失败/为空则自建 CLSID_MemoryAllocator
        if (FAILED(mem_input_->GetAllocator(&allocator_)) || !allocator_) {
            if (allocator_) { allocator_->Release(); allocator_ = nullptr; }
            hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IMemAllocator, (void**)&allocator_);
        }
        if (SUCCEEDED(hr) && allocator_) {
            ALLOCATOR_PROPERTIES req = { 0 }, props, actual;
            mem_input_->GetAllocatorRequirements(&req); // 失败则 req 全 0，走默认
            const LONG need = (LONG)frame_bytes(out_w_, out_h_, out_fmt_);
            props.cBuffers = (req.cBuffers > 3) ? req.cBuffers : 3;
            props.cbBuffer = (req.cbBuffer > need) ? req.cbBuffer : need;
            props.cbAlign  = (req.cbAlign  > 1) ? req.cbAlign  : 1;
            props.cbPrefix = req.cbPrefix;
            hr = allocator_->SetProperties(&props, &actual);
            if (SUCCEEDED(hr))
                hr = mem_input_->NotifyAllocator(allocator_, FALSE);
        }
    } else {
        hr = E_FAIL;
    }

    if (FAILED(hr)) {
        // 回滚，绝不残留脏状态
        pReceivePin->Disconnect();
        if (allocator_) { allocator_->Release(); allocator_ = nullptr; }
        if (mem_input_) { mem_input_->Release(); mem_input_ = nullptr; }
        if (peer_) { peer_->Release(); peer_ = nullptr; }
        unlock();
        return hr;
    }

    stream_time_ = 0;
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::ReceiveConnection(IPin*, const AM_MEDIA_TYPE*) {
    return E_UNEXPECTED; // 输出 Pin 不接受 ReceiveConnection
}

STDMETHODIMP CVcamOutputPin::Disconnect() {
    lock();
    Inactive(); // 先停推帧线程 + Decommit 分配器
    if (peer_) { peer_->Release(); peer_ = nullptr; }
    if (mem_input_) { mem_input_->Release(); mem_input_ = nullptr; }
    if (allocator_) { allocator_->Release(); allocator_ = nullptr; }
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::ConnectedTo(IPin** pPin) {
    if (!pPin) return E_POINTER;
    *pPin = peer_;
    if (peer_) peer_->AddRef();
    return peer_ ? S_OK : VFW_E_NOT_CONNECTED;
}

STDMETHODIMP CVcamOutputPin::ConnectionMediaType(AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_POINTER;
    if (!peer_ || !mt_) return VFW_E_NOT_CONNECTED;
    ZeroMemory(pmt, sizeof(*pmt));
    *pmt = *mt_;
    pmt->pbFormat = (BYTE*)CoTaskMemAlloc(mt_->cbFormat);
    if (mt_->cbFormat && pmt->pbFormat) memcpy(pmt->pbFormat, mt_->pbFormat, mt_->cbFormat);
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::QueryPinInfo(PIN_INFO* pInfo) {
    if (!pInfo) return E_POINTER;
    pInfo->pFilter = filter_;
    filter_->AddRef();
    pInfo->dir = PINDIR_OUTPUT;
    lstrcpynW(pInfo->achName, L"Capture", MAX_FILTER_NAME);
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::QueryDirection(PIN_DIRECTION* pPinDir) {
    if (!pPinDir) return E_POINTER;
    *pPinDir = PINDIR_OUTPUT;
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::QueryId(LPWSTR* Id) {
    if (!Id) return E_POINTER;
    const wchar_t id[] = L"Output";
    *Id = (LPWSTR)CoTaskMemAlloc(sizeof(id));
    if (!*Id) return E_OUTOFMEMORY;
    memcpy(*Id, id, sizeof(id));
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::QueryAccept(const AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_INVALIDARG;
    if (pmt->majortype != MEDIATYPE_Video) return S_FALSE;
    if (pmt->subtype != MEDIASUBTYPE_NV12 &&
        pmt->subtype != MEDIASUBTYPE_YUY2 &&
        pmt->subtype != MEDIASUBTYPE_RGB32) return S_FALSE;
    if (pmt->formattype != FORMAT_VideoInfo) return S_FALSE;
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::EnumMediaTypes(IEnumMediaTypes** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = new CVcamEnumMediaTypes(this, nullptr);
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::QueryInternalConnections(IPin**, ULONG* nPin) {
    if (nPin) *nPin = 0;
    return E_NOTIMPL;
}

STDMETHODIMP CVcamOutputPin::EndOfStream() { return S_OK; }
STDMETHODIMP CVcamOutputPin::BeginFlush() { return S_OK; }
STDMETHODIMP CVcamOutputPin::EndFlush() { return S_OK; }
STDMETHODIMP CVcamOutputPin::NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) { return S_OK; }

// ---- IAMStreamConfig ----
STDMETHODIMP CVcamOutputPin::SetFormat(AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_POINTER;
    if (FAILED(QueryAccept(pmt))) return E_INVALIDARG;
    lock();
    if (mt_) free_media_type(mt_);
    mt_ = copy_media_type(pmt);
    if (mt_) {
        parse_negotiated(mt_, &out_w_, &out_h_, &out_fmt_, &frame_interval_, &out_top_down_);
        nv12_scaled_.resize(out_w_ * out_h_ * 3u / 2u);
    }
    unlock();
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::GetFormat(AM_MEDIA_TYPE** ppmt) {
    if (!ppmt) return E_POINTER;
    lock();
    if (!mt_) caps_media_type(0, &mt_);
    *ppmt = copy_media_type(mt_);
    unlock();
    return *ppmt ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CVcamOutputPin::GetNumberOfCapabilities(int* piCount, int* piSize) {
    if (!piCount || !piSize) return E_POINTER;
    *piCount = caps_count();
    *piSize = sizeof(VIDEO_STREAM_CONFIG_CAPS);
    return S_OK;
}

STDMETHODIMP CVcamOutputPin::GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC) {
    if (!ppmt) return E_POINTER;
    if (iIndex < 0 || iIndex >= caps_count()) return E_INVALIDARG;
    caps_media_type(iIndex, ppmt);
    if (pSCC) caps_stream_caps(iIndex, pSCC);
    return S_OK;
}

// ---- IQualityControl ----
STDMETHODIMP CVcamOutputPin::Notify(IBaseFilter*, Quality) { return S_OK; }
STDMETHODIMP CVcamOutputPin::SetSink(IQualityControl*) { return S_OK; }

// ---- IKsPropertySet ----
STDMETHODIMP CVcamOutputPin::Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) { return E_NOTIMPL; }

STDMETHODIMP CVcamOutputPin::Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID, DWORD,
                                 LPVOID pPropData, DWORD cbPropData, DWORD* pcbReturned) {
    // Chrome / Edge / Discord / 微信 识别摄像头关键：响应 PIN_CATEGORY_CAPTURE
    if (guidPropSet == AMPROPSETID_Pin && dwPropID == AMPROPERTY_PIN_CATEGORY) {
        if (pPropData && cbPropData >= sizeof(GUID)) {
            *(GUID*)pPropData = PIN_CATEGORY_CAPTURE;
        }
        if (pcbReturned) *pcbReturned = sizeof(GUID);
        return S_OK;
    }
    return E_PROP_SET_UNSUPPORTED;
}

STDMETHODIMP CVcamOutputPin::QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD* pTypeSupport) {
    if (!pTypeSupport) return E_POINTER;
    if (guidPropSet == AMPROPSETID_Pin && dwPropID == AMPROPERTY_PIN_CATEGORY) {
        *pTypeSupport = KSPROPERTY_SUPPORT_GET;
        return S_OK;
    }
    return E_PROP_SET_UNSUPPORTED;
}

// ============================================================================
// 能力表与媒体类型
// ============================================================================
void CVcamOutputPin::build_caps() {
    caps_.clear();
    struct ResEntry { uint32_t w, h, fps; };
    std::vector<ResEntry> res;
    // index0 候选：画布原生分辨率 + 帧率（若主程序在线）
    if (ensure_shared_memory() && z2z_vcam::vcam_is_streaming(header_)) {
        uint32_t w = header_->width, h = header_->height;
        uint32_t iv = header_->interval_100ns;
        uint32_t fps = (iv > 0) ? (uint32_t)(10000000LL / iv) : 30;
        if (w && h && w <= z2z_vcam::kMaxWidth && h <= z2z_vcam::kMaxHeight)
            res.push_back({ w, h, fps ? fps : 30 });
    }
    res.push_back({ 1920, 1080, 30 });
    res.push_back({ 1920, 1080, 60 });
    res.push_back({ 1280, 720, 30 });
    res.push_back({ 1280, 720, 60 });
    res.push_back({ 640, 480, 30 });

    for (const ResEntry& r : res)
        for (uint32_t f = 0; f < 3; ++f)
            caps_.push_back({ r.w, r.h, r.fps, f });
}

int CVcamOutputPin::caps_count() const { return (int)caps_.size(); }

HRESULT CVcamOutputPin::caps_media_type(int index, AM_MEDIA_TYPE** out) const {
    if (index < 0 || index >= (int)caps_.size()) return E_INVALIDARG;
    const ResCaps& c = caps_[index];

    AM_MEDIA_TYPE* pmt = (AM_MEDIA_TYPE*)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
    if (!pmt) return E_OUTOFMEMORY;
    ZeroMemory(pmt, sizeof(*pmt));
    pmt->majortype = MEDIATYPE_Video;
    pmt->subtype = *subtype_of(c.fmt);
    pmt->bFixedSizeSamples = TRUE;
    pmt->bTemporalCompression = FALSE;
    pmt->lSampleSize = (LONG)frame_bytes(c.w, c.h, c.fmt);
    pmt->formattype = FORMAT_VideoInfo;
    pmt->cbFormat = sizeof(VIDEOINFOHEADER);
    pmt->pbFormat = (BYTE*)CoTaskMemAlloc(sizeof(VIDEOINFOHEADER));
    if (!pmt->pbFormat) { CoTaskMemFree(pmt); return E_OUTOFMEMORY; }
    ZeroMemory(pmt->pbFormat, sizeof(VIDEOINFOHEADER));

    VIDEOINFOHEADER* vih = (VIDEOINFOHEADER*)pmt->pbFormat;
    vih->rcSource = RECT{ 0, 0, (LONG)c.w, (LONG)c.h };
    vih->rcTarget = RECT{ 0, 0, (LONG)c.w, (LONG)c.h };
    vih->dwBitRate = c.w * c.h * 8 * c.fps * (c.fmt == 2 ? 4 : 2);
    vih->AvgTimePerFrame = (10000000LL + c.fps / 2) / c.fps; // 60fps=166667

    BITMAPINFOHEADER& b = vih->bmiHeader;
    b.biSize = sizeof(BITMAPINFOHEADER);
    b.biWidth = (LONG)c.w;
    b.biHeight = (LONG)c.h; // RGB32 默认 Bottom-Up；SetFormat 时以协商符号为准
    b.biPlanes = 1;
    b.biBitCount = (WORD)(c.fmt == 0 ? 12 : c.fmt == 1 ? 16 : 32);
    b.biCompression = c.fmt == 0 ? MAKEFOURCC('N', 'V', '1', '2')
                    : c.fmt == 1 ? MAKEFOURCC('Y', 'U', 'Y', '2') : BI_RGB;
    b.biSizeImage = frame_bytes(c.w, c.h, c.fmt);
    *out = pmt;
    return S_OK;
}

void CVcamOutputPin::caps_stream_caps(int index, BYTE* scc) const {
    const ResCaps& c = caps_[index];
    VIDEO_STREAM_CONFIG_CAPS v;
    ZeroMemory(&v, sizeof(v));
    v.guid = FORMAT_VideoInfo;
    v.VideoStandard = (ULONG)AnalogVideo_None;
    v.InputSize = SIZE{ (LONG)c.w, (LONG)c.h };
    v.MinCroppingSize = SIZE{ (LONG)c.w, (LONG)c.h };
    v.MaxCroppingSize = SIZE{ (LONG)c.w, (LONG)c.h };
    v.CropGranularityX = 1; v.CropGranularityY = 1;
    v.CropAlignX = 1; v.CropAlignY = 1;
    v.MinOutputSize = SIZE{ (LONG)c.w, (LONG)c.h };
    v.MaxOutputSize = SIZE{ (LONG)c.w, (LONG)c.h };
    v.OutputGranularityX = 1; v.OutputGranularityY = 1;
    v.StretchTapsX = 0; v.StretchTapsY = 0;
    v.ShrinkTapsX = 0; v.ShrinkTapsY = 0;
    v.MinFrameInterval = 166666;  // 支持最高 60 FPS
    v.MaxFrameInterval = 1000000; // 最低 10 FPS
    uint64_t min_bps = (uint64_t)c.w * c.h * 8 * c.fps;
    uint64_t max_bps = min_bps * (c.fmt == 2 ? 4 : 2);
    if (min_bps > 0x7FFFFFFF) min_bps = 0x7FFFFFFF;
    if (max_bps > 0x7FFFFFFF) max_bps = 0x7FFFFFFF;
    v.MinBitsPerSecond = (LONG)min_bps;
    v.MaxBitsPerSecond = (LONG)max_bps;
    memcpy(scc, &v, sizeof(v));
}

void CVcamOutputPin::parse_negotiated(const AM_MEDIA_TYPE* pmt, uint32_t* w, uint32_t* h,
                                      uint32_t* fmt, REFERENCE_TIME* avg, bool* top_down) {
    *w = 1280; *h = 720; *fmt = 0; *avg = 333333; *top_down = true;
    if (!pmt || pmt->formattype != FORMAT_VideoInfo || !pmt->pbFormat || pmt->cbFormat < sizeof(VIDEOINFOHEADER))
        return;
    const VIDEOINFOHEADER* vih = (const VIDEOINFOHEADER*)pmt->pbFormat;
    const BITMAPINFOHEADER& b = vih->bmiHeader;
    *w = b.biWidth > 0 ? (uint32_t)b.biWidth : 1280;
    *h = b.biHeight > 0 ? (uint32_t)b.biHeight : (uint32_t)(-b.biHeight);
    if (*h == 0) *h = 720;
    if (pmt->subtype == MEDIASUBTYPE_YUY2) *fmt = 1;
    else if (pmt->subtype == MEDIASUBTYPE_RGB32) *fmt = 2;
    else *fmt = 0;
    *avg = vih->AvgTimePerFrame > 0 ? vih->AvgTimePerFrame : 333333;
    // RGB32 方向铁律：biHeight>0 = Bottom-Up（底行在前），<0 = Top-Down
    *top_down = (b.biHeight < 0);
}

// ============================================================================
// 共享内存（打开一次，绝不重建）
// ============================================================================
bool CVcamOutputPin::ensure_shared_memory() {
    if (header_) return true;
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, z2z_vcam::kSharedMemName);
    if (!m) return false;
    void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, z2z_vcam::kTotalBytes);
    if (!p) { CloseHandle(m); return false; }
    mapping_ = m;
    header_ = (z2z_vcam::VcamHeader*)p;
    return true;
}

// ============================================================================
// 帧生产（缩放 + 色彩转换 + 待机）
// ============================================================================
bool CVcamOutputPin::produce_frame(uint8_t* out, uint32_t w, uint32_t h, uint32_t fmt, bool top_down) {
    if (nv12_scaled_.size() < (size_t)(w * h * 3u / 2u))
        nv12_scaled_.resize(w * h * 3u / 2u);
    bool have_src = false;
    if (ensure_shared_memory() && z2z_vcam::vcam_is_streaming(header_)) {
        uint32_t sw = 0, sh = 0;
        if (z2z_vcam::vcam_read_latest(header_, nv12_native_.data(), &sw, &sh)) {
            nv12_scale_letterbox(nv12_native_.data(), sw, sh, nv12_scaled_.data(), w, h);
            have_src = true;
        }
    }
    if (!have_src) make_standby_nv12(w, h);

    const uint8_t* src = nv12_scaled_.data();
    if (fmt == 0) {
        memcpy(out, src, w * h * 3u / 2u);
    } else if (fmt == 1) {
        nv12_to_yuy2(src, w, h, out);
    } else {
        nv12_to_rgb32(src, w, h, out, top_down);
    }
    return true;
}

void CVcamOutputPin::make_standby_nv12(uint32_t w, uint32_t h) {
    uint8_t* y = nv12_scaled_.data();
    uint8_t* uv = y + w * h;
    // 深灰底：Y=32（限幅深灰），U=V=128（中性色度）
    memset(y, 32, w * h);
    memset(uv, 128, w * h / 2);

    // 居中 "Z2z" 非对称 Logo
    const int scale = (int)((w < h ? w : h) / 96);
    if (scale < 2) return;
    const int gw = 5 * scale, gh = 7 * scale, gap = 1 * scale;
    const int total = gw * 3 + gap * 2;
    const int x0 = ((int)w - total) / 2;
    const int y0 = ((int)h - gh) / 2;
    draw_glyph(y, w, h, x0, y0, scale, kGlyphZ);
    draw_glyph(y, w, h, x0 + (gw + gap) * 1, y0, scale, kGlyph2);
    draw_glyph(y, w, h, x0 + (gw + gap) * 2, y0, scale, kGlyphz);
}

// NV12 等比缩放 + 黑边（双线性亮度 + 最近邻色度）
void CVcamOutputPin::nv12_scale_letterbox(const uint8_t* src, uint32_t sw, uint32_t sh,
                                          uint8_t* dst, uint32_t dw, uint32_t dh) {
    uint8_t* yd = dst;
    uint8_t* uvd = dst + dw * dh;
    memset(yd, 16, dw * dh);          // 黑边 Y=16
    memset(uvd, 128, dw * dh / 2);    // 黑边 UV=128
    if (!sw || !sh) return;

    const double scale = ((double)dw / sw < (double)dh / sh) ? ((double)dw / sw) : ((double)dh / sh);
    const uint32_t aw = (uint32_t)(sw * scale + 0.5);
    const uint32_t ah = (uint32_t)(sh * scale + 0.5);
    const uint32_t ox = (dw - aw) / 2;
    const uint32_t oy = (dh - ah) / 2;

    const uint8_t* ys = src;
    const uint8_t* uvs = src + sw * sh;

    for (uint32_t dy = 0; dy < ah; ++dy) {
        const double sy = (dy + 0.5) * ((double)sh / ah) - 0.5;
        int y0 = (int)sy; if (y0 < 0) y0 = 0;
        int y1 = y0 + 1; if (y1 >= (int)sh) y1 = (int)sh - 1;
        double fy = sy - y0; if (fy < 0) fy = 0; if (fy > 1) fy = 1;
        uint8_t* row = yd + (dy + oy) * dw + ox;
        const uint8_t* r0 = ys + y0 * sw;
        const uint8_t* r1 = ys + y1 * sw;
        for (uint32_t dx = 0; dx < aw; ++dx) {
            const double sx = (dx + 0.5) * ((double)sw / aw) - 0.5;
            int x0 = (int)sx; if (x0 < 0) x0 = 0;
            int x1 = x0 + 1; if (x1 >= (int)sw) x1 = (int)sw - 1;
            double fx = sx - x0; if (fx < 0) fx = 0; if (fx > 1) fx = 1;
            const double v = r0[x0] * (1 - fx) * (1 - fy) + r0[x1] * fx * (1 - fy)
                           + r1[x0] * (1 - fx) * fy + r1[x1] * fx * fy;
            row[dx] = (uint8_t)(v + 0.5);
        }
    }

    // 色度：最近邻（半分辨率坐标）
    const uint32_t caw = aw / 2, cah = ah / 2;
    const uint32_t cox = ox / 2, coy = oy / 2;
    const uint32_t scw = sw / 2, sch = sh / 2;
    for (uint32_t cy = 0; cy < cah; ++cy) {
        const uint32_t syy = (uint32_t)((cy + 0.5) * ((double)sch / cah));
        if (syy >= sch) continue;
        const uint8_t* sr = uvs + syy * (scw * 2);
        uint8_t* dr = uvd + (cy + coy) * (dw);
        for (uint32_t cx = 0; cx < caw; ++cx) {
            const uint32_t sxx = (uint32_t)((cx + 0.5) * ((double)scw / caw));
            if (sxx >= scw) continue;
            dr[(cx + cox) * 2 + 0] = sr[sxx * 2 + 0];
            dr[(cx + cox) * 2 + 1] = sr[sxx * 2 + 1];
        }
    }
}

// NV12 -> YUY2
void CVcamOutputPin::nv12_to_yuy2(const uint8_t* nv12, uint32_t w, uint32_t h, uint8_t* yuy2) {
    const uint8_t* yp = nv12;
    const uint8_t* uvp = nv12 + w * h;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* yrow = yp + y * w;
        const uint8_t* uvrow = uvp + (y / 2) * w;
        uint8_t* out = yuy2 + y * w * 2;
        for (uint32_t x = 0; x < w; x += 2) {
            const uint8_t u = uvrow[x];
            const uint8_t v = uvrow[x + 1];
            out[x * 2 + 0] = yrow[x];
            out[x * 2 + 1] = u;
            out[x * 2 + 2] = yrow[x + 1];
            out[x * 2 + 3] = v;
        }
    }
}

// NV12 -> RGB32（BT.709 限幅 [0,255]），严格按 biHeight 符号写行序
void CVcamOutputPin::nv12_to_rgb32(const uint8_t* nv12, uint32_t w, uint32_t h, uint8_t* rgb, bool top_down) {
    const uint8_t* yp = nv12;
    const uint8_t* uvp = nv12 + w * h;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* yrow = yp + y * w;
        const uint8_t* uvrow = uvp + (y / 2) * w;
        // RGB32：biHeight>0 时首行在内存 = 底部行，故目标行序倒置
        uint8_t* orow = top_down ? (rgb + y * w * 4) : (rgb + (h - 1 - y) * w * 4);
        for (uint32_t x = 0; x < w; ++x) {
            const int yy = (int)yrow[x] - 16;
            const int cb = (int)uvrow[x & ~1u] - 128;
            const int cr = (int)uvrow[(x & ~1u) + 1] - 128;
            int r = (4768 * yy + 7343 * cr + 2048) >> 12;
            int g = (4768 * yy - 873 * cb - 2182 * cr + 2048) >> 12;
            int b = (4768 * yy + 8652 * cb + 2048) >> 12;
            if (r < 0) r = 0; if (r > 255) r = 255;
            if (g < 0) g = 0; if (g > 255) g = 255;
            if (b < 0) b = 0; if (b > 255) b = 255;
            orow[x * 4 + 0] = (uint8_t)b; // 小端：byte0 = B
            orow[x * 4 + 1] = (uint8_t)g;
            orow[x * 4 + 2] = (uint8_t)r;
            orow[x * 4 + 3] = 0;
        }
    }
}

// ============================================================================
// 推帧线程
// ============================================================================
HRESULT CVcamOutputPin::Active() {
    lock();
    if (!running_) {
        running_ = true;
        stream_time_ = 0;
        ResetEvent(stop_event_);
        if (allocator_) allocator_->Commit();
        thread_ = CreateThread(nullptr, 0, push_thread_proc, this, 0, nullptr);
    }
    unlock();
    return S_OK;
}

HRESULT CVcamOutputPin::Inactive() {
    running_ = false;
    if (stop_event_) SetEvent(stop_event_);
    if (allocator_) allocator_->Decommit(); // 唤醒阻塞在 GetBuffer 的线程，防卡死
    if (thread_) {
        WaitForSingleObject(thread_, 5000);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    return S_OK;
}

DWORD WINAPI CVcamOutputPin::push_thread_proc(LPVOID p) {
    ((CVcamOutputPin*)p)->push_loop();
    return 0;
}

void CVcamOutputPin::push_loop() {
    timeBeginPeriod(1);
    LONGLONG next = now_100ns();
    while (running_) {
        // 送一帧
        if (mem_input_ && allocator_) {
            IMediaSample* sample = nullptr;
            if (SUCCEEDED(allocator_->GetBuffer(&sample, nullptr, nullptr, 0)) && sample) {
                BYTE* buf = nullptr;
                const LONG need = (LONG)frame_bytes(out_w_, out_h_, out_fmt_);
                if (SUCCEEDED(sample->GetPointer(&buf)) && buf && sample->GetSize() >= need) {
                    produce_frame(buf, out_w_, out_h_, out_fmt_, out_top_down_);
                    sample->SetActualDataLength(need);
                    REFERENCE_TIME st = stream_time_;
                    REFERENCE_TIME en = st + frame_interval_;
                    sample->SetTime(&st, &en);
                    sample->SetSyncPoint(TRUE);
                    sample->SetPreroll(FALSE);
                    sample->SetDiscontinuity(FALSE);
                    mem_input_->Receive(sample);
                }
                sample->Release();
            }
        }
        stream_time_ += frame_interval_;

        // 按帧间隔节拍等待（可被 stop_event_ 立即唤醒，保证 Stop 不死锁）
        next += frame_interval_;
        LONGLONG wait = next - now_100ns();
        if (wait < -frame_interval_ * 2) { // 严重落后：重置节拍，避免爆发追帧
            next = now_100ns();
            wait = 0;
        }
        if (wait > 0) {
            DWORD ms = (DWORD)(wait / 10000);
            if (WaitForSingleObject(stop_event_, ms ? ms : 0) == WAIT_OBJECT_0) break;
        }
    }
    timeEndPeriod(1);
}
