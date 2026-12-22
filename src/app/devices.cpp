#include "devices.h"

#include "route.h"

#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

#ifndef PLAINEQ_CABLE  // the sound card name that marks a virtual cable; another one is set to test without VB-CABLE
#define PLAINEQ_CABLE L"VB-Audio"
#endif

// "VB-Audio Virtual Cable", "VB-Audio Cable A", ... but not Voicemeeter by the same maker, which plays the sound itself.
static bool isCable(const std::wstring& card) { return card.find(PLAINEQ_CABLE) != std::wstring::npos && card.find(L"oice") == std::wstring::npos; }

static std::wstring guidOf(IMMDevice* device) {
    PWSTR id = nullptr;
    std::wstring s;
    if (SUCCEEDED(device->GetId(&id))) s = id;
    CoTaskMemFree(id);
    const size_t at = s.rfind(L'{');
    s = at == std::wstring::npos ? L"" : s.substr(at);
    CharLowerW(s.data());
    return s;
}

std::vector<Device> listDevices() {
    std::vector<Device> out;
    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDeviceCollection> all;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)))) return out;
    std::wstring standard;
    ComPtr<IMMDevice> d;
    if (SUCCEEDED(e->GetDefaultAudioEndpoint(eRender, eMultimedia, &d))) standard = guidOf(d.Get());
    if (FAILED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, &all))) return out;
    UINT n = 0;
    all->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        ComPtr<IPropertyStore> props;
        if (FAILED(all->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &props))) continue;
        Device x;
        x.guid = guidOf(dev.Get());
        x.isDefault = x.guid == standard;
        DWORD state = 0;
        dev->GetState(&state);
        x.plugged = state == DEVICE_STATE_ACTIVE;
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) x.name = v.pwszVal;
        PropVariantClear(&v);
        if (SUCCEEDED(props->GetValue(PKEY_AudioEngine_DeviceFormat, &v)) && v.vt == VT_BLOB && v.blob.cbSize >= sizeof(WAVEFORMATEX)) {
            const auto* f = reinterpret_cast<const WAVEFORMATEX*>(v.blob.pBlobData);
            x.sampleRate = f->nSamplesPerSec, x.channels = f->nChannels;
        }
        PropVariantClear(&v);
        if (SUCCEEDED(props->GetValue(PKEY_AudioEndpoint_FormFactor, &v)) && v.vt == VT_UI4) x.digital = v.ulVal == SPDIF;
        PropVariantClear(&v);
        if (SUCCEEDED(props->GetValue(PKEY_DeviceInterface_FriendlyName, &v)) && v.vt == VT_LPWSTR) x.cable = isCable(v.pwszVal);
        PropVariantClear(&v);
        if (x.plugged && !x.guid.empty()) {
            DWORD on = 0, size = sizeof on;  // VB-CABLE: "Enable Loopback Streaming" in its control panel
            if (const auto known = route::driverLoopback(x.guid)) x.driverLoopback = *known;
            else if (x.cable) x.driverLoopback = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\VB-Cable", L"VBAudioCableWDM_LoopBack", RRF_RT_REG_DWORD, nullptr, &on, &size) == ERROR_SUCCESS && on;
        }
        if (x.sampleRate < 8000) x.sampleRate = 48000;
        if (!x.guid.empty()) out.push_back(x);
    }
    std::stable_sort(out.begin(), out.end(), [](const Device& a, const Device& b) { return a.isDefault * 2 + a.plugged > b.isDefault * 2 + b.plugged; });
    return out;
}

struct DeviceWatcher::Client final : IMMNotificationClient {
    LONG references = 1;
    std::function<void()> changed;
    STDMETHODIMP QueryInterface(REFIID iid, void** o) override {
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IMMNotificationClient)) return *o = nullptr, E_NOINTERFACE;
        *o = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&references); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&references);
        if (!n) delete this;
        return n;
    }
    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return changed(), S_OK; }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return changed(), S_OK; }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override { return changed(), S_OK; }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eMultimedia) changed();
        return S_OK;
    }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY key) override {
        if (IsEqualPropertyKey(key, PKEY_AudioEngine_DeviceFormat)) changed();
        return S_OK;
    }
};

DeviceWatcher::DeviceWatcher(std::function<void()> changed) {
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)))) return;
    client_ = new Client;
    client_->changed = std::move(changed);
    enumerator_->RegisterEndpointNotificationCallback(client_);
}

DeviceWatcher::~DeviceWatcher() {
    if (enumerator_ && client_) enumerator_->UnregisterEndpointNotificationCallback(client_);
    if (client_) client_->Release();
    if (enumerator_) enumerator_->Release();
}
