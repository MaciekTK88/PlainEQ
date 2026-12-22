// PlainEQ as a VST3 plugin, for the master channel of a DAW that uses an ASIO output (which
// bypasses Windows and therefore the system-wide equalizer). Same engine, window and presets.
#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "../core/eq.h"
#include "../core/preset.h"
#include "../ui/view.h"
#include "vst3.h"

using namespace vst;

namespace {

constexpr GUID kPluginId = uid(0x8E3F5A1C, 0x47D24B96, 0xA1C05D72, 0x3FB8E604);
std::atomic<long> g_objects{0};

// ---------------------------------------------------------------------------
// Parameters. Values are quantized on the way back, so 0..1 round trips are exact.

enum : ParamID { kBypass = 0, kAuto = 1, kWorst = 2, kPreampId = 3, kBandCount = 4, kFirstBand = 100, kBandStride = 8 };
enum BandParam { kOn, kType, kFreq, kGain, kQ, kBandParams };
constexpr double kTypes = eq::TypeCount;
constexpr int kGlobalParams = 5, kParamCount = kGlobalParams + eq::kMaxBands * kBandParams;

ParamID idAt(int index) {
    if (index < kGlobalParams) return static_cast<ParamID>(index);
    index -= kGlobalParams;
    return kFirstBand + index / kBandParams * kBandStride + index % kBandParams;
}
bool bandParam(ParamID id, int& band, int& which) {
    if (id < kFirstBand) return false;
    band = static_cast<int>(id - kFirstBand) / kBandStride;
    which = static_cast<int>(id - kFirstBand) % kBandStride;
    return band < eq::kMaxBands && which < kBandParams;
}
bool known(ParamID id) {
    int b, w;
    return id < kGlobalParams || bandParam(id, b, w);
}
double logMap(double n, double lo, double hi) { return lo * std::pow(hi / lo, n); }
double logUnmap(double v, double lo, double hi) { return std::log(v / lo) / std::log(hi / lo); }

double toPlain(ParamID id, double n) {
    n = std::isfinite(n) ? std::clamp(n, 0.0, 1.0) : 0.0;
    int b, w;
    if (id == kBandCount) return std::round(n * eq::kMaxBands);
    if (id == kPreampId) return eq::cleanGain(eq::kGainMin + n * (eq::kGainMax - eq::kGainMin));
    if (!bandParam(id, b, w)) return n >= 0.5 ? 1 : 0;
    switch (w) {
    case kType: return std::min<double>(std::floor(n * kTypes), kTypes - 1.0);
    case kFreq: return eq::cleanFreq(logMap(n, eq::kFreqMin, eq::kFreqMax));
    case kGain: return eq::cleanGain(eq::kGainMin + n * (eq::kGainMax - eq::kGainMin));
    case kQ: return eq::cleanQ(logMap(n, eq::kQMin, eq::kQMax));
    default: return n >= 0.5 ? 1 : 0;
    }
}
double toNormalized(ParamID id, double v) {
    int b, w;
    double n = v;
    if (id == kBandCount) n = v / eq::kMaxBands;
    else if (id == kPreampId) n = (v - eq::kGainMin) / (eq::kGainMax - eq::kGainMin);
    else if (bandParam(id, b, w)) {
        if (w == kType) n = v / (kTypes - 1.0);
        else if (w == kFreq) n = logUnmap(std::max(v, eq::kFreqMin), eq::kFreqMin, eq::kFreqMax);
        else if (w == kGain) n = (v - eq::kGainMin) / (eq::kGainMax - eq::kGainMin);
        else if (w == kQ) n = logUnmap(std::max(v, eq::kQMin), eq::kQMin, eq::kQMax);
    }
    return std::clamp(n, 0.0, 1.0);
}
double plainOf(const eq::Settings& s, ParamID id) {
    int b, w;
    switch (id) {
    case kBypass: return s.power ? 0 : 1;
    case kAuto: return s.autoGain;
    case kWorst: return s.worstCase;
    case kPreampId: return s.preamp;
    case kBandCount: return s.bandCount;
    }
    if (!bandParam(id, b, w)) return 0;
    const eq::Band& x = s.bands[b];
    return w == kOn ? x.on : w == kType ? x.type : w == kFreq ? x.freq : w == kGain ? x.gain : x.q;
}
void setPlain(eq::Settings& s, ParamID id, double v) {
    int b, w;
    switch (id) {
    case kBypass: s.power = v < 0.5; return;
    case kAuto: s.autoGain = v >= 0.5; return;
    case kWorst: s.worstCase = v >= 0.5; return;
    case kPreampId: s.preamp = v; return;
    case kBandCount: s.bandCount = static_cast<uint32_t>(std::clamp(v, 0.0, static_cast<double>(eq::kMaxBands))); return;
    }
    if (!bandParam(id, b, w)) return;
    eq::Band& x = s.bands[b];
    if (w == kOn) x.on = v >= 0.5;
    else if (w == kType) x.type = static_cast<uint32_t>(v);
    else if (w == kFreq) x.freq = v;
    else if (w == kGain) x.gain = v;
    else x.q = v;
}

std::string utf8(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    return s;
}
std::wstring wide(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    return w;
}
template <size_t N> void copy(char (&to)[N], const char* from) { strncpy_s(to, from, _TRUNCATE); }
template <size_t N> void copy(char16 (&to)[N], const wchar_t* from) { wcsncpy_s(to, from, _TRUNCATE); }

// ---------------------------------------------------------------------------

class Plugin;

class View final : public IPlugView, public IPlugViewContentScaleSupport {
public:
    explicit View(Plugin& p);
    ~View();
    tresult __stdcall queryInterface(const TUID id, void** object) override {
        if (same(id, FUnknown::iid) || same(id, IPlugView::iid)) *object = static_cast<IPlugView*>(this);
        else if (same(id, IPlugViewContentScaleSupport::iid)) *object = static_cast<IPlugViewContentScaleSupport*>(this);
        else return *object = nullptr, kNoInterface;
        addRef();
        return kResultOk;
    }
    uint32 __stdcall addRef() override { return ++references_; }
    uint32 __stdcall release() override {
        const uint32 n = --references_;
        if (!n) delete this;
        return n;
    }
    tresult __stdcall isPlatformTypeSupported(FIDString type) override { return type && !strcmp(type, "HWND") ? kResultTrue : kResultFalse; }
    tresult __stdcall attached(void* parent, FIDString type) override;
    tresult __stdcall removed() override {
        view_.reset();
        return kResultOk;
    }
    tresult __stdcall onWheel(float) override { return kResultFalse; }  // the window gets its own messages
    tresult __stdcall onKeyDown(char16, int16_t, int16_t) override { return kResultFalse; }
    tresult __stdcall onKeyUp(char16, int16_t, int16_t) override { return kResultFalse; }
    tresult __stdcall getSize(ViewRect* r) override {
        if (!r) return kInvalidArgument;
        *r = {0, 0, width_, height_};
        return kResultOk;
    }
    tresult __stdcall onSize(ViewRect* r) override {
        if (!r) return kInvalidArgument;
        width_ = r->right - r->left;
        height_ = r->bottom - r->top;
        if (view_) SetWindowPos(view_->hwnd(), nullptr, 0, 0, width_, height_, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
        return kResultOk;
    }
    tresult __stdcall onFocus(TBool) override { return kResultOk; }
    tresult __stdcall setFrame(IPlugFrame* frame) override {
        frame_ = frame;
        return kResultOk;
    }
    tresult __stdcall canResize() override { return kResultTrue; }
    tresult __stdcall checkSizeConstraint(ViewRect* r) override {
        if (!r) return kInvalidArgument;
        r->right = std::max(r->right, r->left + pixels(EqView::kMinWidth));
        r->bottom = std::max(r->bottom, r->top + pixels(EqView::kMinHeight));
        return kResultTrue;
    }
    tresult __stdcall setContentScaleFactor(float factor) override {
        if (!(factor >= 0.5f && factor <= 8.0f)) return kInvalidArgument;
        const float ratio = factor / scale_;
        scale_ = factor;
        width_ = static_cast<int>(width_ * ratio + 0.5f);
        height_ = static_cast<int>(height_ * ratio + 0.5f);
        if (view_) {
            view_->setScale(scale_);
            ViewRect r{0, 0, width_, height_};
            if (frame_ && ratio != 1.0f) frame_->resizeView(this, &r);
        }
        return kResultOk;
    }

private:
    int pixels(int v) const { return static_cast<int>(v * scale_ + 0.5f); }
    std::atomic<uint32> references_{1};
    Plugin& plugin_;
    IPlugFrame* frame_ = nullptr;
    float scale_;
    int width_, height_;
    std::unique_ptr<EqView> view_;
};

// Processor and controller in one object: the window edits exactly what is heard.
class Plugin final : public IComponent, public IAudioProcessor, public IEditController, public IProcessContextRequirements, public ViewHost {
public:
    Plugin() { ++g_objects; }
    ~Plugin() {
        if (handler_) handler_->release();
        --g_objects;
    }

