// A small VST3 host: loads the real PlainEQ.vst3 and uses it the way a DAW does.
// vst3_tests <PlainEQ.vst3> [folder for pictures of the editor]
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../src/core/eq.h"
#include "../src/core/preset.h"
#include "../src/vst3/vst3.h"
#include "check.h"

using namespace vst;

template <class Base> struct Counted : Base {
    long refs = 1;
    tresult __stdcall queryInterface(const TUID id, void** o) override {
        if (same(id, FUnknown::iid) || same(id, Base::iid)) return *o = this, ++refs, kResultOk;
        return *o = nullptr, kNoInterface;
    }
    uint32 __stdcall addRef() override { return ++refs; }
    uint32 __stdcall release() override { return --refs; }
};

struct Stream : Counted<IBStream> {
    std::string data;
    size_t at = 0;
    tresult __stdcall read(void* b, int32 n, int32* done) override {
        const size_t k = std::min<size_t>(n, std::min<size_t>(777, data.size() - at));  // hosts may return less than asked
        memcpy(b, data.data() + at, k);
        at += k;
        if (done) *done = static_cast<int32>(k);
        return kResultOk;
    }
    tresult __stdcall write(void* b, int32 n, int32* done) override {
        data.append(static_cast<char*>(b), n);
        if (done) *done = n;
        return kResultOk;
    }
    tresult __stdcall seek(int64 p, int32, int64*) override { return at = static_cast<size_t>(p), kResultOk; }
    tresult __stdcall tell(int64* p) override { return *p = static_cast<int64>(at), kResultOk; }
};

struct Handler : Counted<IComponentHandler> {
    std::map<ParamID, double> edits;
    int open = 0, begun = 0;
    tresult __stdcall beginEdit(ParamID) override { return ++open, ++begun, kResultOk; }
    tresult __stdcall performEdit(ParamID id, double v) override { return edits[id] = v, open == 1 ? kResultOk : kResultFalse; }
    tresult __stdcall endEdit(ParamID) override { return --open, kResultOk; }
    tresult __stdcall restartComponent(int32) override { return kResultOk; }
};

struct Queue : Counted<IParamValueQueue> {
    ParamID id = 0;
    double v = 0;
    ParamID __stdcall getParameterId() override { return id; }
    int32 __stdcall getPointCount() override { return 1; }
    tresult __stdcall getPoint(int32, int32& o, double& value) override { return o = 0, value = v, kResultOk; }
    tresult __stdcall addPoint(int32, double, int32&) override { return kResultFalse; }
};
struct Changes : Counted<IParameterChanges> {
    std::vector<Queue> q;
    int32 __stdcall getParameterCount() override { return static_cast<int32>(q.size()); }
    IParamValueQueue* __stdcall getParameterData(int32 i) override { return &q[i]; }
    IParamValueQueue* __stdcall addParameterData(const ParamID&, int32&) override { return nullptr; }
    void add(ParamID id, double v) { q.emplace_back(), q.back().id = id, q.back().v = v; }
};

static IPluginFactory* g_factory;
static PClassInfo g_class;

