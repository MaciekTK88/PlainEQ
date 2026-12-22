#include "route.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "../core/bridge.h"
#include "../core/live.h"

using Microsoft::WRL::ComPtr;

namespace route {
namespace {

constexpr wchar_t kKey[] = L"Software\\PlainEQ\\Route";
constexpr wchar_t kRunOnce[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
// Marks volume changes made by PlainEQ itself.
constexpr GUID kOwnChange = {0x4d1f7c52, 0x93a8, 0x4b61, {0xa2, 0x0e, 0x5c, 0x7b, 0x18, 0xd4, 0x3f, 0x96}};

// Not in the SDK, but unchanged since Windows 7 and what every output switcher uses.
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) PolicyConfig : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR id, ERole role) = 0;
};
constexpr CLSID kPolicyConfig = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

struct Format {
    WAVEFORMATEX* f = nullptr;
    ~Format() { CoTaskMemFree(f); }
};

ComPtr<PolicyConfig> policy() {
    ComPtr<PolicyConfig> p;
    CoCreateInstance(kPolicyConfig, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&p));
    return p;
}

std::wstring idOf(const std::wstring& guid) { return L"{0.0.0.00000000}." + guid; }
bool same(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

ComPtr<IMMDevice> deviceOf(const std::wstring& guid) {
    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDevice> d;
    if (!guid.empty() && SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)))) e->GetDevice(idOf(guid).c_str(), &d);
    return d;
}
ComPtr<IAudioEndpointVolume> volumeOf(const std::wstring& guid) {
    ComPtr<IAudioEndpointVolume> v;
    if (auto d = deviceOf(guid)) d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &v);
    return v;
}
float decibels(IAudioEndpointVolume* v) {
    float db = 0;
    if (v) v->GetMasterVolumeLevel(&db);
    return db;
}
void setDecibels(IAudioEndpointVolume* v, float db) {
    float low = -96, high = 0, step = 0;
    if (!v) return;
    v->GetVolumeRange(&low, &high, &step);
    v->SetMasterVolumeLevel(std::clamp(db, low, std::min(high, 0.0f)), &kOwnChange);
}

std::wstring text(const wchar_t* name) {
    wchar_t b[200];
    DWORD size = sizeof b;
    return RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_SZ, nullptr, b, &size) ? L"" : b;
}
DWORD number(const wchar_t* name) {
    DWORD v = 0, size = 4;
    RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v;
}
void put(const wchar_t* name, const std::wstring& v) { RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_SZ, v.c_str(), static_cast<DWORD>((v.size() + 1) * 2)); }
void put(const wchar_t* name, DWORD v) { RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_DWORD, &v, 4); }
void put(const wchar_t* name, float v) { put(name, std::to_wstring(v)); }
float real(const wchar_t* name) { return static_cast<float>(_wtof(text(name).c_str())); }

std::wstring ownPath() {
    wchar_t b[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, b, MAX_PATH * 2);
    return b;
}
bool ownerAlive() {
    const DWORD pid = number(L"Owner");
    if (pid == GetCurrentProcessId()) return false;  // a number reused after a restart
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid) : nullptr;
    if (!p) return false;
    wchar_t name[MAX_PATH * 2] = {};
    DWORD n = MAX_PATH * 2;
    const bool alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT && QueryFullProcessImageNameW(p, 0, name, &n) && std::wstring(name).find(L"PlainEQ") != std::wstring::npos;
    CloseHandle(p);
    return alive;
}

// Whether another program is playing directly to this output.
bool othersPlay(const std::wstring& guid) {
    ComPtr<IAudioSessionManager2> m;
    ComPtr<IAudioSessionEnumerator> all;
    int n = 0;
    const auto d = deviceOf(guid);
    if (!d || FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &m)) || FAILED(m->GetSessionEnumerator(&all)) || FAILED(all->GetCount(&n))) return true;
    for (int i = 0; i < n; ++i) {
        ComPtr<IAudioSessionControl> c;
        ComPtr<IAudioSessionControl2> c2;
        AudioSessionState state = AudioSessionStateInactive;
        DWORD pid = 0;
        if (FAILED(all->GetSession(i, &c)) || FAILED(c->GetState(&state)) || state != AudioSessionStateActive || FAILED(c.As(&c2))) continue;
        c2->GetProcessId(&pid);
        if (pid != GetCurrentProcessId()) return true;
    }
    return false;
}