    // FUnknown
    tresult __stdcall queryInterface(const TUID id, void** object) override {
        if (same(id, FUnknown::iid) || same(id, IPluginBase::iid) || same(id, IComponent::iid)) *object = static_cast<IComponent*>(this);
        else if (same(id, IAudioProcessor::iid)) *object = static_cast<IAudioProcessor*>(this);
        else if (same(id, IEditController::iid)) *object = static_cast<IEditController*>(this);
        else if (same(id, IProcessContextRequirements::iid)) *object = static_cast<IProcessContextRequirements*>(this);
        else return *object = nullptr, kNoInterface;
        addRef();
        return kResultOk;
    }
    uint32 __stdcall addRef() override { return ++references_; }
    uint32 __stdcall release() override {
        const uint32 n = --references_;
        if (!n) delete this;
        return n;
    }

    // IPluginBase
    tresult __stdcall initialize(FUnknown*) override { return kResultOk; }
    tresult __stdcall terminate() override {
        setComponentHandler(nullptr);
        return kResultOk;
    }

    // IComponent
    tresult __stdcall getControllerClassId(TUID) override { return kNotImplemented; }  // this object is the controller
    tresult __stdcall setIoMode(int32) override { return kNotImplemented; }
    int32 __stdcall getBusCount(int32 type, int32) override { return type == kAudio ? 1 : 0; }
    tresult __stdcall getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) override {
        if (type != kAudio || index != 0) return kInvalidArgument;
        bus = {kAudio, dir, channels(), {}, BusInfo::kMain, BusInfo::kDefaultActive};
        copy(bus.name, dir == kInput ? L"Input" : L"Output");
        return kResultOk;
    }
    tresult __stdcall getRoutingInfo(RoutingInfo&, RoutingInfo&) override { return kNotImplemented; }
    tresult __stdcall activateBus(int32 type, int32, int32 index, TBool) override { return type == kAudio && index == 0 ? kResultOk : kInvalidArgument; }
    tresult __stdcall setActive(TBool active) override {
        if (active) {
            engine_.prepare(rate_.load(), channels());
            std::lock_guard lock(mutex_);
            running_ = settings_;
            engine_.set(running_);
            seen_ = published_.load();
            pending_ = false;
        }
        return kResultOk;
    }
    tresult __stdcall setState(IBStream* stream) override {
        std::string text;
        char buffer[4096];
        int32 n = 0;
        while (stream && stream->read(buffer, sizeof buffer, &n) == kResultOk && n > 0 && text.size() < 1 << 20) text.append(buffer, n);
        if (text.compare(0, 8, "PlainEQ ") != 0) return kResultFalse;
        auto value = [&](const char* key) -> std::string {
            const size_t at = text.find(std::string("\n") + key + "=");
            if (at == std::string::npos) return {};
            const size_t from = at + strlen(key) + 2;
            return text.substr(from, text.find('\n', from) - from);
        };
        eq::Settings s;
        if (!preset::fromText(text, s)) return kResultFalse;
        s.power = value("Power") != "0";
        s.autoGain = value("AutomaticGain") != "0";
        s.worstCase = value("WorstCase") == "1";
        std::lock_guard lock(mutex_);
        settings_ = s;
        preset_ = wide(value("Preset"));
        ++revision_;
        publish();
        return kResultOk;
    }
    tresult __stdcall getState(IBStream* stream) override {
        std::string text;
        {
            std::lock_guard lock(mutex_);
            const eq::Settings& s = settings_;
            text = "PlainEQ 1\nPower=" + std::to_string(s.power) + "\nAutomaticGain=" + std::to_string(s.autoGain) + "\nWorstCase=" + std::to_string(s.worstCase) + "\nPreset=" + utf8(preset_) + "\n" +
                   preset::toText(s, s.preamp);
        }
        return stream ? stream->write(text.data(), static_cast<int32>(text.size())) : kInvalidArgument;
    }