struct Instance {
    IComponent* c = nullptr;
    IAudioProcessor* p = nullptr;
    IEditController* e = nullptr;
    Handler handler;
    Instance() {
        g_factory->createInstance(g_class.cid, reinterpret_cast<const char*>(&IComponent::iid), reinterpret_cast<void**>(&c));
        c->initialize(nullptr);
        c->queryInterface(reinterpret_cast<const char*>(&IAudioProcessor::iid), reinterpret_cast<void**>(&p));
        c->queryInterface(reinterpret_cast<const char*>(&IEditController::iid), reinterpret_cast<void**>(&e));
        e->setComponentHandler(&handler);
    }
    ~Instance() {
        c->terminate();
        e->release();
        p->release();
        CHECK(c->release() == 0, "the plugin was not freed");
        CHECK(handler.refs == 1, "the component handler was not released");
    }
    void start(double rate, int channels, bool wide) {
        SpeakerArrangement a = (1ull << channels) - 1;
        CHECK(p->setBusArrangements(&a, 1, &a, 1) == kResultTrue, "%d channels refused", channels);
        ProcessSetup s{0, wide ? kSample64 : kSample32, 512, rate};
        CHECK(p->canProcessSampleSize(s.symbolicSampleSize) == kResultTrue, "sample size refused");
        CHECK(p->setupProcessing(s) == kResultOk, "setup refused");
        c->activateBus(kAudio, kInput, 0, 1);
        c->activateBus(kAudio, kOutput, 0, 1);
        c->setActive(1);
        p->setProcessing(1);
    }
    void stop() {
        p->setProcessing(0);
        c->setActive(0);
    }
    template <class T> std::vector<std::vector<T>> run(std::vector<std::vector<T>> x, bool inPlace, Changes* changes = nullptr, uint64 silence = 0) {
        const int ch = static_cast<int>(x.size()), total = static_cast<int>(x[0].size());
        std::vector<std::vector<T>> y(ch, std::vector<T>(total, static_cast<T>(9)));
        if (inPlace) y = x;
        const int blocks[] = {512, 1, 64, 333, 480, 7};
        for (int at = 0, k = 0; at < total; ++k) {
            const int n = std::min(blocks[k % 6], total - at);
            T *in[8], *out[8];
            for (int c2 = 0; c2 < ch; ++c2) out[c2] = y[c2].data() + at, in[c2] = inPlace ? out[c2] : x[c2].data() + at;
            AudioBusBuffers bi{ch, silence, {}}, bo{ch, 0, {}};
            if constexpr (sizeof(T) == 8) bi.channelBuffers64 = in, bo.channelBuffers64 = out;
            else bi.channelBuffers32 = in, bo.channelBuffers32 = out;
            ProcessData d{0, sizeof(T) == 8 ? kSample64 : kSample32, n, 1, 1, &bi, &bo, at == 0 ? changes : nullptr, nullptr, nullptr, nullptr, nullptr};
            p->process(d);
            at += n;
        }
        return y;
    }
};

template <class T> static std::vector<std::vector<T>> noise(int channels, int n, bool wild) {
    std::mt19937_64 r(7);
    std::vector<std::vector<T>> x(channels, std::vector<T>(n));
    std::uniform_real_distribution<double> u(-1, 1);
    for (auto& c : x)
        for (auto& v : c) {
            if (wild) {  // any bit pattern: denormals, -0, infinities
                const uint64_t b = r();
                memcpy(&v, &b, sizeof v);
            } else v = static_cast<T>(u(r));
        }
    return x;
}
template <class T> static bool identical(const std::vector<std::vector<T>>& a, const std::vector<std::vector<T>>& b, size_t from = 0) {
    for (size_t c = 0; c < a.size(); ++c)
        if (memcmp(a[c].data() + from, b[c].data() + from, sizeof(T) * (a[c].size() - from))) return false;
    return true;
}

static ParamID band(int b, int which) { return 100 + b * 8 + which; }
static eq::Settings hd490() {
    eq::Settings s;
    const eq::Band b[] = {{1, eq::Peak, 63, -1.2, 1.0}, {1, eq::LowShelf, 105, 5.5, 0.71}, {1, eq::Peak, 1300, -3.0, 1.3}, {1, eq::Peak, 2050, 2.3, 2.0},
                          {1, eq::HighShelf, 3000, 5.0, 0.35}, {1, eq::Peak, 4250, -1.2, 4.0}, {1, eq::Peak, 6300, -2.0, 2.0}, {1, eq::HighShelf, 10000, -4.0, 0.71}};
    for (auto& x : b) s.bands[s.bandCount++] = x;
    return s;
}
static Changes hd490Changes(IEditController* e) {
    Changes c;
    const eq::Settings s = hd490();
    c.add(4, e->plainParamToNormalized(4, s.bandCount));
    for (int i = 0; i < 8; ++i) {
        c.add(band(i, 0), 1);
        c.add(band(i, 1), e->plainParamToNormalized(band(i, 1), s.bands[i].type));
        c.add(band(i, 2), e->plainParamToNormalized(band(i, 2), s.bands[i].freq));
        c.add(band(i, 3), e->plainParamToNormalized(band(i, 3), s.bands[i].gain));
        c.add(band(i, 4), e->plainParamToNormalized(band(i, 4), s.bands[i].q));
    }
    return c;
}

