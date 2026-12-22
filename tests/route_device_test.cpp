// Checks the detour on this computer's real outputs, inaudibly (-80 dB) and without changing
// which output Windows uses. Not part of the automatic tests: it needs two connected outputs.
//   route_device_test "<part of the spare output's name>" "<part of the other output's name>" [seconds [jumps]]
// With a time: noise without any pause, and how much of it arrives bit for bit.
// First the spare output is used for both ends, muted: one clock, so every sample must arrive unchanged.
#include <windows.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <cmath>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "../src/app/devices.h"
#include "../src/app/route.h"
#include "../src/core/live.h"
#include "check.h"

using Microsoft::WRL::ComPtr;

static ComPtr<IAudioClient> client(const std::wstring& guid, DWORD flags, WAVEFORMATEX** f) {
    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioClient> c;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e));
    e->GetDevice((L"{0.0.0.00000000}." + guid).c_str(), &d);
    d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &c);
    c->GetMixFormat(f);
    if (FAILED(c->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 5000000, 0, *f, nullptr))) return nullptr;
    return c;
}
struct Recorder {  // left channel of what an output plays, with the time of every packet
    ComPtr<IAudioClient> c;
    ComPtr<IAudioCaptureClient> r;
    std::vector<float> x;
    std::vector<std::pair<size_t, double>> times;
    int ch = 2;
    double rate = 48000;
    explicit Recorder(const std::wstring& guid) {
        WAVEFORMATEX* f;
        c = client(guid, AUDCLNT_STREAMFLAGS_LOOPBACK, &f);
        ch = f->nChannels, rate = f->nSamplesPerSec;
        c->GetService(IID_PPV_ARGS(&r));
        c->Start();
    }
    void read() {
        UINT32 n;
        while (SUCCEEDED(r->GetNextPacketSize(&n)) && n) {
            BYTE* b;
            DWORD fl;
            UINT64 pos, qpc;
            r->GetBuffer(&b, &n, &fl, &pos, &qpc);
            times.emplace_back(x.size(), static_cast<double>(qpc) / 1e7);
            for (UINT32 i = 0; i < n; ++i) x.push_back(fl & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : reinterpret_cast<float*>(b)[i * ch]);
            r->ReleaseBuffer(n);
        }
    }
    double timeOf(size_t at) const {
        double t = 0;
        for (auto& [start, time] : times) if (start <= at) t = time + static_cast<double>(at - start) / rate;
        return t;
    }
    // Where a stretch of s, starting at s[from], occurs; by correlation, as other sounds may be mixed in.
    long find(const std::vector<float>& s, size_t from, double& match) const {
        long best = -1;
        match = 0;
        for (size_t o = 0; o + 1500 < x.size(); ++o) {
            double xy = 0, xx = 0, yy = 0;
            for (int i = 0; i < 1500; i += 3) xy += x[o + i] * s[from + i], xx += x[o + i] * x[o + i], yy += s[from + i] * s[from + i];
            const double m = xy / std::sqrt(xx * yy + 1e-30);
            if (m > match) match = m, best = static_cast<long>(o);
        }
        return best;
    }
};