    // IAudioProcessor
    tresult __stdcall setBusArrangements(SpeakerArrangement* in, int32 ins, SpeakerArrangement* out, int32 outs) override {
        if (ins != 1 || outs != 1 || !in || !out || in[0] != out[0]) return kResultFalse;
        const int n = static_cast<int>(__popcnt64(in[0]));
        if (n < 1 || n > 8) return kResultFalse;
        arrangement_ = in[0];
        return kResultTrue;
    }
    tresult __stdcall getBusArrangement(int32, int32 index, SpeakerArrangement& arr) override {
        if (index != 0) return kInvalidArgument;
        arr = arrangement_;
        return kResultOk;
    }
    tresult __stdcall canProcessSampleSize(int32 size) override { return size == kSample32 || size == kSample64 ? kResultTrue : kResultFalse; }
    uint32 __stdcall getLatencySamples() override { return 0; }
    tresult __stdcall setupProcessing(ProcessSetup& setup) override {
        if (!(setup.sampleRate > 1000)) return kInvalidArgument;
        rate_ = setup.sampleRate;
        return kResultOk;
    }
    tresult __stdcall setProcessing(TBool) override { return kResultOk; }
    uint32 __stdcall getTailSamples() override { return static_cast<uint32>(rate_.load() / 4); }
    uint32 __stdcall getProcessContextRequirements() override { return 0; }

