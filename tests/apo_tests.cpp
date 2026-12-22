// Plays the role of the Windows audio engine: loads PlainEqApo.dll, negotiates formats, streams blocks.
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <ks.h>
#include <ksmedia.h>
#include <propsys.h>
#include <propvarutil.h>

#include <random>
#include <vector>

#include "../src/apo/ids.h"
#include "../src/core/live.h"
#include "check.h"

static const wchar_t kGuid[] = L"{11111111-2222-3333-4444-555555555555}";

struct Store : IPropertyStore {
    STDMETHODIMP QueryInterface(REFIID, void** o) override { *o = this; return S_OK; }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetCount(DWORD* n) override { *n = 1; return S_OK; }
    STDMETHODIMP GetAt(DWORD, PROPERTYKEY*) override { return E_NOTIMPL; }
    STDMETHODIMP GetValue(REFPROPERTYKEY key, PROPVARIANT* v) override {
        PropVariantInit(v);
        return IsEqualPropertyKey(key, PKEY_AudioEndpoint_GUID) ? InitPropVariantFromString(kGuid, v) : S_OK;
    }
    STDMETHODIMP SetValue(REFPROPERTYKEY, REFPROPVARIANT) override { return E_ACCESSDENIED; }
    STDMETHODIMP Commit() override { return S_OK; }
};

static IAudioMediaType* format(int channels, float rate, bool isFloat = true) {
    UNCOMPRESSEDAUDIOFORMAT f{isFloat ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM, static_cast<DWORD>(channels), isFloat ? 4u : 2u, isFloat ? 32u : 16u, rate,
                              static_cast<DWORD>(channels == 1 ? 4 : channels == 2 ? 3 : (1 << channels) - 1)};
    IAudioMediaType* t = nullptr;
    CreateAudioMediaTypeFromUncompressedAudioFormat(&f, &t);
    return t;
}

struct Stream {
    IAudioProcessingObject* apo = nullptr;
    IAudioProcessingObjectRT* rt = nullptr;
    IAudioProcessingObjectConfiguration* cfg = nullptr;
    IAudioMediaType* type = nullptr;
    int channels, block;
    std::vector<float> a, b;
    bool inPlace;
    UINT32 lastFlags = 0;