static void factory() {
    PFactoryInfo f{};
    CHECK(g_factory->getFactoryInfo(&f) == kResultOk && !strcmp(f.vendor, "PlainEQ"), "factory info");
    CHECK(g_factory->countClasses() == 1, "class count");
    CHECK(g_factory->getClassInfo(0, &g_class) == kResultOk && !strcmp(g_class.category, "Audio Module Class") && !strcmp(g_class.name, "PlainEQ"), "class info");
    CHECK(g_factory->getClassInfo(1, &g_class) != kResultOk, "class 1 should not exist");
    IPluginFactory3* f3 = nullptr;
    CHECK(g_factory->queryInterface(reinterpret_cast<const char*>(&IPluginFactory3::iid), reinterpret_cast<void**>(&f3)) == kResultOk && f3, "factory 3");
    PClassInfo2 c2{};
    PClassInfoW cw{};
    CHECK(f3->getClassInfo2(0, &c2) == kResultOk && !strcmp(c2.subCategories, "Fx|EQ") && !memcmp(c2.cid, g_class.cid, 16), "class info 2");
    CHECK(f3->getClassInfoUnicode(0, &cw) == kResultOk && !wcscmp(cw.name, L"PlainEQ") && !wcscmp(cw.version, L"" PLAINEQ_VERSION), "class info unicode");
    void* nothing = &c2;
    CHECK(g_factory->createInstance(g_class.cid, reinterpret_cast<const char*>(&IPlugView::iid), &nothing) == kNoInterface && !nothing, "unknown interface must be refused");
    Instance i;
    TUID id;
    CHECK(i.c->getControllerClassId(id) != kResultOk, "the component is its own controller");
    CHECK(i.c->getBusCount(kAudio, kInput) == 1 && i.c->getBusCount(kAudio, kOutput) == 1 && i.c->getBusCount(kEvent, kInput) == 0, "buses");
    BusInfo b{};
    CHECK(i.c->getBusInfo(kAudio, kInput, 0, b) == kResultOk && b.channelCount == 2, "stereo by default");
    CHECK(i.p->getLatencySamples() == 0, "latency must be zero");
}

static void parameters() {
    Instance i;
    std::set<ParamID> ids;
    std::mt19937 r(3);
    int bypass = 0;
    const int count = i.e->getParameterCount();
    CHECK(count == 5 + 32 * 5, "parameter count %d", count);
    for (int k = 0; k < count; ++k) {
        ParameterInfo p{};
        CHECK(i.e->getParameterInfo(k, p) == kResultOk && p.title[0], "parameter %d", k);
        CHECK(ids.insert(p.id).second, "parameter id %u used twice", p.id);
        bypass += (p.flags & ParameterInfo::kIsBypass) != 0;
        CHECK(std::fabs(i.e->getParamNormalized(p.id) - p.defaultNormalizedValue) < 1e-12, "default of %ls", p.title);
        for (int t = 0; t < 60; ++t) {  // every value shown must survive value -> text -> value
            const double n = t == 0 ? 0 : t == 1 ? 1 : std::uniform_real_distribution<double>(0, 1)(r), plain = i.e->normalizedParamToPlain(p.id, n);
            String128 text;
            double back = -1;
            CHECK(i.e->getParamStringByValue(p.id, n, text) == kResultOk && text[0], "text of %ls", p.title);
            CHECK(i.e->getParamValueByString(p.id, text, back) == kResultOk && i.e->normalizedParamToPlain(p.id, back) == plain, "%ls: %ls does not read back", p.title, text);
            CHECK(i.e->normalizedParamToPlain(p.id, i.e->plainParamToNormalized(p.id, plain)) == plain, "%ls: %.6f changed", p.title, plain);
        }
    }
    CHECK(bypass == 1, "exactly one bypass parameter");
    // Automation reported by the host shows up in the controller, without touching the sound twice.
    i.e->setParamNormalized(band(0, 2), i.e->plainParamToNormalized(band(0, 2), 1234.567));
    CHECK(i.e->normalizedParamToPlain(band(0, 2), i.e->getParamNormalized(band(0, 2))) == 1234.567, "1234.567 Hz must stay 1234.567 Hz");
}

