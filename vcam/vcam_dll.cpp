// ============================================================================
// Z2z 虚拟摄像机 —— DLL 入口 / 类工厂 / 注册与反注册
// 导出使用 vcam.def（无修饰符号），x86 下避免 _DllRegisterServer@0 导致 regsvr32 报错。
// ============================================================================
#include "vcam_filter.h"
#include <string.h>
#include <wchar.h>
#include <winreg.h>

HINSTANCE g_hinst = nullptr;

namespace {

volatile LONG g_locks = 0;   // 模块锁计数（DllCanUnloadNow 判定）

// 注册到 CLSID_VideoInputDeviceCategory 的媒体类型（输出 Pin，3 种像素格式）
const REGPINTYPES g_media_types[3] = {
    { &MEDIATYPE_Video, &MEDIASUBTYPE_NV12 },
    { &MEDIATYPE_Video, &MEDIASUBTYPE_YUY2 },
    { &MEDIATYPE_Video, &MEDIASUBTYPE_RGB32 },
};

const REGFILTERPINS2 g_pins[1] = { {
    REG_PINFLAG_B_OUTPUT,   // 1 个输出 Pin
    1,
    3,
    g_media_types,
    0,
    nullptr,
    &PIN_CATEGORY_CAPTURE   // Chrome/Edge/Discord/微信识别摄像头的关键
} };

} // namespace

// ============================================================================
// 类工厂
// ============================================================================
CVcamClassFactory::CVcamClassFactory() : refs_(1) {}

STDMETHODIMP CVcamClassFactory::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) *ppv = static_cast<IClassFactory*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) CVcamClassFactory::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) CVcamClassFactory::Release() {
    const ULONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP CVcamClassFactory::CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (pUnkOuter) return CLASS_E_NOAGGREGATION;
    CVcamFilter* filter = new CVcamFilter();
    if (!filter) return E_OUTOFMEMORY;
    HRESULT hr = filter->QueryInterface(riid, ppvObject);
    filter->Release();
    return hr;
}

STDMETHODIMP CVcamClassFactory::LockServer(BOOL fLock) {
    if (fLock) InterlockedIncrement(&g_locks);
    else InterlockedDecrement(&g_locks);
    return S_OK;
}

// ============================================================================
// DLL 入口
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hinst = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != CLSID_Z2zVirtualCam) return CLASS_E_CLASSNOTAVAILABLE;
    CVcamClassFactory* cf = new CVcamClassFactory();
    if (!cf) return E_OUTOFMEMORY;
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    return hr;
}

STDAPI DllCanUnloadNow() {
    return (g_locks == 0) ? S_OK : S_FALSE;
}

// ---- 注册表写 CLSID\{...}\InprocServer32 + ThreadingModel ----
static HRESULT write_clsid_registry(const wchar_t* dll_path, bool remove) {
    wchar_t clsid_str[40];
    if (!StringFromGUID2(CLSID_Z2zVirtualCam, clsid_str, 40)) return E_FAIL;
    wchar_t key[160];
    key[0] = 0;
    swprintf_s(key, L"CLSID\\%ls", clsid_str);

    if (remove) {
        RegDeleteTreeW(HKEY_CLASSES_ROOT, key);
        return S_OK;
    }

    HKEY hk = nullptr;
    LONG r = RegCreateKeyExW(HKEY_CLASSES_ROOT, key, 0, nullptr, REG_OPTION_NON_VOLATILE,
                             KEY_WRITE, nullptr, &hk, nullptr);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    const wchar_t friendly[] = L"Z2z Virtual Camera";
    RegSetValueExW(hk, nullptr, 0, REG_SZ, (const BYTE*)friendly, (DWORD)(sizeof(friendly)));
    RegCloseKey(hk);

    wchar_t sub[220];
    swprintf_s(sub, L"%ls\\InprocServer32", key);
    r = RegCreateKeyExW(HKEY_CLASSES_ROOT, sub, 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_WRITE, nullptr, &hk, nullptr);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    RegSetValueExW(hk, nullptr, 0, REG_SZ, (const BYTE*)dll_path, (DWORD)((wcslen(dll_path) + 1) * sizeof(wchar_t)));
    const wchar_t tm[] = L"Both";
    RegSetValueExW(hk, L"ThreadingModel", 0, REG_SZ, (const BYTE*)tm, (DWORD)(sizeof(tm)));
    RegCloseKey(hk);
    return S_OK;
}

STDAPI DllRegisterServer() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t dll_path[MAX_PATH];
    GetModuleFileNameW(g_hinst, dll_path, MAX_PATH);

    HRESULT hr = write_clsid_registry(dll_path, false);
    if (SUCCEEDED(hr)) {
        IFilterMapper2* mapper = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IFilterMapper2, (void**)&mapper))) {
            REGFILTER2 rf2 = {};
            rf2.dwVersion = 2;
            rf2.dwMerit = MERIT_DO_NOT_USE;
            rf2.cPins2 = 1;
            rf2.rgPins2 = g_pins;
            hr = mapper->RegisterFilter(CLSID_Z2zVirtualCam, L"Z2z Virtual Camera", nullptr,
                                        &CLSID_VideoInputDeviceCategory, nullptr, &rf2);
            mapper->Release();
        }
    }

    CoUninitialize();
    return hr;
}

STDAPI DllUnregisterServer() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    IFilterMapper2* mapper = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IFilterMapper2, (void**)&mapper))) {
        mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr, CLSID_Z2zVirtualCam);
        mapper->Release();
    }
    write_clsid_registry(nullptr, true);

    CoUninitialize();
    return S_OK;
}