// Hands the loudness over from the spare output's volume control to the real output, and remembers
// how it was, so that the next start has the full range again. An output that is unplugged by now
// keeps its level (reference); what it should be is noted for when it comes back.
void settleLoudness(const std::wstring& spare, const std::wstring& listen, bool muted, float reference) {
    const auto a = volumeOf(spare), b = volumeOf(listen);
    if (!a || listen.empty()) return;
    const float lowered = std::min(decibels(a.Get()), 0.0f);
    float left = reference;
    if (b) {
        reference = decibels(b.Get());
        if (lowered < -0.05f) setDecibels(b.Get(), reference + lowered);
        if (muted) b->SetMute(TRUE, &kOwnChange);
        left = decibels(b.Get());
    } else if (reference > 0) {
        return;
    }
    put((L"Loudest" + listen).c_str(), reference);
    put((L"Left" + listen).c_str(), left);
    put((L"Level" + listen).c_str(), reference + lowered);
}

constexpr float kUnknown = 1;  // decibels; real levels are never above 0

void putBack(const std::wstring& spare, const std::wstring& listen, bool muted, float reference) {
    settleLoudness(spare, listen, muted, reference);
    const bool media = same(standardOutput(), spare), calls = number(L"Calls") && same(standardOutput(true), spare);
    if (media || calls) {
        std::wstring to = isActive(listen) ? listen : L"";
        if (to.empty()) {  // unplugged: anything but the silent one
            ComPtr<IMMDeviceEnumerator> e;
            ComPtr<IMMDeviceCollection> all;
            UINT n = 0;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e))) && SUCCEEDED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all))) all->GetCount(&n);
            for (UINT i = 0; i < n && to.empty(); ++i) {
                ComPtr<IMMDevice> d;
                PWSTR id = nullptr;
                if (FAILED(all->Item(i, &d)) || FAILED(d->GetId(&id))) continue;
                const std::wstring s = id;
                CoTaskMemFree(id);
                const std::wstring guid = s.substr(std::min(s.size(), s.rfind(L'{')));
                if (!same(guid, spare)) to = guid;
            }
        }
        if (!to.empty()) makeStandard(to, media, calls);
    }
    if (auto v = volumeOf(spare); v && !text(L"SpareVolume").empty()) {
        v->SetMasterVolumeLevelScalar(std::clamp(real(L"SpareVolume"), 0.0f, 1.0f), &kOwnChange);
        v->SetMute(number(L"SpareMute") != 0, &kOwnChange);
    }
    BYTE format[256];  // the sample rate, if it was changed
    DWORD size = sizeof format;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, (L"Format" + spare).c_str(), RRF_RT_REG_BINARY, nullptr, format, &size) == ERROR_SUCCESS && size >= sizeof(WAVEFORMATEX)) {
        const auto p = policy();
        if (p && SUCCEEDED(p->SetDeviceFormat(idOf(spare).c_str(), reinterpret_cast<WAVEFORMATEX*>(format), nullptr))) RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, (L"Format" + spare).c_str());
    }
    put(L"Engaged", DWORD{0});
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunOnce, L"PlainEQ");
}

double seconds() {
    static const double f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return 1.0 / static_cast<double>(x.QuadPart); }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * f;
}

bool isFloat(const WAVEFORMATEX* f) {
    if (f->wBitsPerSample != 32) return false;
    return f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
}

struct Event {
    HANDLE h = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Event() { CloseHandle(h); }
};

}  // namespace

// ---------------------------------------------------------------------------
// Sound path

void Path::start(const std::wstring& spare, const std::wstring& listen) {
    stop();
    spare_ = spare, listen_ = listen;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { run(); });
}
void Path::stop() {
    if (thread_.joinable()) {
        SetEvent(stop_);
        thread_.join();
    }
    if (stop_) CloseHandle(stop_);
    stop_ = nullptr;
    connected_ = false;
}

void Path::run() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
    DWORD task = 0;
    HANDLE priority = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    // An output that is unplugged or gets another format ends the session; try again until it works.
    while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
        const bool worked = session();
        connected_ = false;
        if (WaitForSingleObject(stop_, worked ? 50 : 400) == WAIT_OBJECT_0) break;
    }
    if (priority) AvRevertMmThreadCharacteristics(priority);
    CoUninitialize();
}