template <class T> static void flat() {
    for (double rate : {44100.0, 48000.0, 96000.0, 192000.0})
        for (int ch : {1, 2, 6, 8})
            for (bool inPlace : {false, true}) {
                Instance i;
                i.start(rate, ch, sizeof(T) == 8);
                const auto x = noise<T>(ch, 9000, true);
                CHECK(identical(i.run(x, inPlace), x), "flat is not bit-identical: %.0f Hz, %d ch, %zu bit", rate, ch, sizeof(T) * 8);
                i.stop();
            }
    // Engage the HD490 curve, then the host's bypass: exact again.
    Instance i;
    i.start(48000, 2, sizeof(T) == 8);
    const auto x = noise<T>(2, 24000, false);
    Changes on = hd490Changes(i.e), off;
    CHECK(!identical(i.run(x, false, &on), x), "the curve should be audible");
    off.add(0, 1);
    CHECK(identical(i.run(x, false, &off), x, 4800), "bypass is not bit-identical");
    i.stop();
}

static void curve() {
    for (double rate : {44100.0, 48000.0, 96000.0}) {
        Instance i;
        i.start(rate, 2, true);
        std::vector<std::vector<double>> x(2, std::vector<double>(static_cast<size_t>(rate)));
        Changes on = hd490Changes(i.e);
        i.run(x, false, &on);  // let the crossfade finish
        x[0][0] = x[1][0] = 0.5;
        const auto y = i.run(x, false);
        const eq::Settings s = hd490();
        std::vector<eq::Biquad> f;
        for (uint32_t b = 0; b < s.bandCount; ++b) f.push_back(eq::design(s.bands[b], rate));
        double worst = 0, peak = -100;
        for (double hz = 20; hz < 20000; hz *= 1.03) {
            double re = 0, im = 0;
            for (size_t n = 0; n < y[1].size(); ++n) re += y[1][n] * std::cos(2 * 3.14159265358979323846 * hz * n / rate), im += y[1][n] * std::sin(2 * 3.14159265358979323846 * hz * n / rate);
            const double db = 10 * std::log10((re * re + im * im) / 0.25), want = eq::cascadeDb(f.data(), static_cast<int>(f.size()), hz, rate) - 5.5;
            worst = std::max(worst, std::fabs(db - want));
            peak = std::max(peak, db);
        }
        printf("  HD490 curve through the plugin at %.0f Hz: largest error %.6f dB, highest point %+.4f dB\n", rate, worst, peak);
        CHECK(worst < 0.001, "curve is off by %.6f dB", worst);
        CHECK(peak <= 0, "automatic gain leaves %+.4f dB", peak);
        i.stop();
    }
}

static void state() {
    Stream saved;
    std::vector<std::vector<float>> x = noise<float>(2, 24000, false), first;
    {
        Instance i;
        Stream text;
        text.data = "PlainEQ 1\nPower=1\nAutomaticGain=1\nWorstCase=0\nPreset=My \xC5\x82 preset\n" + preset::toText(hd490(), 0);
        CHECK(i.c->setState(&text) == kResultOk, "state refused");
        i.start(48000, 2, false);
        first = i.run(x, false);
        i.stop();
        CHECK(i.c->getState(&saved) == kResultOk && saved.data.find("My \xC5\x82 preset") != std::string::npos, "preset name lost");
    }
    Instance i;
    CHECK(i.c->setState(&saved) == kResultOk, "own state refused");
    saved.at = 0;
    CHECK(i.e->setComponentState(&saved) == kResultOk, "component state refused");
    CHECK(i.e->normalizedParamToPlain(band(2, 4), i.e->getParamNormalized(band(2, 4))) == 1.3, "Q 1.3 lost");
    CHECK(i.e->normalizedParamToPlain(4, i.e->getParamNormalized(4)) == 8, "band count lost");
    i.start(48000, 2, false);
    CHECK(identical(i.run(x, false), first), "a reloaded project sounds different");
    i.stop();
    Stream junk, again;
    junk.data = "something else entirely";
    CHECK(i.c->setState(&junk) != kResultOk, "junk accepted");
    CHECK(i.c->getState(&again) == kResultOk && again.data == saved.data, "junk changed the settings");
}

