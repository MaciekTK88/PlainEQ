#include <chrono>
#include <complex>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../src/core/eq.h"
#include "../src/core/preset.h"
#include "../src/core/spectrum.h"
#include "check.h"

using namespace eq;

static Settings make(std::initializer_list<Band> bands, bool autoGain = false, double preamp = 0) {
    Settings s;
    s.autoGain = autoGain;
    s.preamp = preamp;
    for (auto& b : bands) s.bands[s.bandCount++] = b;
    return s;
}

// The eight bands printed in "Sennheiser HD490 Pro (Mixing Pads).pdf".
static Settings hd490(bool autoGain) {
    return make({{1, Peak, 63, -1.2, 1.0}, {1, LowShelf, 105, 5.5, 0.71}, {1, Peak, 1300, -3.0, 1.3}, {1, Peak, 2050, 2.3, 2.0},
                 {1, HighShelf, 3000, 5.0, 0.35}, {1, Peak, 4250, -1.2, 4.0}, {1, Peak, 6300, -2.0, 2.0}, {1, HighShelf, 10000, -4.0, 0.71}},
                autoGain, -5.5);
}

// Runs interleaved audio the way the effect does, in odd-sized blocks.
template <class T>
static std::vector<T> run(Processor& p, const std::vector<T>& in, int ch, int block = 480) {
    std::vector<T> out(in.size());
    const int frames = static_cast<int>(in.size()) / ch;
    for (int at = 0; at < frames; at += block) {
        const int n = std::min(block, frames - at);
        const T* i = &in[static_cast<size_t>(at) * ch];
        T* o = &out[static_cast<size_t>(at) * ch];
        if (p.bitExact()) {
            memcpy(o, i, sizeof(T) * n * ch);
            p.copied();
        } else {
            p.process(n, [&](int c, int f) { return static_cast<double>(i[f * ch + c]); },
                      [&](int c, int f, double v) { o[f * ch + c] = static_cast<T>(v); });
        }
    }
    return out;
}

static void flatIsBitExact() {
    printf("flat settings leave every bit alone\n");
    std::mt19937_64 rng(1);
    std::vector<float> in(2 * 200000);
    for (size_t i = 0; i < in.size(); ++i) {  // every kind of 32-bit pattern: normal, denormal, -0, inf, NaN
        uint32_t bits = static_cast<uint32_t>(rng());
        memcpy(&in[i], &bits, 4);
    }
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
        Settings flat[] = {
            make({}, true), make({}, false),
            make({{1, Peak, 63, 0, 1}, {1, LowShelf, 105, 0, .7}, {1, HighShelf, 9000, 0, .7}}, true),
            make({{0, Peak, 63, 9, 1}, {0, Notch, 500, 0, 4}, {0, LowPass, 100, 0, .7}}, true),
        };
        for (auto& s : flat) {
            Processor p;
            p.prepare(fs, 2);
            p.set(s);
            CHECK(p.bitExact(), "flat setting not recognised");
            CHECK(p.program().gainDb == 0.0, "auto gain must be exactly 0 when flat");
            auto out = run(p, in, 2);
            CHECK(memcmp(in.data(), out.data(), in.size() * 4) == 0, "samples changed at %g Hz", fs);
        }
        Settings off = hd490(true);
        off.power = 0;
        Processor p;
        p.prepare(fs, 2);
        p.set(off);
        CHECK(memcmp(in.data(), run(p, in, 2).data(), in.size() * 4) == 0, "power off changed samples");
        // EQ on, then flattened while playing: exact again right after the 15 ms transition.
        std::vector<float> music(2 * 48000);
        for (auto& v : music) v = static_cast<float>(static_cast<int32_t>(rng()) / 2147483648.0 * 0.5);
        Processor q;
        q.prepare(fs, 2);
        q.set(hd490(true));
        run(q, music, 2);
        q.set(make({}, true));
        auto out = run(q, music, 2);
        const size_t settled = 2 * (static_cast<size_t>(fs * 0.015) + 1024);
        CHECK(memcmp(&music[settled], &out[settled], (music.size() - settled) * 4) == 0, "not exact after returning to flat");
    }
}