bool Path::session() {
    ComPtr<IAudioClient> in, out;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    Format format, native;
    Event arrived, wanted;
    const auto from = deviceOf(spare_), to = deviceOf(listen_);
    if (!from || !to || FAILED(from->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &in)) || FAILED(to->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &out))) return false;
    if (FAILED(in->GetMixFormat(&format.f)) || FAILED(out->GetMixFormat(&native.f)) || !isFloat(format.f)) return false;
    const int channels = format.f->nChannels;
    const double rate = format.f->nSamplesPerSec;
    if (channels < 1 || channels > 8) return false;
    const bool convert = native.f->nSamplesPerSec != format.f->nSamplesPerSec || native.f->nChannels != channels || !isFloat(native.f);
    REFERENCE_TIME periodTime = 100000;
    out->GetDevicePeriod(&periodTime, nullptr);
    if (FAILED(in->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 2000000, 0, format.f, nullptr))) return false;
    if (FAILED(out->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (convert ? AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY : 0), 0, 0, format.f, nullptr))) return false;
    UINT32 size = 0;
    if (FAILED(in->SetEventHandle(arrived.h)) || FAILED(out->SetEventHandle(wanted.h)) || FAILED(in->GetService(IID_PPV_ARGS(&capture))) || FAILED(out->GetService(IID_PPV_ARGS(&render))) ||
        FAILED(out->GetBufferSize(&size)))
        return false;
    const UINT32 period = std::min(size, static_cast<UINT32>(std::lround(rate * static_cast<double>(periodTime) / 1e7)));

    Bridge bridge;
    const std::wstring drift = L"Drift" + spare_ + listen_;  // remembered, so that it is right from the start
    bridge.prepare(channels, rate, real(drift.c_str()));
    const bool altered = driverLoopback(spare_).value_or(false);
    drift_ = bridge.drift();
    eq::Processor engine;
    eq::Settings settings;
    live::SettingsReader reader;
    live::Mapping<live::StatusPage> status;
    reader.open(listen_);
    reader.read(settings);
    engine.prepare(rate, channels);
    engine.set(settings);
    if (status.open(live::statusPath(listen_), true, true)) {
        live::StatusPage* p = status.get();
        p->magic = live::kMagic, p->version = live::kVersion;
        p->sampleRate = static_cast<uint32_t>(rate), p->channels = static_cast<uint32_t>(channels);
        p->starts.fetch_add(1);
        p->running.store(1);
        status.keepInMemory();
    }
    if (FAILED(in->Start())) return false;
    delay_ = (bridge.delay() + period / rate) * 1000;  // expected; measured once something plays
    sameRate_ = native.f->nSamplesPerSec == format.f->nSamplesPerSec;
    connected_ = true;

    bool pending = false, playing = false, jumps = false;
    float gain = gain_;
    double lastSound = seconds();
    const HANDLE events[] = {stop_, arrived.h, wanted.h};
    for (;;) {
        const DWORD which = WaitForMultipleObjects(3, events, FALSE, playing ? 200 : INFINITE);
        if (which == WAIT_OBJECT_0) break;
        const double now = seconds();

        UINT32 packet = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = capture->GetNextPacketSize(&packet)) && packet) {
            BYTE* data;
            UINT32 frames;
            DWORD flags = 0;
            if (FAILED(hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            bridge.push(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<const float*>(data), static_cast<int>(frames), now);
            capture->ReleaseBuffer(frames);
            lastSound = now;
            if (!playing) {  // the real output only runs while something is playing
                BYTE* first;
                if (FAILED(hr = render->GetBuffer(period, &first))) break;
                render->ReleaseBuffer(period, AUDCLNT_BUFFERFLAGS_SILENT);
                if (FAILED(hr = out->Start())) break;
                playing = true;
            }
        }
        if (FAILED(hr)) break;
        if (!playing) continue;

        UINT32 queued = 0;
        if (FAILED(out->GetCurrentPadding(&queued))) break;
        if (queued >= period) continue;
        const int frames = static_cast<int>(period - queued);
        BYTE* buffer;
        if (FAILED(render->GetBuffer(frames, &buffer))) break;
        auto* x = reinterpret_cast<float*>(buffer);
        if (jumps_ != jumps) bridge.jumps(jumps = jumps_);
        bridge.pull(x, frames, now);

        if (reader.read(settings)) pending = true;
        if (pending && engine.idle()) {
            engine.set(settings);
            pending = false;
        }
        if (engine.bitExact()) engine.copied();
        else engine.process(frames, [&](int c, int f) { return static_cast<double>(x[f * channels + c]); }, [&](int c, int f, double v) { x[f * channels + c] = static_cast<float>(v); });
        if (tap) tap(x, frames, channels);
        const uint64_t tick = GetTickCount64();
        const bool watched = status && reader.watched(tick);
        if (watched) status.get()->sound.write(frames, channels, [&](int c, int f) { return x[f * channels + c]; });
        const float goal = gain_;
        if (gain != 1.0f || goal != 1.0f) {
            const float step = 1.0f / static_cast<float>(rate * 0.01);
            for (int f = 0; f < frames; ++f) {
                gain = goal > gain ? std::min(goal, gain + step) : std::max(goal, gain - step);
                for (int c = 0; c < channels; ++c) x[f * channels + c] *= gain;
            }
        }
        if (watched) {
            live::StatusPage* p = status.get();
            float top = 0;
            for (int i = 0; i < frames * channels; ++i) top = std::max(top, std::fabs(x[i]));
            float seen = p->peak.load();
            while (top > seen && !p->peak.compare_exchange_weak(seen, top)) {
            }
            p->bitExact.store(engine.bitExact() && bridge.exact() && !altered);
            if (now - lastSound < 0.3) p->processTick.store(tick);
        }
        if (FAILED(render->ReleaseBuffer(frames, 0))) break;
        delay_ = bridge.delay() * 1000;
        correction_ = bridge.correction(), gaps_ = bridge.gaps(), jumped_ = bridge.jumped(), waiting_ = bridge.waiting(), drift_ = bridge.drift();

        if (now - lastSound > 3 && !bridge.playing()) {  // let the devices, and the computer, sleep
            out->Stop();
            out->Reset();
            bridge.reset();
            playing = false;
        }
    }
    in->Stop();
    out->Stop();
    if (spare_ != listen_ && bridge.drift() != 0) put(drift.c_str(), static_cast<float>(bridge.drift()));
    if (status) status.get()->running.store(0);
    return true;
}