static void endless(const std::wstring& spare, const std::wstring& listen, int seconds, bool jumps) {
    std::vector<float> got, sent;
    got.reserve(48000u * (seconds + 2)), sent.reserve(48000u * (seconds + 2));
    route::Path path;
    path.tap = [&](const float* x, int n, int ch) { for (int i = 0; i < n; ++i) got.push_back(x[i * ch]); };
    path.jumps(jumps);
    path.start(spare, listen);
    Sleep(400);
    WAVEFORMATEX* f;
    auto c = client(spare, 0, &f);
    ComPtr<IAudioRenderClient> r;
    c->GetService(IID_PPV_ARGS(&r));
    UINT32 size, pad = 0;
    c->GetBufferSize(&size);
    std::mt19937 g(1);
    std::uniform_int_distribution<int> u(-838, 838);
    const ULONGLONG begin = GetTickCount64();
    bool started = false;
    int corrected = 0;
    for (ULONGLONG next = begin; GetTickCount64() - begin < seconds * 1000ull; Sleep(20)) {
        c->GetCurrentPadding(&pad);
        BYTE* p;
        if (const UINT32 n = size - pad; n && SUCCEEDED(r->GetBuffer(n, &p))) {
            for (UINT32 i = 0; i < n; ++i) {
                sent.push_back(static_cast<float>(u(g) / 8388608.0));
                for (int k = 0; k < f->nChannels; ++k) reinterpret_cast<float*>(p)[i * f->nChannels + k] = sent.back();
            }
            r->ReleaseBuffer(n, 0);
        }
        if (!started) c->Start(), started = true;
        if (GetTickCount64() >= next) {
            next += 1000;
            corrected += path.correction() != 0;
            const auto s = (GetTickCount64() - begin) / 1000;
            if (s % 20 == 2) printf("%4llu s: %+7.1f samples in store, drift %+.2f per second, corrected by %+.0f millionths, delay %.1f ms\n", s, path.waiting(), path.drift(), path.correction(), path.delayMs()), fflush(stdout);
        }
    }
    const uint32_t gaps = path.gaps(), jumped = path.jumped();
    path.stop();
    c->Stop();
    size_t first = 0;
    while (first < got.size() && got[first] == 0) ++first;
    long long same = 0, all = 0, at = 0, blocks = 0;
    auto match = [&](long long i, long long j, int n) { return j >= 0 && j + n <= static_cast<long long>(sent.size()) && !memcmp(&got[i], &sent[j], n * 4); };
    for (long long i = static_cast<long long>(first); i + 32 <= static_cast<long long>(got.size()); i += 32, at += 32, all += 32) {
        if (!match(i, at, 32))  // the delay was changed, or this part was corrected
            for (int d = 1; d < 3000; ++d) {
                const long long there = at + (d & 1 ? d / 2 + 1 : -(d / 2));
                if (match(i, there, 32)) {
                    at = there;
                    break;
                }
            }
        if (match(i, at, 32)) same += 32;
        else ++blocks;
    }
    printf("%d s without a pause: %.3f %% of %.1f s bit-identical, corrected during %d s, %u gaps\n", seconds, 100.0 * same / all, all / 48000.0, corrected, gaps);
    CHECK(gaps == 0, "interrupted");
    if (jumps) printf("jumped %u times; %lld pieces of 32 samples contain a seam\n", jumped, blocks);
    if (jumps) CHECK(corrected == 0 && blocks <= jumped, "more than the seams differs");
    else if (!corrected) CHECK(same >= all - 64, "not identical");
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring spare, listen;
    for (const Device& d : listDevices()) {
        if (d.plugged && d.name.find(argv[1]) != std::wstring::npos) spare = d.guid;
        if (d.plugged && d.name.find(argv[2]) != std::wstring::npos) listen = d.guid;
    }
    if (spare.empty() || listen.empty() || spare == listen) return printf("outputs not found\n"), 2;
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = std::wstring(temp) + L"PlainEQ-route-test";
    CreateDirectoryW(folder.c_str(), nullptr);
    SetEnvironmentVariableW(L"PLAINEQ_DATA", folder.c_str());
    live::SettingsWriter w;
    w.open(listen, true);
    w.store(eq::Settings{});

    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioEndpointVolume> v;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e));
    e->GetDevice((L"{0.0.0.00000000}." + spare).c_str(), &d);
    d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &v);
    float volume;
    v->GetMasterVolumeLevelScalar(&volume);
    v->SetMasterVolumeLevelScalar(1, nullptr);

    if (argc > 3) endless(spare, listen, _wtoi(argv[3]), argc > 4);
    else for (const bool oneClock : {true, false})
    for (int bits : {16, 24}) {
        const std::wstring to = oneClock ? spare : listen;
        printf("%s, %d-bit\n", oneClock ? "one clock" : "two clocks", bits);
        w.open(to, true);
        w.store(eq::Settings{});
        std::vector<float> got, sent;
        std::mutex m;
        size_t until = 0;  // what was handed over while the program was still playing
        std::vector<float> shown;  // what the window's spectrum would get
        route::Path path;
        path.tap = [&](const float* x, int n, int ch) {
            std::lock_guard l(m);
            for (int i = 0; i < n; ++i) got.push_back(x[i * ch]);
        };
        path.gain(oneClock ? 0 : 1);
        path.start(spare, to);
        Sleep(400);
        CHECK(path.connected(), "not connected");
        {
            Recorder a(spare), b(to);
            WAVEFORMATEX* f;
            auto c = client(spare, 0, &f);
            ComPtr<IAudioRenderClient> r;
            c->GetService(IID_PPV_ARGS(&r));
            UINT32 size, pad = 0;
            c->GetBufferSize(&size);
            std::mt19937 g(bits);
            // 16-bit audio cannot be as quiet as -80 dB and still vary, so it is a few steps loud
            const double grid = bits == 16 ? 32768 : 8388608, level = bits == 16 ? 4 : 838;
            std::uniform_int_distribution<int> u(static_cast<int>(-level), static_cast<int>(level));
            const ULONGLONG end = GetTickCount64() + (oneClock ? 11000 : 8000);
            double seen = 0;
            bool started = false;
            while (GetTickCount64() < end) {
                c->GetCurrentPadding(&pad);
                BYTE* p;
                if (const UINT32 n = size - pad; n && SUCCEEDED(r->GetBuffer(n, &p))) {
                    for (UINT32 i = 0; i < n; ++i) {
                        sent.push_back(static_cast<float>(u(g) / grid));
                        for (int k = 0; k < f->nChannels; ++k) reinterpret_cast<float*>(p)[i * f->nChannels + k] = sent.back();
                    }
                    r->ReleaseBuffer(n, 0);
                }
                if (!started) c->Start(), started = true;
                if (a.x.size() < 60000) a.read(), b.read();
                w.watch();  // as an open window does
                if (live::Mapping<live::StatusPage> status; shown.empty() && end - GetTickCount64() < 2000 && status.open(live::statusPath(to), false, false)) {
                    const eq::SoundTap& tap = status.get()->sound;
                    for (uint64_t to_ = tap.written, i = to_ - 2000; i < to_; ++i) shown.push_back(tap.samples[i % eq::SoundTap::kFrames * 2]);
                }
                if (path.waiting() != seen) printf(" %.1f", seen = path.waiting());
                Sleep(5);
            }
            printf("\n");
            {
                std::lock_guard l(m);
                until = got.size();
            }
            c->Stop();
            double ma = 0, mb = 0;
            const long pa = oneClock ? 0 : a.find(sent, 24000, ma), pb = oneClock ? 0 : b.find(sent, 24000, mb);
            if (oneClock) {
            } else if (ma > 0.9 && mb > 0.5) printf("%d-bit: the sound leaves %.1f ms later than without the detour (calculated: %.1f ms)\n", bits, (b.timeOf(pb) - a.timeOf(pa)) * 1000, path.delayMs());
            else printf("%d-bit: delay not measurable (match %.2f / %.2f), calculated %.1f ms\n", bits, ma, mb, path.delayMs());
        }
        const double correction = path.correction();
        const uint32_t gaps = path.gaps();
        path.stop();  // from here on nobody else uses got
        size_t first = 0, same = 0, compared = 0;
        while (first < got.size() && got[first] == 0) ++first;
        while (first < got.size() && first < 48000 * 3 && sent.size() > 0 && memcmp(&got[first], &sent[0], 64 * 4)) ++first;
        for (size_t i = 0; first + i < until && i < sent.size(); ++i, ++compared) same += !memcmp(&got[first + i], &sent[i], 4);
        printf("%d-bit: %zu of %zu samples (%.1f s) bit-identical, clocks evened out by %+.0f millionths, %u gaps\n", bits, same, compared, compared / 48000.0, correction, gaps);
        CHECK(shown.size() == 2000 && std::search(got.begin(), got.end(), shown.begin(), shown.end()) != got.end(), "the spectrum does not get the sound that is played");
        CHECK(gaps <= 1, "interrupted %u times", gaps);
        if (oneClock) CHECK(correction == 0, "one clock, but corrected by %.1f", correction);
        if (correction == 0) CHECK(compared > 48000 * 6 && same == compared, "not identical");
    }
    v->SetMasterVolumeLevelScalar(volume, nullptr);
    return report("route_device_test");
}