static double toneGainDb(Processor& p, double f, double fs, double amplitude = 0.25) {
    const int n = static_cast<int>(fs * 6);  // long enough for the 30 Hz, Q 20 filter to settle
    std::vector<double> in(n), out;
    for (int i = 0; i < n; ++i) in[i] = amplitude * std::sin(2 * kPi * f * i / fs);
    out = run(p, in, 1);
    std::complex<double> a, b;
    for (int i = n / 2; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2 * kPi * (i - n / 2) / (n / 2));
        const auto e = std::polar(w, -2 * kPi * f * i / fs);
        a += in[i] * e;
        b += out[i] * e;
    }
    return 20 * std::log10(std::abs(b) / std::abs(a));
}

static void processedAudioFollowsTheCurve() {
    printf("measured tones match the drawn curve\n");
    std::vector<Settings> sets = {hd490(false),
                                  make({{1, LowPass, 5000, 0, .71}}), make({{1, HighPass, 80, 0, 1.2}}), make({{1, BandPass, 900, 0, 2}}),
                                  make({{1, Notch, 1000, 0, 5}}), make({{1, AllPass, 700, 0, 1}}), make({{1, Peak, 30, 12, 20}})};
    double worst = 0;
    for (double fs : {44100.0, 48000.0, 192000.0})
        for (auto& s : sets) {
            Program prog;
            build(s, fs, prog);
            for (double f : {20.0, 31.0, 63.0, 105.0, 440.0, 900.0, 1300.0, 2050.0, 3000.0, 4250.0, 6300.0, 10000.0, 16000.0}) {
                const double want = cascadeDb(prog.filter, prog.count, f, fs) + prog.gainDb;
                if (want < -60) continue;
                Processor p;
                p.prepare(fs, 1);
                p.set(s);
                worst = std::max(worst, std::fabs(toneGainDb(p, f, fs) - want));
            }
        }
    printf("  largest deviation %.6f dB\n", worst);
    CHECK(worst < 0.001, "deviation %.6f dB", worst);
}

static void designAnchors() {
    printf("filters hit their nominal values\n");
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        for (double g : {-12.0, -1.2, 0.01, 2.3, 5.5, 18.0}) {
            Biquad pk = design({1, Peak, 1300, g, 1.3}, fs), ls = design({1, LowShelf, 105, g, .71}, fs), hs = design({1, HighShelf, 3000, g, .35}, fs);
            CHECK(std::fabs(cascadeDb(&pk, 1, 1300, fs) - g) < 1e-9, "peak gain");
            CHECK(std::fabs(cascadeDb(&ls, 1, 105, fs) - g / 2) < 1e-9, "low shelf midpoint");
            CHECK(std::fabs(cascadeDb(&hs, 1, 3000, fs) - g / 2) < 1e-9, "high shelf midpoint");
            CHECK(std::fabs(cascadeDb(&ls, 1, 0.01, fs) - g) < 1e-3, "low shelf end %g", cascadeDb(&ls, 1, 0.01, fs) - g);
            CHECK(std::fabs(cascadeDb(&hs, 1, fs / 2, fs) - g) < 1e-9, "high shelf end");
        }
    }
    CHECK(std::fabs(bandwidthFromQ(1.0) - 1.39) < 0.005, "BW 1.39");
    CHECK(std::fabs(bandwidthFromQ(0.71) - 1.89) < 0.005, "BW 1.89");
    CHECK(std::fabs(bandwidthFromQ(1.3) - 1.08) < 0.005, "BW 1.08");
    CHECK(std::fabs(bandwidthFromQ(0.35) - 3.33) < 0.005, "BW 3.33 got %f", bandwidthFromQ(0.35));
    CHECK(std::fabs(bandwidthFromQ(4.0) - 0.36) < 0.005, "BW 0.36");
    CHECK(std::fabs(qFromBandwidth(bandwidthFromQ(0.71)) - 0.71) < 1e-12, "BW round trip");
}

