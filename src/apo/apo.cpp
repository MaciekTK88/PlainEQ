// The equalizer as a Windows Audio Processing Object. The audio engine (audiodg.exe) loads it
// for each output device the user selected and hands it the final mix in place, so there is no
// extra buffer, no resampling and no added delay.
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioenginebaseapo.h>
#include <baseaudioprocessingobject.h>

#include <new>

#include "../core/eq.h"
#include "../core/live.h"
#include "ids.h"

namespace {

LONG g_objects = 0;

const CRegAPOProperties<1> kProperties(kPlainEqApoClsid, L"PlainEQ", L"PlainEQ", 1, 0, __uuidof(IAudioProcessingObject),
                                       static_cast<APO_FLAG>(APO_FLAG_DEFAULT | APO_FLAG_INPLACE));

std::wstring endpointGuid(IPropertyStore* properties) {
    std::wstring result;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (properties && SUCCEEDED(properties->GetValue(PKEY_AudioEndpoint_GUID, &v)) && v.vt == VT_LPWSTR && v.pwszVal) {
        GUID g;  // round trip through GUID: the text becomes part of a file name
        wchar_t text[40];
        if (SUCCEEDED(CLSIDFromString(v.pwszVal, &g)) && StringFromGUID2(g, text, 40)) {
            CharLowerW(text);
            result = text;
        }
    }
    PropVariantClear(&v);
    return result;
}

class PlainEqApo final : public CBaseAudioProcessingObject, public IAudioSystemEffects {
    // The audio engine may aggregate effects, hence the separate inner IUnknown.
    struct Inner final : IUnknown {
        PlainEqApo* self = nullptr;
        LONG references = 1;
        STDMETHODIMP QueryInterface(REFIID iid, void** object) override {
            if (!object) return E_POINTER;
            if (iid == __uuidof(IUnknown)) *object = static_cast<IUnknown*>(this);
            else if (iid == __uuidof(IAudioProcessingObject)) *object = static_cast<IAudioProcessingObject*>(self);
            else if (iid == __uuidof(IAudioProcessingObjectRT)) *object = static_cast<IAudioProcessingObjectRT*>(self);
            else if (iid == __uuidof(IAudioProcessingObjectConfiguration)) *object = static_cast<IAudioProcessingObjectConfiguration*>(self);
            else if (iid == __uuidof(IAudioSystemEffects)) *object = static_cast<IAudioSystemEffects*>(self);
            else {
                *object = nullptr;
                return E_NOINTERFACE;
            }
            static_cast<IUnknown*>(*object)->AddRef();
            return S_OK;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&references); }
        STDMETHODIMP_(ULONG) Release() override {
            const LONG n = InterlockedDecrement(&references);
            if (n == 0) delete self;
            return n;
        }
    };

public:
    explicit PlainEqApo(IUnknown* outer) : CBaseAudioProcessingObject(kProperties) {
        inner_.self = this;
        outer_ = outer ? outer : &inner_;
        InterlockedIncrement(&g_objects);
    }
    ~PlainEqApo() override { InterlockedDecrement(&g_objects); }
    IUnknown* inner() { return &inner_; }

    STDMETHODIMP QueryInterface(REFIID iid, void** object) override { return outer_->QueryInterface(iid, object); }
    STDMETHODIMP_(ULONG) AddRef() override { return outer_->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return outer_->Release(); }

    STDMETHODIMP GetLatency(HNSTIME* time) override {
        if (!time) return E_POINTER;
        *time = 0;
        return S_OK;
    }

    STDMETHODIMP Initialize(UINT32 size, BYTE* data) override {
        if (!data || size < sizeof(APOInitSystemEffects)) return E_INVALIDARG;
        if (m_bIsInitialized) return APOERR_ALREADY_INITIALIZED;
        device_ = endpointGuid(reinterpret_cast<APOInitSystemEffects*>(data)->pAPOEndpointProperties);
        m_bIsInitialized = true;
        return S_OK;
    }

    STDMETHODIMP LockForProcess(UINT32 inputs, APO_CONNECTION_DESCRIPTOR** in, UINT32 outputs, APO_CONNECTION_DESCRIPTOR** out) override {
        const HRESULT hr = CBaseAudioProcessingObject::LockForProcess(inputs, in, outputs, out);
        if (FAILED(hr)) return hr;
        channels_ = GetSamplesPerFrame();
        // From here on any problem leaves the effect as a plain copy; it never stops the sound.
        try {
            engine_ = eq::Processor{};
            if (!device_.empty() && settings_.open(device_)) {
                engine_.prepare(GetFramesPerSecond(), static_cast<int>(channels_));
                eq::Settings s;
                if (settings_.read(s)) engine_.set(s);
            }
            if (!device_.empty() && status_.open(live::statusPath(device_), true, true)) {
                live::StatusPage* p = status_.get();
                p->magic = live::kMagic;
                p->version = live::kVersion;
                p->sampleRate = static_cast<uint32_t>(GetFramesPerSecond() + 0.5f);
                p->channels = channels_;
                p->peak = 0.0f;
                p->bitExact = !engine_.ready() || engine_.bitExact();
                p->running.store(1);
                p->starts.fetch_add(1);
                status_.keepInMemory();
            }
        } catch (const std::bad_alloc&) {
            engine_ = eq::Processor{};
        }
        return hr;
    }