    tresult __stdcall process(ProcessData& d) override {
        takeEdits();
        if (IParameterChanges* c = d.inputParameterChanges)
            for (int32 i = 0, n = c->getParameterCount(); i < n; ++i)
                if (IParamValueQueue* q = c->getParameterData(i)) {
                    int32 offset;
                    double v;
                    const ParamID id = q->getParameterId();
                    const int32 points = q->getPointCount();
                    if (points > 0 && known(id) && q->getPoint(points - 1, offset, v) == kResultOk) {
                        setPlain(running_, id, toPlain(id, v));
                        pending_ = true;
                    }
                }
        if (!engine_.ready() || d.numSamples <= 0 || d.numOutputs < 1 || !d.outputs) return kResultOk;
        if (pending_ && engine_.idle()) {
            eq::Settings s = running_;
            eq::sanitize(s);
            engine_.set(s);
            pending_ = false;
        }
        if (d.numInputs < 1 || !d.inputs) {  // nothing connected: silence rather than old memory
            const size_t bytes = d.numSamples * (d.symbolicSampleSize == kSample64 ? sizeof(double) : sizeof(float));
            for (int c = 0; d.outputs[0].channelBuffers32 && c < d.outputs[0].numChannels; ++c)
                if (d.outputs[0].channelBuffers32[c]) memset(d.outputs[0].channelBuffers32[c], 0, bytes);
            return kResultOk;
        }
        d.symbolicSampleSize == kSample64 ? render(d, d.inputs[0].channelBuffers64, d.outputs[0].channelBuffers64) : render(d, d.inputs[0].channelBuffers32, d.outputs[0].channelBuffers32);
        return kResultOk;
    }