// ---------------------------------------------------------------------------
// Windows side

std::optional<bool> driverLoopback(const std::wstring& guid) {
    const auto d = deviceOf(guid);
    ComPtr<IAudioClient2> c;
    if (!d || FAILED(d->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, &c))) return {};
    // Only Windows' own copy can be had after the volume control. Nothing is opened here, only asked.
    AudioClientProperties p{sizeof p, FALSE, AudioCategory_Other, static_cast<AUDCLNT_STREAMOPTIONS>(8)};  // POST_VOLUME_LOOPBACK
    const HRESULT hr = c->SetClientProperties(&p);
    if (SUCCEEDED(hr)) return false;
    if (hr == AUDCLNT_ERR(0x043)) return true;  // AUDCLNT_E_POST_VOLUME_LOOPBACK_UNSUPPORTED
    return {};
}

std::wstring standardOutput(bool calls) {
    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDevice> d;
    PWSTR id = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e))) || FAILED(e->GetDefaultAudioEndpoint(eRender, calls ? eCommunications : eMultimedia, &d)) || FAILED(d->GetId(&id))) return {};
    std::wstring s = id;
    CoTaskMemFree(id);
    s = s.substr(std::min(s.size(), s.rfind(L'{')));
    CharLowerW(s.data());
    return s;
}

bool makeStandard(const std::wstring& guid, bool media, bool calls) {
    const auto p = policy();
    if (!p) return false;
    bool ok = true;
    for (const auto& [wanted, role] : {std::pair{media, eConsole}, {media, eMultimedia}, {calls, eCommunications}})
        if (wanted && FAILED(p->SetDefaultEndpoint(idOf(guid).c_str(), role))) ok = false;
    return ok;
}

bool canBeSilenced(const std::wstring& guid) {
    DWORD support = 0;
    const auto v = volumeOf(guid);
    return v && SUCCEEDED(v->QueryHardwareSupport(&support)) && (support & ENDPOINT_HARDWARE_SUPPORT_MUTE);
}