static void automaticGain() {
    printf("automatic gain\n");
    Program p;
    build(hd490(true), 48000, p);
    printf("  HD490 Pro curve peaks at %+.3f dB, automatic gain %.2f dB (the PDF prints -5.5 dB)\n", p.peakDb, p.gainDb);
    CHECK(std::fabs(p.gainDb + 5.5) < 0.25, "expected about -5.5, got %.2f", p.gainDb);

    std::mt19937_64 rng(7);
    auto u = [&](double a, double b) { return a + (b - a) * (rng() >> 11) * 0x1p-53; };
    double worstMiss = 0, worstOver = -100;
    for (int k = 0; k < 400; ++k) {
        Settings s;
        s.autoGain = 1;
        s.bandCount = 1 + static_cast<uint32_t>(u(0, 12));
        for (uint32_t i = 0; i < s.bandCount; ++i)
            s.bands[i] = {1, static_cast<uint32_t>(u(0, 7.999)), std::exp(u(std::log(20), std::log(20000))), u(-15, 15), std::exp(u(std::log(.2), std::log(30)))};
        sanitize(s);
        const double fs = k % 2 ? 48000 : 44100;
        build(s, fs, p);
        double brute = -1e9;
        for (int i = 0; i <= 60000; ++i) brute = std::max(brute, cascadeDb(p.filter, p.count, 1.0 * std::pow(fs / 2, i / 60000.0), fs));
        worstMiss = std::max(worstMiss, brute - p.peakDb);
        worstOver = std::max(worstOver, brute + p.gainDb);

        // Worst-case mode: feed the most hostile full-scale signal that exists for this curve.
        s.worstCase = 1;
        build(s, fs, p);
        const int n = 60000;
        std::vector<double> imp(n);
        imp[0] = 1;
        Processor a;
        a.prepare(fs, 1);
        a.set(s);
        auto h = run(a, imp, 1);
        double y = 0;
        for (double v : h) y += std::fabs(v);
        CHECK(y <= 1.0 + 1e-6, "worst-case signal reaches %.6f (set %d)", y, k);
    }
    printf("  random curves: peak finder misses at most %.6f dB, highest level after gain %+.6f dBFS\n", worstMiss, worstOver);
    CHECK(worstMiss < 0.002, "peak finder missed %.5f dB", worstMiss);
    CHECK(worstOver < 0.002, "curve exceeds full scale by %.5f dB", worstOver);

    build(make({{1, Peak, 100, -6, 1}}, true), 48000, p);
    CHECK(p.gainDb == 0.0, "a cut needs no gain change, got %f", p.gainDb);
    Settings manual = hd490(false);
    build(manual, 48000, p);
    CHECK(p.gainDb == -5.5, "manual preamp must be used as typed");

    // It is a fixed gain, not a compressor: the output scales exactly with the input.
    std::vector<double> x(48000), x2(48000);
    for (size_t i = 0; i < x.size(); ++i) x[i] = u(-0.25, 0.25), x2[i] = 4 * x[i];
    Processor a, b;
    a.prepare(48000, 1), b.prepare(48000, 1);
    a.set(hd490(true)), b.set(hd490(true));
    auto ya = run(a, x, 1), yb = run(b, x2, 1);
    double dev = 0;
    for (size_t i = 0; i < ya.size(); ++i) dev = std::max(dev, std::fabs(yb[i] - 4 * ya[i]));
    CHECK(dev < 1e-12, "level dependent processing: %g", dev);
}

static void changesAreSmooth() {
    printf("changing settings while playing makes no clicks\n");
    const double fs = 48000;
    Processor p;
    p.prepare(fs, 2);
    p.set(make({}, true));
    std::vector<double> in(2 * 48000), out;
    for (int i = 0; i < 48000; ++i) in[2 * i] = in[2 * i + 1] = 0.5 * std::sin(2 * kPi * 100 * i / fs);
    auto maxStep = [&](const std::vector<double>& v) {
        double second = 0;
        for (size_t i = 4; i < v.size(); i += 2) second = std::max(second, std::fabs(v[i] - 2 * v[i - 2] + v[i - 4]));
        return second;
    };
    out.clear();
    int change = 0;
    for (int at = 0; at < 48000; at += 480) {
        if (p.idle()) {
            Settings s = hd490(true);
            s.bands[1].gain = (change++ % 8) * 1.5 - 6;
            if (change % 5 == 0) s.power = 0;
            p.set(s);
        }
        std::vector<double> part(in.begin() + 2 * at, in.begin() + 2 * (at + 480));
        auto o = run(p, part, 2);
        out.insert(out.end(), o.begin(), o.end());
    }
    printf("  %d changes in one second, curvature %.2e (steady tone %.2e)\n", change, maxStep(out), maxStep(in));
    CHECK(maxStep(out) < 6 * maxStep(in), "discontinuity");
    // One NaN from an application must not stick.
    std::vector<double> bad(2 * 4800, 0.1);
    bad[100] = std::nan("");
    Processor q;
    q.prepare(fs, 2);
    q.set(hd490(true));
    run(q, bad, 2);
    auto after = run(q, std::vector<double>(2 * 4800, 0.1), 2);
    CHECK(std::isfinite(after[after.size() - 1]) && std::isfinite(after[after.size() - 2]), "NaN stuck in the filters");
}