    // IEditController
    tresult __stdcall setComponentState(IBStream* stream) override { return setState(stream); }
    int32 __stdcall getParameterCount() override { return kParamCount; }
    tresult __stdcall getParameterInfo(int32 index, ParameterInfo& p) override {
        if (index < 0 || index >= kParamCount) return kInvalidArgument;
        p = {};
        p.id = idAt(index);
        p.flags = ParameterInfo::kCanAutomate;
        p.defaultNormalizedValue = toNormalized(p.id, plainOf(eq::Settings{}, p.id));
        int b, w;
        std::wstring title;
        if (bandParam(p.id, b, w)) {
            static const wchar_t* const names[] = {L"on", L"type", L"frequency", L"gain", L"Q"};
            static const wchar_t* const units[] = {L"", L"", L"Hz", L"dB", L""};
            title = L"Band " + std::to_wstring(b + 1) + L" " + names[w];
            copy(p.units, units[w]);
            if (w == kOn) p.stepCount = 1;
            if (w == kType) p.stepCount = eq::TypeCount - 1, p.flags |= ParameterInfo::kIsList;
        } else {
            static const wchar_t* const names[] = {L"Bypass", L"Automatic gain", L"Worst-case headroom", L"Preamp", L"Bands in use"};
            title = names[p.id];
            p.stepCount = p.id == kPreampId ? 0 : p.id == kBandCount ? eq::kMaxBands : 1;
            if (p.id == kBypass) p.flags |= ParameterInfo::kIsBypass;
            if (p.id == kPreampId) copy(p.units, L"dB");
            if (p.id == kBandCount) p.flags = ParameterInfo::kIsHidden;
        }
        copy(p.title, title.c_str());
        copy(p.shortTitle, title.c_str());
        return kResultOk;
    }
    tresult __stdcall getParamStringByValue(ParamID id, double n, String128 out) override {
        if (!known(id)) return kInvalidArgument;
        const double v = toPlain(id, n);
        int b, w;
        std::wstring s;
        if (bandParam(id, b, w) && w == kType) s = preset::typeName(static_cast<uint32_t>(v));
        else if ((bandParam(id, b, w) && w == kOn) || id <= kWorst) s = v >= 0.5 ? L"On" : L"Off";
        else s = preset::format(v);
        wcsncpy_s(out, 128, s.c_str(), _TRUNCATE);
        return kResultOk;
    }
    tresult __stdcall getParamValueByString(ParamID id, char16* text, double& n) override {
        double v;
        if (!known(id) || !text) return kInvalidArgument;
        if (!_wcsicmp(text, L"On")) v = 1;
        else if (!_wcsicmp(text, L"Off")) v = 0;
        else if (!preset::parseNumber(text, v)) {
            uint32_t t = 0;
            while (t < eq::TypeCount && _wcsicmp(text, preset::typeName(t))) ++t;
            if (t == eq::TypeCount) return kResultFalse;
            v = t;
        }
        n = toNormalized(id, v);
        return kResultOk;
    }
    double __stdcall normalizedParamToPlain(ParamID id, double n) override { return toPlain(id, n); }
    double __stdcall plainParamToNormalized(ParamID id, double v) override { return toNormalized(id, v); }
    double __stdcall getParamNormalized(ParamID id) override {
        std::lock_guard lock(mutex_);
        return toNormalized(id, plainOf(settings_, id));
    }
    // The host reports automation here for display; the sound follows process().
    tresult __stdcall setParamNormalized(ParamID id, double n) override {
        if (!known(id)) return kInvalidArgument;
        std::lock_guard lock(mutex_);
        const double v = toPlain(id, n);
        if (plainOf(settings_, id) == v) return kResultOk;
        setPlain(settings_, id, v);
        ++revision_;
        return kResultOk;
    }
    tresult __stdcall setComponentHandler(IComponentHandler* h) override {
        if (h) h->addRef();
        if (handler_) handler_->release();
        handler_ = h;
        return kResultOk;
    }
    IPlugView* __stdcall createView(FIDString name) override { return name && !strcmp(name, "editor") ? new View(*this) : nullptr; }