static void silence() {
    Instance i;
    i.start(48000, 2, false);
    Changes on = hd490Changes(i.e);
    i.run(noise<float>(2, 24000, false), false, &on);
    std::vector<std::vector<float>> zero(2, std::vector<float>(96000));
    const auto tail = i.run(zero, false, nullptr, 3);
    double early = 0, late = 0;
    for (int k = 0; k < 200; ++k) early = std::max(early, std::fabs(static_cast<double>(tail[0][k])));
    for (int k = 90000; k < 96000; ++k) late = std::max(late, std::fabs(static_cast<double>(tail[0][k])));
    CHECK(early > 0, "the tail was cut off");
    CHECK(late == 0, "silence should end in exact zeros, got %g", late);
    // No input connected
    std::vector<float> l(64, 5.0f), r(64, 5.0f);
    float* out[] = {l.data(), r.data()};
    AudioBusBuffers bo{2, 0, {}};
    bo.channelBuffers32 = out;
    ProcessData d{0, kSample32, 64, 0, 1, nullptr, &bo, nullptr, nullptr, nullptr, nullptr, nullptr};
    CHECK(i.p->process(d) == kResultOk && l[0] == 0 && r[63] == 0, "no input must give silence");
    ProcessData flush{0, kSample32, 0, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    CHECK(i.p->process(flush) == kResultOk, "parameter flush");
    i.stop();
}

static void pump(int ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    MSG m;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) TranslateMessage(&m), DispatchMessageW(&m);
        Sleep(5);
    }
}
static bool picture(HWND h, const std::wstring& file, int& colors) {
    RECT r;
    GetClientRect(h, &r);
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), r.right, r.bottom, 1, 32, BI_RGB}};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    const BOOL ok = PrintWindow(h, dc, PW_CLIENTONLY);
    GdiFlush();
    std::set<uint32_t> seen;
    for (int k = 0; k < r.right * r.bottom; ++k) seen.insert(static_cast<uint32_t*>(bits)[k] & 0xFFFFFF);
    colors = static_cast<int>(seen.size());
    if (!file.empty()) {
        const DWORD size = r.right * r.bottom * 4;
        BITMAPFILEHEADER fh{0x4D42, static_cast<DWORD>(sizeof fh + sizeof(BITMAPINFOHEADER)) + size, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER)};
        HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD done;
        WriteFile(f, &fh, sizeof fh, &done, nullptr);
        WriteFile(f, &bi.bmiHeader, sizeof(BITMAPINFOHEADER), &done, nullptr);
        WriteFile(f, bits, size, &done, nullptr);
        CloseHandle(f);
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}