    STDMETHODIMP UnlockForProcess() override {
        const HRESULT hr = CBaseAudioProcessingObject::UnlockForProcess();
        if (SUCCEEDED(hr)) {
            if (status_) status_.get()->running.store(0);
            status_.close();
            settings_.close();
        }
        return hr;
    }

#pragma AVRT_CODE_BEGIN
    STDMETHODIMP_(void) APOProcess(UINT32, APO_CONNECTION_PROPERTY** inputs, UINT32, APO_CONNECTION_PROPERTY** outputs) override {
        const APO_CONNECTION_PROPERTY& in = *inputs[0];
        APO_CONNECTION_PROPERTY& out = *outputs[0];
        const UINT32 frames = in.u32ValidFrameCount;
        const size_t bytes = static_cast<size_t>(frames) * channels_ * sizeof(float);
        float* source = reinterpret_cast<float*>(in.pBuffer);
        float* target = reinterpret_cast<float*>(out.pBuffer);
        out.u32ValidFrameCount = frames;
        if (in.u32BufferFlags == BUFFER_INVALID) {
            out.u32BufferFlags = BUFFER_INVALID;
            return;
        }

        if (engine_.ready() && engine_.idle()) {
            eq::Settings s;
            if (settings_.read(s)) engine_.set(s);
        }

        const bool silent = in.u32BufferFlags == BUFFER_SILENT;
        const bool exact = !engine_.ready() || engine_.bitExact();
        if (exact || (silent && engine_.idle() && engine_.residue() < 1e-9)) {
            if (silent) memset(target, 0, bytes);
            else if (target != source) memcpy(target, source, bytes);
            out.u32BufferFlags = in.u32BufferFlags;
            engine_.copied();
        } else {
            const UINT32 ch = channels_;
            engine_.process(
                static_cast<int>(frames),
                [=](int c, int f) { return silent ? 0.0 : static_cast<double>(source[f * ch + c]); },
                [=](int c, int f, double v) { target[f * ch + c] = static_cast<float>(v); });
            out.u32BufferFlags = BUFFER_VALID;
        }

        if (status_) {
            const uint64_t now = GetTickCount64();
            if (settings_.watched(now)) publish(now, silent ? nullptr : target, static_cast<size_t>(frames) * channels_, exact);
        }
    }

private:
    void publish(uint64_t now, const float* samples, size_t count, bool exact) {
        live::StatusPage* p = status_.get();
        float peak = 0.0f;
        for (size_t i = 0; samples && i < count; ++i) peak = std::max(peak, std::fabs(samples[i]));
        float seen = p->peak.load(std::memory_order_relaxed);
        while (peak > seen && !p->peak.compare_exchange_weak(seen, peak, std::memory_order_relaxed)) {
        }
        p->sound.write(static_cast<int>(count / channels_), static_cast<int>(channels_), [=, ch = channels_](int c, int f) { return samples ? samples[f * ch + c] : 0.0f; });
        p->bitExact.store(exact, std::memory_order_relaxed);
        p->processTick.store(now, std::memory_order_relaxed);
    }
#pragma AVRT_CODE_END

    Inner inner_;
    IUnknown* outer_ = nullptr;
    std::wstring device_;
    UINT32 channels_ = 0;
    eq::Processor engine_;
    live::SettingsReader settings_;
    live::Mapping<live::StatusPage> status_;
};

struct Factory final : IClassFactory {
    STDMETHODIMP QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = iid == __uuidof(IUnknown) || iid == __uuidof(IClassFactory) ? static_cast<IClassFactory*>(this) : nullptr;
        return *object ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }  // static object
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer && iid != __uuidof(IUnknown)) return CLASS_E_NOAGGREGATION;
        auto* apo = new (std::nothrow) PlainEqApo(outer);
        if (!apo) return E_OUTOFMEMORY;
        IUnknown* inner = apo->inner();
        const HRESULT hr = inner->QueryInterface(iid, object);
        inner->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        lock ? InterlockedIncrement(&g_objects) : InterlockedDecrement(&g_objects);
        return S_OK;
    }
} g_factory;

}  // namespace

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** object) {
    if (clsid != kPlainEqApoClsid) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(iid, object);
}

STDAPI DllCanUnloadNow() { return g_objects == 0 ? S_OK : S_FALSE; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}