    // ViewHost
    eq::Settings load() override {
        std::lock_guard lock(mutex_);
        return settings_;
    }
    void store(const eq::Settings& s) override {
        eq::Settings before;
        {
            std::lock_guard lock(mutex_);
            before = settings_;
            settings_ = s;
            ++revision_;
            publish();
        }
        if (!handler_) return;
        for (int i = 0; i < kParamCount; ++i) {
            const ParamID id = idAt(i);
            const double v = plainOf(s, id);
            if (v == plainOf(before, id)) continue;
            handler_->beginEdit(id);
            handler_->performEdit(id, toNormalized(id, v));
            handler_->endEdit(id);
        }
    }
    uint32_t revision() override { return revision_.load(); }
    double sampleRate() override { return rate_.load(); }
    Level level() override {
        watched_ = GetTickCount64();
        return {watched_ - processed_.load() < 400, peak_.exchange(0.0f)};
    }
    const eq::SoundTap* sound() override { return &sound_; }
    std::wstring presetName() override {
        std::lock_guard lock(mutex_);
        return preset_;
    }
    void setPresetName(const std::wstring& n) override {
        std::lock_guard lock(mutex_);
        preset_ = n;
    }
    bool dark() override { return true; }

private:
    int channels() const { return static_cast<int>(__popcnt64(arrangement_)); }

    // Window -> audio thread, without locks on the audio side. Callers hold mutex_.
    void publish() {
        published_.fetch_add(1, std::memory_order_acq_rel);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        handover_ = settings_;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        published_.fetch_add(1, std::memory_order_release);
    }
    void takeEdits() {
        const uint32_t before = published_.load(std::memory_order_acquire);
        if (before == seen_ || (before & 1)) return;
        const eq::Settings copy = handover_;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (published_.load(std::memory_order_acquire) != before) return;
        running_ = copy;
        pending_ = true;
        seen_ = before;
    }

    template <class T> void render(ProcessData& d, T** in, T** out) {
        const int n = d.numSamples, have = std::min(d.inputs[0].numChannels, d.outputs[0].numChannels), use = std::min(have, channels());
        if (!in || !out) return;
        for (int c = use; c < d.outputs[0].numChannels; ++c) memset(out[c], 0, sizeof(T) * n);
        const uint64 all = use >= 64 ? ~0ull : (1ull << use) - 1;
        const bool silent = use > 0 && (d.inputs[0].silenceFlags & all) == all;
        d.outputs[0].silenceFlags = 0;
        if (engine_.bitExact() || (silent && engine_.idle() && engine_.residue() < 1e-12)) {
            for (int c = 0; c < use; ++c)
                if (out[c] != in[c]) memcpy(out[c], in[c], sizeof(T) * n);
            d.outputs[0].silenceFlags = d.inputs[0].silenceFlags;
            engine_.copied();
        } else {
            engine_.process(
                n, [&](int c, int f) { return c < use ? static_cast<double>(in[c][f]) : 0.0; },
                [&](int c, int f, double v) { if (c < use) out[c][f] = static_cast<T>(v); });
        }
        const uint64_t now = GetTickCount64();
        if (now - watched_.load(std::memory_order_relaxed) < 2000) {
            float top = 0;
            for (int c = 0; c < use; ++c)
                for (int f = 0; f < n; ++f) top = std::max(top, static_cast<float>(std::fabs(out[c][f])));
            float seen = peak_.load(std::memory_order_relaxed);
            while (top > seen && !peak_.compare_exchange_weak(seen, top, std::memory_order_relaxed)) {
            }
            if (use > 0) sound_.write(n, use, [&](int c, int f) { return out[c][f]; });
            processed_.store(now, std::memory_order_relaxed);
        }
    }

    std::atomic<uint32> references_{1};
    IComponentHandler* handler_ = nullptr;
    SpeakerArrangement arrangement_ = 3;  // stereo
    std::atomic<double> rate_{48000};

    std::mutex mutex_;  // settings_, preset_, handover_; never taken in process()
    eq::Settings settings_;
    std::wstring preset_ = preset::kFlat;
    std::atomic<uint32_t> revision_{1};
    eq::Settings handover_;
    std::atomic<uint32_t> published_{0};

