#include "AudioControl.h"
#include "Logger.h"
#include "Utils.h"

#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propsys.h>
#include <unknwn.h>
#include <objbase.h>

namespace hl {

namespace {

// ---- 手写 IPolicyConfig（Windows 未公开接口，常规做法）----
// CLSID_CPolicyConfigClient = {870af99c-171d-4f9e-af0d-e63df40c2bc9}
// IID_IPolicyConfig          = {f8679f50-850a-41cf-9c72-430f290290c8}
// 只需要 SetDefaultEndpoint + GetDeviceFormat/SetDeviceFormat 之外的 5 个方法按 vtable 顺序——
// 继承 IUnknown 的 3 个方法之后依次是：
//   GetMixFormat, GetDeviceFormat, ResetDeviceFormat, SetDeviceFormat, GetProcessingPeriod,
//   SetProcessingPeriod, GetShareMode, SetShareMode, GetPropertyValue, SetPropertyValue,
//   SetDefaultEndpoint, SetEndpointVisibility
// 这里按 MSVC 的 COM 多继承实现（IUnknown 派生 + 全部纯虚）。
struct IPolicyConfigHack : public IUnknown {
    STDMETHOD(GetMixFormat)(PCWSTR, WAVEFORMATEX**) = 0;
    STDMETHOD(GetDeviceFormat)(PCWSTR, INT, WAVEFORMATEX**) = 0;
    STDMETHOD(ResetDeviceFormat)(PCWSTR) = 0;
    STDMETHOD(SetDeviceFormat)(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    STDMETHOD(GetProcessingPeriod)(PCWSTR, INT, PINT64, PINT64) = 0;
    STDMETHOD(SetProcessingPeriod)(PCWSTR, PINT64) = 0;
    STDMETHOD(GetShareMode)(PCWSTR, void*) = 0;
    STDMETHOD(SetShareMode)(PCWSTR, void*) = 0;
    STDMETHOD(GetPropertyValue)(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    STDMETHOD(SetPropertyValue)(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    STDMETHOD(SetDefaultEndpoint)(PCWSTR wszDeviceId, int eRole) = 0;
    STDMETHOD(SetEndpointVisibility)(PCWSTR, INT) = 0;
};

// 让 COM 支持从类型库外部创建：用 CLSCTX_ALL + IID 直接 CoCreateInstance。
// 直接手写 vtable 更稳：定义一个与声明一致的最小接口对象，调用 SetDefaultEndpoint。
// 注意：这里不通过 MSVC 的 __uuidof（无类型库），用字符串式 IID 常量。
static const CLSID kClsidPolicyConfig = {0x870af99c, 0x171d, 0x4f9e,
                                         {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
static const IID kIidPolicyConfig = {0xf8679f50, 0x850a, 0x41cf,
                                     {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};

// 简化：用 vtable 指针直接调用 SetDefaultEndpoint（vtable 第 12 个方法，索引 11）。
// 用手写 COM 对象 + 编译器 vtable 更简单可靠，但需要完整实现 IUnknown；
// 因此这里改用手写函数指针薄封装调用真实 COM 对象的 vtable。

struct PolicyConfigVtbl {
    // IUnknown 3 个方法
    HRESULT(STDMETHODCALLTYPE* QueryInterface)(void*, const IID&, void**);
    ULONG(STDMETHODCALLTYPE* AddRef)(void*);
    ULONG(STDMETHODCALLTYPE* Release)(void*);
    // IPolicyConfig 方法（按声明顺序）
    HRESULT(STDMETHODCALLTYPE* GetMixFormat)(void*, PCWSTR, WAVEFORMATEX**);
    HRESULT(STDMETHODCALLTYPE* GetDeviceFormat)(void*, PCWSTR, INT, WAVEFORMATEX**);
    HRESULT(STDMETHODCALLTYPE* ResetDeviceFormat)(void*, PCWSTR);
    HRESULT(STDMETHODCALLTYPE* SetDeviceFormat)(void*, PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*);
    HRESULT(STDMETHODCALLTYPE* GetProcessingPeriod)(void*, PCWSTR, INT, PINT64, PINT64);
    HRESULT(STDMETHODCALLTYPE* SetProcessingPeriod)(void*, PCWSTR, PINT64);
    HRESULT(STDMETHODCALLTYPE* GetShareMode)(void*, PCWSTR, void*);
    HRESULT(STDMETHODCALLTYPE* SetShareMode)(void*, PCWSTR, void*);
    HRESULT(STDMETHODCALLTYPE* GetPropertyValue)(void*, PCWSTR, const PROPERTYKEY&, PROPVARIANT*);
    HRESULT(STDMETHODCALLTYPE* SetPropertyValue)(void*, PCWSTR, const PROPERTYKEY&, PROPVARIANT*);
    HRESULT(STDMETHODCALLTYPE* SetDefaultEndpoint)(void*, PCWSTR, int);
    HRESULT(STDMETHODCALLTYPE* SetEndpointVisibility)(void*, PCWSTR, INT);
};

// 创建 PolicyConfig 对象并调用 SetDefaultEndpoint（role: 0=Console,1=Multimedia,2=Communications）
bool setDefaultForRole(const std::wstring& deviceId, int role, std::wstring& err) {
    void* obj = nullptr;
    HRESULT hr = ::CoCreateInstance(kClsidPolicyConfig, nullptr, CLSCTX_ALL, kIidPolicyConfig, &obj);
    if (FAILED(hr) || !obj) {
        err = L"PolicyConfig unavailable (HRESULT=0x" + [&] {
            wchar_t b[16]; swprintf_s(b, L"%08X", (unsigned)hr); return std::wstring(b);
        }() + L")";
        return false;
    }
    void** vtbl = *reinterpret_cast<void***>(obj);
    auto* v = reinterpret_cast<PolicyConfigVtbl*>(vtbl);
    hr = v->SetDefaultEndpoint(obj, deviceId.c_str(), role);
    v->Release(obj);
    if (FAILED(hr)) {
        wchar_t b[16]; swprintf_s(b, L"%08X", (unsigned)hr);
        err = L"SetDefaultEndpoint failed (HRESULT=0x" + std::wstring(b) + L")";
        return false;
    }
    return true;
}

// 取端点设备接口（音量/静音用）。
IAudioEndpointVolume* endpointVolumeOf(const std::wstring& endpointId) {
    if (endpointId.empty()) return nullptr;
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) return nullptr;
    IMMDevice* dev = nullptr;
    hr = enumerator->GetDevice(endpointId.c_str(), &dev);
    enumerator->Release();
    if (FAILED(hr) || !dev) return nullptr;
    IAudioEndpointVolume* vol = nullptr;
    hr = dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                       reinterpret_cast<void**>(&vol));
    dev->Release();
    return SUCCEEDED(hr) ? vol : nullptr;
}

} // namespace

bool AudioControl::getVolume(const std::wstring& endpointId, float& outScalar) {
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    IAudioEndpointVolume* vol = endpointVolumeOf(endpointId);
    bool ok = false;
    if (vol) {
        float s = 0.f;
        if (SUCCEEDED(vol->GetMasterVolumeLevelScalar(&s))) {
            outScalar = s;
            ok = true;
        }
        vol->Release();
    }
    if (weInited) ::CoUninitialize();
    return ok;
}

bool AudioControl::setVolume(const std::wstring& endpointId, float scalar) {
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    IAudioEndpointVolume* vol = endpointVolumeOf(endpointId);
    bool ok = false;
    if (vol) {
        if (scalar < 0.f) scalar = 0.f;
        if (scalar > 1.f) scalar = 1.f;
        ok = SUCCEEDED(vol->SetMasterVolumeLevelScalar(scalar, nullptr));
        vol->Release();
    }
    if (weInited) ::CoUninitialize();
    return ok;
}

bool AudioControl::getMute(const std::wstring& endpointId, bool& outMuted) {
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    IAudioEndpointVolume* vol = endpointVolumeOf(endpointId);
    bool ok = false;
    if (vol) {
        BOOL m = FALSE;
        if (SUCCEEDED(vol->GetMute(&m))) {
            outMuted = m != FALSE;
            ok = true;
        }
        vol->Release();
    }
    if (weInited) ::CoUninitialize();
    return ok;
}

bool AudioControl::setMute(const std::wstring& endpointId, bool muted) {
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    IAudioEndpointVolume* vol = endpointVolumeOf(endpointId);
    bool ok = false;
    if (vol) {
        ok = SUCCEEDED(vol->SetMute(muted ? TRUE : FALSE, nullptr));
        vol->Release();
    }
    if (weInited) ::CoUninitialize();
    return ok;
}

std::wstring AudioControl::defaultEndpointId(bool render) {
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    std::wstring out;
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(hr) && enumerator) {
        IMMDevice* dev = nullptr;
        hr = enumerator->GetDefaultAudioEndpoint(render ? eRender : eCapture, eConsole, &dev);
        if (SUCCEEDED(hr) && dev) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(dev->GetId(&id)) && id) {
                out = id;
                ::CoTaskMemFree(id);
            }
            dev->Release();
        }
        enumerator->Release();
    }
    if (weInited) ::CoUninitialize();
    return out;
}

bool AudioControl::setDefaultEndpoint(const std::wstring& endpointId, bool render,
                                      std::wstring& err) {
    if (endpointId.empty()) { err = L"endpointId is empty"; return false; }
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    bool ok = true;
    // 三个角色都设（Console/Multimedia/Communications 一致），与系统设置面板的行为一致
    for (int role = 0; role <= 2 && ok; ++role) {
        std::wstring roleErr;
        if (!setDefaultForRole(endpointId, role, roleErr)) {
            err = roleErr;
            ok = false;
        }
    }
    if (weInited) ::CoUninitialize();
    (void)render;   // 端点 id 本身携带方向；render 仅用于日志语义
    return ok;
}

} // namespace hl
