#pragma once
// ============================================================================
// Z2z 虚拟摄像机 —— DirectShow 源 Filter（零 ATL / 零 MFC / 零 streams.h）
// 仅标准 SDK 头：<dshow.h> <ks.h> <ksmedia.h> <uuids.h> <olectl.h> <mmsystem.h>
// ============================================================================
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <objbase.h>
#include <dshow.h>
#include <ks.h>
#include <ksmedia.h>
#include <uuids.h>
#include <olectl.h>
#include <mmsystem.h>
#include <vector>
#include <memory>

#include "../src/vcam_ipc.h"

// ---- 全新唯一设备 CLSID（绝不复用 OBS GUID），友好名 "Z2z Virtual Camera" ----
// {6B1D2C3A-4E5F-4A6B-8C7D-9E0F1A2B3C4D}
DEFINE_GUID(CLSID_Z2zVirtualCam,
    0x6b1d2c3a, 0x4e5f, 0x4a6b, 0x8c, 0x7d, 0x9e, 0x0f, 0x1a, 0x2b, 0x3c, 0x4d);

class CVcamFilter;
class CVcamOutputPin;

// ============================================================================
// 前向声明枚举器
// ============================================================================
class CVcamEnumPins : public IEnumPins {
public:
    CVcamEnumPins(CVcamFilter* filter, CVcamEnumPins* clone_of);
    ~CVcamEnumPins();
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();
    STDMETHODIMP Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched);
    STDMETHODIMP Skip(ULONG cPins);
    STDMETHODIMP Reset();
    STDMETHODIMP Clone(IEnumPins** ppEnum);

private:
    volatile LONG refs_;
    CVcamFilter* filter_;
    ULONG pos_;
};

class CVcamEnumMediaTypes : public IEnumMediaTypes {
public:
    CVcamEnumMediaTypes(CVcamOutputPin* pin, CVcamEnumMediaTypes* clone_of);
    ~CVcamEnumMediaTypes();
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();
    STDMETHODIMP Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes, ULONG* pcFetched);
    STDMETHODIMP Skip(ULONG cMediaTypes);
    STDMETHODIMP Reset();
    STDMETHODIMP Clone(IEnumMediaTypes** ppEnum);

private:
    volatile LONG refs_;
    CVcamOutputPin* pin_;
    ULONG pos_;
};

// ============================================================================
// Output Pin
// ============================================================================
class CVcamOutputPin : public IPin, public IAMStreamConfig, public IQualityControl, public IKsPropertySet {
public:
    CVcamOutputPin(CVcamFilter* filter);
    ~CVcamOutputPin();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();

    // IPin
    STDMETHODIMP Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt);
    STDMETHODIMP ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt);
    STDMETHODIMP Disconnect();
    STDMETHODIMP ConnectedTo(IPin** pPin);
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* pmt);
    STDMETHODIMP QueryPinInfo(PIN_INFO* pInfo);
    STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir);
    STDMETHODIMP QueryId(LPWSTR* Id);
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* pmt);
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** ppEnum);
    STDMETHODIMP QueryInternalConnections(IPin** apPin, ULONG* nPin);
    STDMETHODIMP EndOfStream();
    STDMETHODIMP BeginFlush();
    STDMETHODIMP EndFlush();
    STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate);

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt);
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** ppmt);
    STDMETHODIMP GetNumberOfCapabilities(int* piCount, int* piSize);
    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC);

    // IQualityControl
    STDMETHODIMP Notify(IBaseFilter* pSelf, Quality q);
    STDMETHODIMP SetSink(IQualityControl* piqc);

    // IKsPropertySet
    STDMETHODIMP Set(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData,
                     DWORD cbInstanceData, LPVOID pPropData, DWORD cbPropData);
    STDMETHODIMP Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData,
                     DWORD cbInstanceData, LPVOID pPropData, DWORD cbPropData, DWORD* pcbReturned);
    STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD* pTypeSupport);

    // 内部
    HRESULT Active();   // Run 时启动推帧线程
    HRESULT Inactive(); // Stop 时停止推帧线程
    bool IsConnected() const { return peer_ != nullptr; }
    void lock()   { EnterCriticalSection(&lock_); }
    void unlock() { LeaveCriticalSection(&lock_); }