    // Audio thread
    eq::Processor engine_;
    eq::Settings running_;
    uint32_t seen_ = 0;
    bool pending_ = false;
    std::atomic<float> peak_{0};
    std::atomic<uint64_t> processed_{0}, watched_{0};
    eq::SoundTap sound_{};
};

View::View(Plugin& p) : plugin_(p) {
    static_cast<IComponent&>(plugin_).addRef();
    scale_ = GetDpiForSystem() / 96.0f;
    width_ = pixels(EqView::kWidth);
    height_ = pixels(EqView::kHeight);
}
View::~View() {
    view_.reset();
    static_cast<IComponent&>(plugin_).release();
}
tresult __stdcall View::attached(void* parent, FIDString type) {
    if (isPlatformTypeSupported(type) != kResultTrue || view_) return kResultFalse;
    view_ = std::make_unique<EqView>(plugin_);
    if (view_->create(static_cast<HWND>(parent), {0, 0, width_, height_}, scale_)) return kResultOk;
    view_.reset();
    return kResultFalse;
}

struct Factory final : IPluginFactory3 {
    tresult __stdcall queryInterface(const TUID id, void** object) override {
        const bool ok = same(id, FUnknown::iid) || same(id, IPluginFactory::iid) || same(id, IPluginFactory2::iid) || same(id, IPluginFactory3::iid);
        *object = ok ? this : nullptr;
        return ok ? kResultOk : kNoInterface;
    }
    uint32 __stdcall addRef() override { return 2; }  // static object
    uint32 __stdcall release() override { return 1; }
    tresult __stdcall getFactoryInfo(PFactoryInfo* info) override {
        *info = {};
        copy(info->vendor, "PlainEQ");
        info->flags = PFactoryInfo::kUnicode;
        return kResultOk;
    }
    int32 __stdcall countClasses() override { return 1; }
    template <class Info> static bool common(int32 index, Info* info) {
        if (index != 0 || !info) return false;
        *info = {};
        memcpy(info->cid, &kPluginId, 16);
        info->cardinality = PClassInfo::kManyInstances;
        copy(info->category, "Audio Module Class");
        return true;
    }
    tresult __stdcall getClassInfo(int32 index, PClassInfo* info) override {
        if (!common(index, info)) return kInvalidArgument;
        copy(info->name, "PlainEQ");
        return kResultOk;
    }
    tresult __stdcall getClassInfo2(int32 index, PClassInfo2* info) override {
        if (!common(index, info)) return kInvalidArgument;
        copy(info->name, "PlainEQ");
        copy(info->subCategories, "Fx|EQ");
        copy(info->vendor, "PlainEQ");
        copy(info->version, PLAINEQ_VERSION);
        copy(info->sdkVersion, "VST 3.7");
        return kResultOk;
    }
    tresult __stdcall getClassInfoUnicode(int32 index, PClassInfoW* info) override {
        if (!common(index, info)) return kInvalidArgument;
        copy(info->name, L"PlainEQ");
        copy(info->subCategories, "Fx|EQ");
        copy(info->vendor, L"PlainEQ");
        copy(info->version, L"" PLAINEQ_VERSION);
        copy(info->sdkVersion, L"VST 3.7");
        return kResultOk;
    }
    tresult __stdcall setHostContext(FUnknown*) override { return kResultOk; }
    tresult __stdcall createInstance(FIDString cid, FIDString id, void** object) override {
        if (!object) return kInvalidArgument;
        *object = nullptr;
        if (!cid || !id || !same(cid, kPluginId)) return kNoInterface;
        auto* p = new (std::nothrow) Plugin;
        if (!p) return kResultFalse;
        const tresult r = p->queryInterface(id, object);
        p->release();
        return r;
    }
} g_factory;

}  // namespace

extern "C" {
IPluginFactory* __stdcall GetPluginFactory() { return &g_factory; }
bool InitDll() { return true; }
bool ExitDll() { return true; }
}