static void channelsAreIndependent() {
    printf("channel handling\n");
    for (int ch : {1, 2, 3, 6, 8}) {
        const int n = 4800;
        std::vector<double> in(static_cast<size_t>(n) * ch);
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < ch; ++c) in[static_cast<size_t>(i) * ch + c] = std::sin(0.01 * (c + 1) * i);
        Processor all;
        all.prepare(48000, ch);
        all.set(hd490(true));
        auto out = run(all, in, ch);
        for (int c = 0; c < ch; ++c) {
            std::vector<double> mono(n);
            for (int i = 0; i < n; ++i) mono[i] = in[static_cast<size_t>(i) * ch + c];
            Processor one;
            one.prepare(48000, 1);
            one.set(hd490(true));
            auto o = run(one, mono, 1, 333);
            double dev = 0;
            for (int i = 0; i < n; ++i) dev = std::max(dev, std::fabs(o[i] - out[static_cast<size_t>(i) * ch + c]));
            CHECK(dev == 0.0, "channel %d of %d differs by %g", c, ch, dev);
        }
    }
}

static void presets() {
    printf("numbers and presets\n");
    double v = 0;
    struct { const wchar_t* t; double v; } good[] = {{L"-1,2", -1.2}, {L"-1.2 dB", -1.2}, {L"5,5 dB", 5.5}, {L"1300 Hz", 1300}, {L"1.3k", 1300}, {L"0,71", .71},
                                                     {L"\u22123", -3}, {L" 10 000 Hz", 10000}, {L"+2", 2}, {L".5", .5}, {L"63", 63}};
    for (auto& g : good) CHECK(preset::parseNumber(g.t, v) && v == g.v, "parse %ls gave %.17g", g.t, v);
    for (auto* b : {L"", L"abc", L"1.2.3", L"-", L"12 apples", L"1e999"}) CHECK(!preset::parseNumber(b, v), "accepted '%ls'", b);
    CHECK(preset::format(-1.2) == L"-1.2" && preset::format(1300) == L"1300" && preset::format(0.0001) == L"0.0001" && preset::format(-0.00001) == L"0", "format");
    Settings a = hd490(false), b;
    a.bands[2].on = 0;
    CHECK(preset::fromText(preset::toText(a, a.preamp), b), "own text not readable");
    b.autoGain = a.autoGain;
    CHECK(a == b, "preset text round trip");
    Settings c;
    CHECK(preset::fromText("Preamp: -6,1 dB\nFilter 1: ON PK Fc 105 Hz Gain -2.4 dB Q 0.70\nFilter 2: ON LSC Fc 105 Hz Gain 6.0 dB BW Oct 1,5\nChannel: L\n", c) &&
              c.bandCount == 2 && c.preamp == -6.1 && c.bands[0].gain == -2.4 && std::fabs(bandwidthFromQ(c.bands[1].q) - 1.5) < 1e-3, "Equalizer APO text");
    CHECK(!preset::fromText("hello\nworld", c), "nonsense accepted");
    // The precision promised in the window: 0.001 Hz, 0.001 dB and 0.0001 Q survive exactly.
    std::mt19937 rng(3);
    for (int i = 0; i < 20000; ++i) {
        double f = cleanFreq(5 + rng() % 40000000 / 1000.0), g = cleanGain((static_cast<int>(rng() % 80000) - 40000) / 1000.0), q = cleanQ(.01 + rng() % 2000000 / 10000.0), r;
        CHECK(preset::parseNumber(preset::format(f), r) && r == f, "freq %.17g", f);
        CHECK(preset::parseNumber(preset::format(g), r) && r == g, "gain %.17g", g);
        CHECK(preset::parseNumber(preset::format(q), r) && r == q, "q %.17g", q);
    }
}

static void speed() {
    printf("cost\n");
    const int n = 480, blocks = 20000;
    std::vector<float> buf(2 * n);
    for (size_t i = 0; i < buf.size(); ++i) buf[i] = 0.3f * static_cast<float>(std::sin(i * 0.05));
    Processor p;
    p.prepare(48000, 2);
    p.set(hd490(true));
    std::vector<float> out(2 * n);
    auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; ++b)
        p.process(n, [&](int c, int f) { return static_cast<double>(buf[2 * f + c]); }, [&](int c, int f, double v) { out[2 * f + c] = static_cast<float>(v); });
    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("  8 bands, stereo, 48 kHz: %.3f%% of one CPU core\n", 100 * s / (blocks * n / 48000.0));
    Settings heavy;
    heavy.worstCase = 1;
    heavy.bandCount = kMaxBands;
    for (int i = 0; i < kMaxBands; ++i) heavy.bands[i] = {1, Peak, 10.0 + i, 3, 50};
    Program prog;
    t0 = std::chrono::steady_clock::now();
    build(heavy, 192000, prog);
    printf("  slowest possible settings change: %.2f ms\n", 1000 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) build(hd490(true), 48000, prog);
    printf("  typical settings change: %.3f ms\n", 10 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}