private:
    // 媒体类型能力
    struct ResCaps { uint32_t w, h, fps, fmt; };
    void build_caps();
    int  caps_count() const;
    HRESULT caps_media_type(int index, AM_MEDIA_TYPE** out) const;
    void caps_stream_caps(int index, BYTE* scc) const;

    // 协商后的格式参数
    void parse_negotiated(const AM_MEDIA_TYPE* pmt, uint32_t* w, uint32_t* h,
                          uint32_t* fmt, REFERENCE_TIME* avg, bool* top_down);

    // 共享内存（打开一次，绝不重建）
    bool ensure_shared_memory();

    // 帧生产
    bool produce_frame(uint8_t* out, uint32_t w, uint32_t h, uint32_t fmt, bool top_down);
    void make_standby_nv12(uint32_t w, uint32_t h);
    void nv12_scale_letterbox(const uint8_t* src, uint32_t sw, uint32_t sh,
                              uint8_t* dst, uint32_t dw, uint32_t dh);
    void nv12_to_yuy2(const uint8_t* nv12, uint32_t w, uint32_t h, uint8_t* yuy2);
    void nv12_to_rgb32(const uint8_t* nv12, uint32_t w, uint32_t h, uint8_t* rgb, bool top_down);

    // 推帧线程
    static DWORD WINAPI push_thread_proc(LPVOID p);
    void push_loop();

    volatile LONG refs_;
    CVcamFilter* filter_;
    IPin* peer_;                 // 下游 input pin
    IMemInputPin* mem_input_;    // 下游 IMemInputPin
    IMemAllocator* allocator_;   // 下游分配器
    AM_MEDIA_TYPE* mt_;          // 协商后媒体类型
    REFERENCE_TIME frame_interval_; // 100ns 单位
    uint32_t out_w_, out_h_, out_fmt_;
    bool out_top_down_;

    std::vector<ResCaps> caps_;  // 能力表（index0 = 画布原生，若在线）
    std::vector<uint8_t> nv12_scaled_; // 中间 NV12（目标分辨率）
    std::vector<uint8_t> nv12_native_; // 读取共享内存的原生 NV12 缓冲（最大 4K）

    // 共享内存
    HANDLE mapping_;
    z2z_vcam::VcamHeader* header_;

    // 推帧时间戳
    LONGLONG stream_time_;

    // 推帧线程
    HANDLE thread_;
    volatile bool running_;
    HANDLE stop_event_;
    CRITICAL_SECTION lock_;

    friend class CVcamEnumMediaTypes;
};

// ============================================================================
// Filter
// ============================================================================
class CVcamFilter : public IBaseFilter, public IAMFilterMiscFlags {
public:
    CVcamFilter();
    ~CVcamFilter();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();

    // IPersist
    STDMETHODIMP GetClassID(CLSID* pClassID);

    // IMediaFilter
    STDMETHODIMP Stop();
    STDMETHODIMP Pause();
    STDMETHODIMP Run(REFERENCE_TIME tStart);
    STDMETHODIMP GetState(DWORD dwMilliSecsTimeout, FILTER_STATE* State);
    STDMETHODIMP SetSyncSource(IReferenceClock* pClock);
    STDMETHODIMP GetSyncSource(IReferenceClock** pClock);

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins** ppEnum);
    STDMETHODIMP FindPin(LPCWSTR Id, IPin** ppPin);
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo);
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName);
    STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo);

    // IAMFilterMiscFlags
    STDMETHODIMP_(ULONG) GetMiscFlags();

    // 内部
    CVcamOutputPin* output_pin() const { return pin_; }
    void lock()   { EnterCriticalSection(&lock_); }
    void unlock() { LeaveCriticalSection(&lock_); }

private:
    volatile LONG refs_;
    FILTER_STATE state_;
    IReferenceClock* clock_;
    FILTER_INFO info_;
    CVcamOutputPin* pin_;
    CRITICAL_SECTION lock_;
    friend class CVcamOutputPin;
    friend class CVcamEnumPins;
};

// ============================================================================
// 类工厂
// ============================================================================
class CVcamClassFactory : public IClassFactory {
public:
    CVcamClassFactory();
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();
    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject);
    STDMETHODIMP LockServer(BOOL fLock);

private:
    volatile LONG refs_;
};