    Stream(HMODULE dll, int ch, float rate, int frames, bool same) : channels(ch), block(frames), inPlace(same) {
        auto get = reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(dll, "DllGetClassObject"));
        IClassFactory* factory = nullptr;
        CHECK(get && SUCCEEDED(get(kPlainEqApoClsid, IID_PPV_ARGS(&factory))), "class factory");
        CHECK(SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&apo))), "create");
        IAudioSystemEffects* fx = nullptr;
        CHECK(SUCCEEDED(apo->QueryInterface(IID_PPV_ARGS(&fx))), "must be a system effect");
        if (fx) fx->Release();
        apo->QueryInterface(IID_PPV_ARGS(&rt));
        apo->QueryInterface(IID_PPV_ARGS(&cfg));
        static Store store;
        APOInitSystemEffects2 init{};
        init.APOInit.cbSize = sizeof init;
        init.APOInit.clsid = kPlainEqApoClsid;
        init.pAPOEndpointProperties = &store;
        CHECK(SUCCEEDED(apo->Initialize(sizeof init, reinterpret_cast<BYTE*>(&init))), "initialize");
        type = format(ch, rate);
        IAudioMediaType* agreed = nullptr;
        CHECK(apo->IsInputFormatSupported(type, type, &agreed) == S_OK, "float format rejected");
        if (agreed) agreed->Release();
        IAudioMediaType *pcm = format(ch, rate, false), *offer = nullptr;
        const HRESULT hr = apo->IsInputFormatSupported(type, pcm, &offer);
        CHECK(hr != S_OK, "16-bit input must be converted by Windows, not accepted");
        if (offer) offer->Release();
        pcm->Release();
        a.resize(static_cast<size_t>(frames) * ch);
        b.resize(a.size());
        APO_CONNECTION_DESCRIPTOR in{APO_CONNECTION_BUFFER_TYPE_EXTERNAL, reinterpret_cast<UINT_PTR>(a.data()), static_cast<UINT32>(frames), type, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
        APO_CONNECTION_DESCRIPTOR out = in;
        if (!same) out.pBuffer = reinterpret_cast<UINT_PTR>(b.data());
        APO_CONNECTION_DESCRIPTOR *pi = &in, *po = &out;
        const HRESULT lock = cfg->LockForProcess(1, &pi, 1, &po);
        CHECK(SUCCEEDED(lock), "lock %08lx", lock);
        HNSTIME latency = 99;
        CHECK(SUCCEEDED(apo->GetLatency(&latency)) && latency == 0, "latency must be zero");
    }
    ~Stream() {
        CHECK(SUCCEEDED(cfg->UnlockForProcess()), "unlock");
        type->Release(), rt->Release(), cfg->Release();
        CHECK(apo->Release() == 0, "object leaked");
    }
    std::vector<float> play(const std::vector<float>& x, UINT32 flags = BUFFER_VALID) {
        std::vector<float> y(x.size());
        for (size_t at = 0; at < x.size(); at += a.size()) {
            const size_t n = std::min(a.size(), x.size() - at);
            memcpy(a.data(), &x[at], n * 4);
            APO_CONNECTION_PROPERTY in{reinterpret_cast<UINT_PTR>(a.data()), static_cast<UINT32>(n / channels), static_cast<APO_BUFFER_FLAGS>(flags), APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY out{reinterpret_cast<UINT_PTR>(inPlace ? a.data() : b.data()), 0, BUFFER_INVALID, APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY *pi = &in, *po = &out;
            rt->APOProcess(1, &pi, 1, &po);
            CHECK(out.u32ValidFrameCount == n / channels, "frame count");
            lastFlags = out.u32BufferFlags;
            memcpy(&y[at], inPlace ? a.data() : b.data(), n * 4);
        }
        return y;
    }
};

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    SetEnvironmentVariableW(L"PLAINEQ_DATA", argv[2]);
    CreateDirectoryW(argv[2], nullptr);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE dll = LoadLibraryW(argv[1]);
    CHECK(dll, "cannot load the effect: %lu", GetLastError());
    if (!dll) return report("apo_tests");

    std::mt19937 rng(5);
    std::vector<float> noise(2 * 48000), wild(2 * 48000);
    for (auto& v : noise) v = (static_cast<int>(rng() % 2000001) - 1000000) / 1000000.0f;
    for (auto& v : wild) { uint32_t r = rng(); memcpy(&v, &r, 4); }

    DeleteFileW(live::settingsPath(kGuid).c_str());
    {
        Stream s(dll, 2, 48000, 480, true);
        CHECK(memcmp(s.play(wild).data(), wild.data(), wild.size() * 4) == 0, "without settings the effect must be a copy");
    }
    live::SettingsWriter w;
    CHECK(w.open(kGuid, true), "settings file");
    eq::Settings flat;  // equalizer on, automatic gain on, two neutral bands
    flat.bandCount = 2;
    flat.bands[1].type = eq::LowShelf;
    w.store(flat);

    for (bool same : {true, false})
        for (int ch : {1, 2, 6, 8})
            for (float rate : {44100.f, 48000.f, 96000.f, 192000.f}) {
                Stream s(dll, ch, rate, static_cast<int>(rate / 100), same);
                std::vector<float> x(wild.begin(), wild.begin() + wild.size() / ch * ch);
                auto y = s.play(x);
                CHECK(memcmp(x.data(), y.data(), x.size() * 4) == 0, "flat changed samples: %d ch, %g Hz", ch, rate);
            }
    printf("flat and switched on: identical in every channel layout and sample rate\n");

    {
        Stream s(dll, 2, 48000, 480, true);
        live::Mapping<live::StatusPage> status;
        CHECK(status.open(live::statusPath(kGuid), false, false), "status file");
        const live::StatusPage* p = status.get();
        CHECK(p && p->running == 1 && p->sampleRate == 48000 && p->channels == 2 && p->bitExact == 1, "status content");
        w.watch();
        s.play(noise);
        CHECK(p->peak > 0.99f && p->bitExact == 1, "meter %f", p->peak.load());
        auto heard = [&](const std::vector<float>& x) {  // the last samples, as the window gets them for the spectrum
            const uint64_t end = p->sound.written, n = std::min<uint64_t>(x.size() / 2, eq::SoundTap::kFrames);
            for (uint64_t i = 0; i < n * 2; ++i)
                if (p->sound.samples[((end - n + i / 2) % eq::SoundTap::kFrames) * 2 + i % 2] != x[x.size() - n * 2 + i]) return false;
            return end >= n;
        };
        CHECK(heard(s.play(noise)), "sound for the spectrum");

        eq::Settings e = flat;  // change while playing
        e.bands[0] = {1, eq::Peak, 1000, -12, 1};
        w.store(e);
        auto y = s.play(noise);
        CHECK(memcmp(y.data(), noise.data(), noise.size() * 4) != 0, "live change ignored");
        CHECK(heard(y), "the spectrum shows the sound after the equalizer");
        CHECK(p->bitExact == 0, "status must say the signal is processed");
        e.bands[0].gain = 0;
        w.store(e);
        s.play(noise);
        CHECK(memcmp(s.play(wild).data(), wild.data(), wild.size() * 4) == 0, "not exact after flattening");
        CHECK(p->bitExact == 1, "status after flattening");
        s.play(std::vector<float>(960, 0.f), BUFFER_SILENT);
        CHECK(s.lastFlags == BUFFER_SILENT, "silence must stay flagged as silence");

        e.bands[0] = {1, eq::Peak, 60, 12, 3};
        w.store(e);
        s.play(noise);
        auto tail = s.play(std::vector<float>(960, 0.f), BUFFER_SILENT);
        CHECK(s.lastFlags == BUFFER_VALID && tail[0] != 0.f, "filter tail was cut off");
        s.play(std::vector<float>(2 * 48000, 0.f), BUFFER_SILENT);
        CHECK(s.lastFlags == BUFFER_SILENT, "must come to rest in silence");

        // Full-scale tone at the loudest frequency of a +12 dB boost: automatic gain keeps it within full scale.
        std::vector<float> tone(2 * 96000);
        for (int i = 0; i < 96000; ++i) tone[2 * i] = tone[2 * i + 1] = static_cast<float>(std::sin(2 * eq::kPi * 60 * i / 48000));
        auto loud = s.play(tone);
        float top = 0;
        for (size_t i = loud.size() / 2; i < loud.size(); ++i) top = std::max(top, std::fabs(loud[i]));
        printf("full-scale tone through a +12 dB boost with automatic gain: peak %.5f\n", top);
        CHECK(top <= 1.0f && top > 0.98f, "peak %f", top);
        CHECK(p->running == 1, "still running");
    }
    // A damaged settings file must never harm the sound.
    w.close();
    HANDLE f = CreateFileW(live::settingsPath(kGuid).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    std::vector<uint32_t> junk(1024);
    for (auto& j : junk) j = rng();
    junk[0] = live::kMagic, junk[1] = live::kVersion, junk[2] = 2;
    DWORD done;
    WriteFile(f, junk.data(), 4096, &done, nullptr);
    CloseHandle(f);
    {
        Stream s(dll, 2, 48000, 480, true);
        auto y = s.play(noise);
        bool finite = true;
        for (float v : y) finite &= std::isfinite(v);
        CHECK(finite, "damaged settings produced invalid audio");
    }
    auto canUnload = reinterpret_cast<HRESULT(STDAPICALLTYPE*)()>(GetProcAddress(dll, "DllCanUnloadNow"));
    CHECK(canUnload() == S_OK, "objects left behind");
    return report("apo_tests");
}