bool isActive(const std::wstring& guid) {
    DWORD state = 0;
    const auto d = deviceOf(guid);
    return d && SUCCEEDED(d->GetState(&state)) && state == DEVICE_STATE_ACTIVE;
}

struct Detour::Watch final : IAudioEndpointVolumeCallback {
    LONG references = 1;
    std::function<void(bool, bool)> changed;
    std::atomic<float> level{1};
    ComPtr<IAudioEndpointVolume> volume;
    STDMETHODIMP QueryInterface(REFIID iid, void** o) override {
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IAudioEndpointVolumeCallback)) return *o = nullptr, E_NOINTERFACE;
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
    STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA d) override {
        const float before = level.exchange(d->fMasterVolume);
        if (d->guidEventContext != kOwnChange) changed(d->bMuted != FALSE, std::fabs(before - d->fMasterVolume) > 1e-4f);
        return S_OK;
    }
};

bool Detour::begin(const std::wstring& spare, const std::wstring& listen, bool keepSilent) {
    if (active()) end();
    repair();
    const auto v = volumeOf(spare);
    if (!v || same(spare, listen)) return false;
    float before = 1;
    BOOL wasMuted = FALSE;
    v->GetMasterVolumeLevelScalar(&before);
    v->GetMute(&wasMuted);
    put(L"Spare", spare);
    put(L"SpareVolume", before);
    put(L"SpareMute", static_cast<DWORD>(wasMuted));
    put(L"Owner", GetCurrentProcessId());
    put(L"Listen", listen);
    put(L"Muted", DWORD{0});
    put(L"Calls", DWORD{0});
    put(L"Engaged", DWORD{1});
    const std::wstring command = L"\"" + ownPath() + L"\" --repair";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunOnce, L"PlainEQ", REG_SZ, command.c_str(), static_cast<DWORD>((command.size() + 1) * 2));
    spare_ = spare;
    listen_.clear();
    keptSilent_ = keepSilent && canBeSilenced(spare);
    DWORD support = 0;
    v->QueryHardwareSupport(&support);
    hardwareVolume_ = (support & ENDPOINT_HARDWARE_SUPPORT_VOLUME) != 0;
    if (keptSilent_) v->SetMute(TRUE, &kOwnChange);  // before anything can play there
    if (!listenOn(listen)) {
        end();
        return false;
    }
    watch_ = new Watch;
    watch_->changed = volumeKeys_;
    watch_->volume = v;
    v->GetMasterVolumeLevelScalar(&before);
    watch_->level = before;
    v->RegisterControlChangeNotify(watch_);
    return true;
}

bool Detour::listenOn(const std::wstring& listen) {
    if (!active() || same(listen, spare_)) return false;
    // Communication programs move along if they use the same output; a separate headset stays separate.
    // Installing a virtual cable often makes it the output for everything; then both move, too.
    const bool taken = listen_.empty() && same(standardOutput(), spare_) && same(standardOutput(true), spare_);
    const bool calls = taken || same(standardOutput(true), listen);
    if (calls) put(L"Calls", DWORD{1});
    if ((calls || !same(standardOutput(), spare_)) && !makeStandard(spare_, true, calls)) return false;
    if (!same(listen, listen_)) {
        if (!listen_.empty()) settleLoudness(spare_, listen_, muted_, reference_);
        attach(listen);
        triedRate_ = 0;
    }
    matchRate();
    return true;
}

// The spare output follows the sample rate of the real one, so that Windows has nothing to convert.
void Detour::matchRate() {
    const auto p = policy();
    Format wanted, own;
    if (!p || FAILED(p->GetDeviceFormat(idOf(listen_).c_str(), 0, &wanted.f)) || FAILED(p->GetDeviceFormat(idOf(spare_).c_str(), 0, &own.f)) || !wanted.f || !own.f) return;
    const DWORD rate = wanted.f->nSamplesPerSec;
    if (own.f->nSamplesPerSec == rate || triedRate_ == rate) return;  // once is enough if it cannot do it
    triedRate_ = rate;
    const std::wstring name = L"Format" + spare_;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name.c_str(), RRF_RT_REG_BINARY, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name.c_str(), REG_BINARY, own.f, sizeof(WAVEFORMATEX) + own.f->cbSize);
    own.f->nSamplesPerSec = rate;
    own.f->nAvgBytesPerSec = rate * own.f->nBlockAlign;
    p->SetDeviceFormat(idOf(spare_).c_str(), own.f, nullptr);
}