static void spectrum() {
    printf("spectrum\n");
    struct Rig {
        std::unique_ptr<SoundTap> tap = std::make_unique<SoundTap>();
        Spectrum s;
        double rate;
        int64_t t = 0;
        int channels = 2;
        bool changed = false;
        explicit Rig(double r) : rate(r) { s.update(tap.get(), r, 0); }
        void play(double seconds, const std::function<double(int, int64_t)>& x, double every = 0.033) {
            const int n = static_cast<int>(rate * every);
            for (double at = 0; at < seconds; at += every, t += n) {
                tap->write(n, channels, [&](int c, int f) { return x(c, t + f); });
                changed = s.update(tap.get(), rate, every);
            }
        }
        int loudest() const { return static_cast<int>(std::max_element(s.bars().begin(), s.bars().end(), [](auto& a, auto& b) { return a.db < b.db; }) - s.bars().begin()); }
        double total() const {
            double p = 0;
            for (auto& b : s.bars()) p += b.db > Spectrum::kFloor ? std::pow(10, b.db / 10) : 0;
            return 10 * std::log10(std::max(p, 1e-12));
        }
    };
    auto sine = [](double hz, double rate, double level) {
        const double a = std::pow(10, level / 20);
        return [=](int, int64_t t) { return a * std::sin(2 * kPi * std::fmod(hz * static_cast<double>(t) / rate, 1.0)); };
    };

    double worstBar = 0, worstSum = 0;
    for (double rate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        const Rig any(rate);
        CHECK(any.s.bars().size() == 61 && any.s.bars().back().high < 22050, "bars at %g Hz", rate);
        for (size_t i = 0; i < any.s.bars().size(); i += 3) {
            const auto& b = any.s.bars()[i];
            const double hz = std::sqrt(b.low * b.high);
            Rig r(rate);
            r.play(0.8, sine(hz, rate, -20));
            const double bar = r.s.bars()[i].db + 20.0, sum = r.total() + 20.0;
            CHECK(r.loudest() == static_cast<int>(i), "%g Hz at %g lights bar %d, not %zu", hz, rate, r.loudest(), i);
            if (hz >= 110 && (hz < 350 || hz >= 700)) worstBar = std::max(worstBar, std::fabs(bar));
            if (i) worstSum = std::max(worstSum, std::fabs(sum));
            CHECK(std::fabs(sum) < (i ? 0.35 : 2.0),  // a part of the lowest tone falls below the first bar
                  "%g Hz at %g Hz: all bars together %+.2f dB off", hz, rate, sum);
        }
    }
    printf("  tones at 6 sample rates: right bar every time, level within %.2f dB where bars are wide enough, all bars together within %.2f dB\n", worstBar, worstSum);
    CHECK(worstBar < 0.6, "level of a tone");

    // Equal power in every octave must look level.
    for (double rate : {48000.0, 192000.0}) {
        Rig r(rate);
        std::mt19937_64 rng(5);
        std::normal_distribution<double> normal(0, 0.1);
        std::vector<double> sum(r.s.bars().size());
        // White noise has equal power per hertz, so its bars must rise by exactly 3.01 dB per octave.
        int n = 0;
        for (int i = 0; i < 400; ++i) {
            Rig one(rate);
            if (i % 40 == 0) r.play(0.5, [&](int, int64_t) { return normal(rng); });
            r.play(0.099, [&](int, int64_t) { return normal(rng); });
            for (int k = 0; k < 40; ++k) r.s.update(r.tap.get(), rate, 1.0);  // let the bars fall, to see the next value as it is
            r.play(0.033, [&](int, int64_t) { return normal(rng); });
            for (size_t b = 0; b < sum.size(); ++b) sum[b] += std::pow(10, r.s.bars()[b].db / 10);
            ++n;
        }
        double worst = 0;
        for (size_t b = 0; b < sum.size(); ++b) {
            const auto& bar = r.s.bars()[b];
            const double expected = 10 * std::log10(2 * 0.01 * (bar.high - bar.low) / (rate / 2)), is = 10 * std::log10(sum[b] / n);
            if (bar.low > 90) worst = std::max(worst, std::fabs(is - expected));
        }
        printf("  noise at %g Hz: every bar above 90 Hz within %.2f dB of the exact value\n", rate, worst);
        CHECK(worst < 1.0, "noise");
    }

    {   // The channels are measured apart, so sound that is opposite left and right does not vanish.
        Rig r(48000), left(48000), many(48000);
        auto x = sine(1000, 48000, -20);
        r.play(0.5, [&](int c, int64_t t) { return c ? -x(0, t) : x(0, t); });
        CHECK(std::fabs(r.total() + 20) < 0.3, "opposite channels: %.2f", r.total());
        left.play(0.5, [&](int c, int64_t t) { return c ? 0 : x(0, t); });
        CHECK(std::fabs(left.total() + 23.01) < 0.3, "one channel: %.2f", left.total());
        many.channels = 6;
        many.play(0.5, [&](int c, int64_t t) { return c == 4 ? x(0, t) : 0; });
        CHECK(std::fabs(many.total() + 23.01) < 0.3, "a rear channel: %.2f", many.total());
        many.channels = 1;
        many.play(0.5, x);
        CHECK(std::fabs(many.total() + 20) < 0.3, "mono: %.2f", many.total());
    }
    {   // Silence, stopping, a window that did not look for a while, another rate, nonsense.
        Rig r(48000);
        r.play(1, [](int, int64_t) { return 0.0; });
        CHECK(r.total() < -100 && !r.changed, "silence draws nothing");
        r.play(0.5, sine(1000, 48000, -20));
        float before = r.s.bars()[34].db;
        CHECK(r.s.update(r.tap.get(), 48000, 0.1) && std::fabs(before - r.s.bars()[34].db - 4) < 0.01, "falls when the sound stops");
        r.play(2, sine(1000, 48000, -20), 1.0);
        CHECK(r.loudest() == 34 && std::fabs(r.total() + 20) < 0.3, "after a pause of the window: %.2f", r.total());
        r.play(0.2, [](int, int64_t t) { return t % 7 ? 1e30 : std::nan(""); });
        r.play(5, sine(1000, 48000, -20));
        CHECK(r.loudest() == 34 && std::fabs(r.total() + 20) < 0.3, "recovers from invalid samples: %.2f", r.total());
        CHECK(r.s.update(r.tap.get(), 22050, 0.03) && r.s.bars().back().high < 11025, "no bars above half the sample rate");
        r.s.update(nullptr, 22050, 0.03);
        CHECK(r.total() < -100 && !r.s.update(nullptr, 22050, 0.03), "no sound source");
    }
    for (double rate : {48000.0, 192000.0}) {
        Rig r(rate);
        std::mt19937 rng(1);
        std::vector<float> x(static_cast<size_t>(rate) * 2);
        for (auto& v : x) v = static_cast<float>(rng() / 4294967296.0 - 0.5);
        const int block = static_cast<int>(rate / 100);
        double audio = 0, window = 0;
        for (int i = 0; i < 300; ++i) {
            auto t0 = std::chrono::steady_clock::now();
            for (int k = 0; k < 3; ++k) r.tap->write(block, 2, [&](int c, int f) { return x[static_cast<size_t>(f) * 2 + c]; });
            auto t1 = std::chrono::steady_clock::now();
            r.s.update(r.tap.get(), rate, 0.03);
            audio += std::chrono::duration<double>(t1 - t0).count(), window += std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        }
        printf("  at %g Hz: %.1f us per 10 ms block on the audio side, %.2f ms per picture in the window (%.2f%% of one core)\n", rate, audio / 900 * 1e6, window / 300 * 1000, 100 * window / 9);
        CHECK(audio / 900 < 0.0005, "copying must not take long");
    }
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    auto group = [&](const char* name, void (*f)()) { if (only.empty() || only == name) f(); };
    group("flat", flatIsBitExact);
    group("design", designAnchors);
    group("curve", processedAudioFollowsTheCurve);
    group("gain", automaticGain);
    group("smooth", changesAreSmooth);
    group("channels", channelsAreIndependent);
    group("presets", presets);
    group("spectrum", spectrum);
    group("speed", speed);
    return report(only.empty() ? "dsp_tests" : only.c_str());
}