static void editor(const std::wstring& folder) {
    Instance i;
    i.start(48000, 2, false);
    CHECK(i.e->createView("something") == nullptr, "unknown view type");
    IPlugView* v = i.e->createView("editor");
    CHECK(v != nullptr, "no editor");
    if (!v) return;
    CHECK(v->isPlatformTypeSupported("HWND") == kResultTrue && v->isPlatformTypeSupported("NSView") != kResultTrue, "platform type");
    CHECK(v->canResize() == kResultTrue, "resizable");
    IPlugViewContentScaleSupport* scale = nullptr;
    CHECK(v->queryInterface(reinterpret_cast<const char*>(&IPlugViewContentScaleSupport::iid), reinterpret_cast<void**>(&scale)) == kResultOk, "scaling");
    if (scale) scale->setContentScaleFactor(1), scale->release();
    ViewRect size{};
    v->getSize(&size);
    CHECK(size.right == 1020 && size.bottom == 740, "size %d x %d", size.right, size.bottom);
    ViewRect tiny{0, 0, 10, 10};
    v->checkSizeConstraint(&tiny);
    CHECK(tiny.right >= 900 && tiny.bottom >= 560, "minimum size");
    HWND parent = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT, L"STATIC", L"PlainEQ plugin test", WS_POPUP | WS_CLIPCHILDREN | WS_VISIBLE, 0, 0, size.right, size.bottom, nullptr, nullptr, nullptr, nullptr);
    SetLayeredWindowAttributes(parent, 0, 1, LWA_ALPHA);  // on screen, so it is painted, but not noticeable
    CHECK(v->attached(parent, "HWND") == kResultOk, "attach");
    HWND child = GetWindow(parent, GW_CHILD);
    CHECK(child != nullptr, "no window inside the host window");
    Changes on = hd490Changes(i.e);
    for (auto& q : on.q) i.e->setParamNormalized(q.id, q.v);  // a host reports automation to both sides
    i.run(noise<float>(2, 4800, false), false, &on);
    pump(300);
    i.run(noise<float>(2, 4800, false), false);
    pump(150);
    int colors = 0;
    CHECK(picture(parent, folder.empty() ? L"" : folder + L"\\plugin.bmp", colors) && colors > 50, "the editor drew only %d colors", colors);

    // An edit in the window reaches the host as a complete gesture, and the sound.
    i.handler.edits.clear();
    i.handler.begun = 0;
    const LPARAM middle = MAKELPARAM(480, 200);
    SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, middle);  // a new band on the curve
    SendMessageW(child, WM_LBUTTONUP, 0, middle);
    pump(50);
    CHECK(i.handler.edits.count(4) && i.e->normalizedParamToPlain(4, i.handler.edits[4]) == 9, "the new band was not reported to the host");
    CHECK(i.handler.open == 0 && i.handler.begun > 0, "unbalanced edit gesture");
    ViewRect bigger{0, 0, 1300, 900};
    CHECK(v->onSize(&bigger) == kResultOk, "resize");
    pump(150);
    RECT now;
    GetClientRect(child, &now);
    CHECK(now.right == 1300 && now.bottom == 900, "the window did not follow the resize");
    CHECK(picture(parent, folder.empty() ? L"" : folder + L"\\plugin-large.bmp", colors) && colors > 50, "nothing drawn after resize");
    // The spectrum switch is remembered by the next window.
    auto stored = [] {
        DWORD on = 2, bytes = sizeof on;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\PlainEQ", L"Spectrum", RRF_RT_REG_DWORD, nullptr, &on, &bytes);
        return on;
    };
    auto flip = [&] {
        SendMessageW(GetWindow(parent, GW_CHILD), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(100, 85));
        SendMessageW(GetWindow(parent, GW_CHILD), WM_LBUTTONUP, 0, MAKELPARAM(100, 85));
    };
    const DWORD before = stored();
    flip();
    CHECK(stored() == (before ? 0u : 1u), "the spectrum switch was not stored");
    CHECK(v->removed() == kResultOk && !GetWindow(parent, GW_CHILD), "removed");
    CHECK(v->attached(parent, "HWND") == kResultOk && GetWindow(parent, GW_CHILD), "a second attach");
    pump(150);
    flip();
    CHECK(stored() == (before ? 1u : 0u), "the next window did not remember the spectrum switch");
    if (before == 2) RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\PlainEQ", L"Spectrum");
    v->removed();
    CHECK(v->release() == 0, "the editor was not freed");
    DestroyWindow(parent);
    i.stop();
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HMODULE m = LoadLibraryW(argv[1]);
    CHECK(m, "cannot load the plugin, error %lu", GetLastError());
    if (!m) return report("vst3");
    auto init = reinterpret_cast<bool (*)()>(GetProcAddress(m, "InitDll"));
    auto exit = reinterpret_cast<bool (*)()>(GetProcAddress(m, "ExitDll"));
    auto get = reinterpret_cast<IPluginFactory*(__stdcall*)()>(GetProcAddress(m, "GetPluginFactory"));
    CHECK(init && exit && get && init(), "exports");
    if (!get) return report("vst3");
    g_factory = get();
    factory();
    parameters();
    flat<float>();
    flat<double>();
    curve();
    state();
    silence();
    editor(argc > 2 ? argv[2] : L"");
    CHECK(exit(), "ExitDll");
    CHECK(FreeLibrary(m), "unload");
    return report("vst3");
}