double Detour::gain() const {
    if (muted_) return 0;
    const auto v = hardwareVolume_ ? volumeOf(spare_) : nullptr;
    float low = 0, high = 0, step = 0;
    if (!v || FAILED(v->GetVolumeRange(&low, &high, &step))) return 1;
    const double db = decibels(v.Get()) - std::min(high, 0.0f);
    return db > -0.01 ? 1 : db <= low + 0.01 ? 0 : std::pow(10, db / 20);
}

void Detour::attach(const std::wstring& listen) {
    listen_ = listen;
    put(L"Listen", listen);
    const auto a = volumeOf(spare_), b = volumeOf(listen);
    if (!a) return;
    BOOL muted = FALSE;
    if (b) b->GetMute(&muted);
    setMuted(muted != FALSE);
    a->SetMute(keptSilent_ || muted_, &kOwnChange);
    // The volume control starts at 100 %, which is as loud as this output was. If the output is still
    // as PlainEQ left it, the previous range comes back instead; but only once the programs have moved
    // over, because what plays directly to this output becomes louder then.
    const float now = b ? std::min(decibels(b.Get()), 0.0f) : kUnknown;
    reference_ = now;
    float slider = 0;
    if (b && !text((L"Left" + listen).c_str()).empty() && std::fabs(now - real((L"Left" + listen).c_str())) < 0.3f) {
        const float loudest = std::min(real((L"Loudest" + listen).c_str()), 0.0f);
        bool widen = loudest > now + 0.05f;
        for (int i = 0; widen && othersPlay(listen); ++i) {
            if (i == 15) widen = false;
            else Sleep(50);
        }
        if (widen) reference_ = loudest;
        slider = std::min(real((L"Level" + listen).c_str()) - reference_, 0.0f);
    }
    if (slider < -0.05f) setDecibels(a.Get(), slider);
    else a->SetMasterVolumeLevelScalar(1.0f, &kOwnChange);
    if (b && reference_ > now) setDecibels(b.Get(), reference_);
    if (b && muted) b->SetMute(FALSE, &kOwnChange);
}

void Detour::setMuted(bool on) {
    muted_ = on;
    put(L"Muted", static_cast<DWORD>(on));
}

void Detour::end() {
    if (watch_) {
        watch_->volume->UnregisterControlChangeNotify(watch_);
        watch_->Release();
        watch_ = nullptr;
    }
    if (active()) putBack(spare_, listen_, muted_, reference_);
    spare_.clear();
    listen_.clear();
    muted_ = false;
}

void Detour::keysPressed(bool nowMuted, bool volumeMoved) {
    if (!active()) return;
    if (!keptSilent_) return setMuted(nowMuted);
    if (nowMuted) return;  // still silent, as it should be
    setMuted(volumeMoved ? false : !muted_);  // the mute key only ever unmutes an output that is kept mute
    if (auto v = volumeOf(spare_)) v->SetMute(TRUE, &kOwnChange);
}

double Detour::loudest() const {
    float x = 1;
    if (auto v = volumeOf(listen_)) v->GetMasterVolumeLevelScalar(&x);
    return x * 100.0;
}
void Detour::setLoudest(double percent) {
    if (auto v = volumeOf(listen_)) {
        v->SetMasterVolumeLevelScalar(static_cast<float>(std::clamp(percent, 0.0, 100.0) / 100), &kOwnChange);
        reference_ = std::min(decibels(v.Get()), 0.0f);
    }
}

bool repair() {
    if (!number(L"Engaged") || ownerAlive()) return false;
    const std::wstring spare = text(L"Spare"), listen = text(L"Listen");
    if (spare.empty()) return false;
    putBack(spare, listen, number(L"Muted") != 0, kUnknown);
    return true;
}

void startGuard() {
    std::wstring command = L"\"" + ownPath() + L"\" --guard " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

int guard(DWORD processId) {
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, processId);
    if (p) {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        WaitForSingleObject(p, INFINITE);
        CloseHandle(p);
    }
    if (number(L"Owner") == processId) repair();
    return 0;
}

}  // namespace route
