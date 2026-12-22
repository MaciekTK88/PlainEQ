// PlainEQ signal processing. Header only, no Windows dependency.
//
// The same code runs in the system-wide effect, in the VST3 plugin and behind
// the curve drawn in the window, so what is drawn is what is heard.
//
//  * Filters are the usual RBJ second-order sections (the convention used by
//    Equalizer APO, AutoEq, oratory1990 and most DAW equalizers), computed and
//    run in 64-bit floating point.
//  * A setting that does nothing is not processed at all. When every band is
//    neutral and the preamp is 0 dB the input is copied bit for bit.
//  * No look-ahead and no block buffering: latency is zero samples.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include <emmintrin.h>
#include <xmmintrin.h>

namespace eq {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxBands = 32;

enum Type : uint32_t { Peak, LowShelf, HighShelf, LowPass, HighPass, BandPass, Notch, AllPass, TypeCount };

constexpr double kFreqMin = 5.0, kFreqMax = 40000.0;
constexpr double kGainMin = -40.0, kGainMax = 40.0;
constexpr double kQMin = 0.01, kQMax = 200.0;

inline bool hasGain(uint32_t type) { return type == Peak || type == LowShelf || type == HighShelf; }

struct Band {
    uint32_t on = 1;
    uint32_t type = Peak;
    double freq = 1000.0;
    double gain = 0.0;
    double q = 1.0;

    bool operator==(const Band& o) const {
        return on == o.on && type == o.type && freq == o.freq && gain == o.gain && q == o.q;
    }
    // True when the band cannot change the signal.
    bool neutral() const { return !on || (hasGain(type) && gain == 0.0); }
};

struct Settings {
    uint32_t power = 1;
    uint32_t autoGain = 1;   // derive the preamp from the curve so it cannot clip
    uint32_t worstCase = 0;  // ... for every possible signal, not just for steady tones
    uint32_t bandCount = 0;
    double preamp = 0.0;     // dB, used when autoGain is off
    Band bands[kMaxBands];

    bool operator==(const Settings& o) const {
        if (power != o.power || autoGain != o.autoGain || worstCase != o.worstCase || bandCount != o.bandCount ||
            preamp != o.preamp)
            return false;
        return std::equal(bands, bands + bandCount, o.bands);
    }
    bool operator!=(const Settings& o) const { return !(*this == o); }
};

// Rounds to a decimal grid so that the stored value is exactly the number shown.
inline double quantize(double v, double perUnit) { return std::round(v * perUnit) / perUnit; }

inline double cleanValue(double v, double lo, double hi, double fallback, double perUnit) {
    if (!std::isfinite(v)) return fallback;
    double r = quantize(std::clamp(v, lo, hi), perUnit);
    return r == 0.0 ? 0.0 : r;  // no negative zero
}
inline double cleanFreq(double v) { return cleanValue(v, kFreqMin, kFreqMax, 1000.0, 1000.0); }  // 0.001 Hz
inline double cleanGain(double v) { return cleanValue(v, kGainMin, kGainMax, 0.0, 1000.0); }     // 0.001 dB
inline double cleanQ(double v) { return cleanValue(v, kQMin, kQMax, 1.0, 10000.0); }             // 0.0001

inline void sanitize(Settings& s) {
    s.power = s.power ? 1 : 0;
    s.autoGain = s.autoGain ? 1 : 0;
    s.worstCase = s.worstCase ? 1 : 0;
    s.bandCount = std::min<uint32_t>(s.bandCount, kMaxBands);
    s.preamp = cleanGain(s.preamp);
    for (auto& b : s.bands) {
        b.on = b.on ? 1 : 0;
        if (b.type >= TypeCount) b.type = Peak;
        b.freq = cleanFreq(b.freq);
        b.gain = cleanGain(b.gain);
        b.q = cleanQ(b.q);
    }
}

// Bandwidth in octaves <-> Q (the "BW" column in published headphone settings).
inline double bandwidthFromQ(double q) { return 2.0 / std::log(2.0) * std::asinh(1.0 / (2.0 * q)); }
inline double qFromBandwidth(double octaves) { return 1.0 / (2.0 * std::sinh(std::log(2.0) / 2.0 * octaves)); }

// ---------------------------------------------------------------------------
// Filter design

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;

    // |H|^2 as a function of phi = sin^2(w/2); well behaved down to very low frequencies.
    double magnitudeSquared(double phi) const {
        double bs = b0 + b1 + b2, as = 1.0 + a1 + a2;
        double num = bs * bs - 4.0 * (b0 * b1 + 4.0 * b0 * b2 + b1 * b2) * phi + 16.0 * b0 * b2 * phi * phi;
        double den = as * as - 4.0 * (a1 + 4.0 * a2 + a1 * a2) * phi + 16.0 * a2 * phi * phi;
        return std::max(num, 0.0) / std::max(den, DBL_MIN);
    }
    double poleRadius() const {
        double disc = a1 * a1 - 4.0 * a2;
        if (disc < 0) return std::sqrt(a2);
        double r = std::sqrt(disc);
        return std::max(std::fabs(-a1 + r), std::fabs(-a1 - r)) / 2.0;
    }
};

inline Biquad design(const Band& band, double fs) {
    const double f = std::clamp(band.freq, 1.0, 0.4998 * fs);
    const double w = 2.0 * kPi * f / fs;
    const double sn = std::sin(w), cs = std::cos(w);
    const double sh = std::sin(w / 2.0), ch = std::cos(w / 2.0);
    const double oneMinusCos = 2.0 * sh * sh, onePlusCos = 2.0 * ch * ch;
    const double alpha = sn / (2.0 * band.q);
    const double A = std::pow(10.0, band.gain / 40.0);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;

    switch (band.type) {
    case Peak:
        b0 = 1.0 + alpha * A;
        b1 = a1 = -2.0 * cs;
        b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A;
        a2 = 1.0 - alpha / A;
        break;
    case LowShelf: {
        const double beta = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1) - (A - 1) * cs + beta);
        b1 = 2.0 * A * ((A - 1) - (A + 1) * cs);
        b2 = A * ((A + 1) - (A - 1) * cs - beta);
        a0 = (A + 1) + (A - 1) * cs + beta;
        a1 = -2.0 * ((A - 1) + (A + 1) * cs);
        a2 = (A + 1) + (A - 1) * cs - beta;
        break;
    }
    case HighShelf: {
        const double beta = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1) + (A - 1) * cs + beta);
        b1 = -2.0 * A * ((A - 1) + (A + 1) * cs);
        b2 = A * ((A + 1) + (A - 1) * cs - beta);
        a0 = (A + 1) - (A - 1) * cs + beta;
        a1 = 2.0 * ((A - 1) - (A + 1) * cs);
        a2 = (A + 1) - (A - 1) * cs - beta;
        break;
    }
    case LowPass:
        b0 = b2 = oneMinusCos / 2.0;
        b1 = oneMinusCos;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cs;
        a2 = 1.0 - alpha;
        break;
    case HighPass:
        b0 = b2 = onePlusCos / 2.0;
        b1 = -onePlusCos;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cs;
        a2 = 1.0 - alpha;
        break;
    case BandPass:
        b0 = alpha;
        b1 = 0.0;
        b2 = -alpha;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cs;
        a2 = 1.0 - alpha;
        break;
    case Notch:
        b0 = b2 = 1.0;
        b1 = a1 = -2.0 * cs;
        a0 = 1.0 + alpha;
        a2 = 1.0 - alpha;
        break;
    case AllPass:
        b0 = 1.0 - alpha;
        b1 = a1 = -2.0 * cs;
        b2 = a0 = 1.0 + alpha;
        a2 = 1.0 - alpha;
        break;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

inline double phiAt(double freq, double fs) {
    double s = std::sin(kPi * std::min(freq / fs, 0.5));
    return s * s;
}

inline double cascadeDb(const Biquad* c, int n, double freq, double fs) {
    const double phi = phiAt(freq, fs);
    double m = 1.0;
    for (int i = 0; i < n; ++i) m *= c[i].magnitudeSquared(phi);
    return 10.0 * std::log10(std::max(m, 1e-40));
}

// Highest point of the combined curve, in dB. Coarse scan (log grid plus the centre and
// edges of each band) followed by a golden-section refinement of every competing summit.
inline double curvePeakDb(const Biquad* c, int n, const double* centres, const double* qs, double fs) {
    constexpr int kGrid = 192;
    double f[kGrid + 5 * kMaxBands + 2], v[kGrid + 5 * kMaxBands + 2];
    int m = 0;
    const double nyquist = fs / 2.0, lo = 1.0;
    const double step = std::pow(nyquist / lo, 1.0 / (kGrid - 1));
    double x = lo;
    for (int i = 0; i < kGrid; ++i, x *= step) f[m++] = std::min(x, nyquist);
    for (int i = 0; i < n; ++i) {
        const double half = std::exp2(0.5 * std::min(bandwidthFromQ(qs[i]), 6.0));
        for (double k : {1.0 / half, 1.0 / std::sqrt(half), 1.0, std::sqrt(half), half})
            f[m++] = std::clamp(centres[i] * k, lo, nyquist);
    }
    f[m++] = nyquist;
    std::sort(f, f + m);
    double best = -1e9;
    for (int i = 0; i < m; ++i) best = std::max(best, v[i] = cascadeDb(c, n, f[i], fs));

    const double floorDb = best - 1.5;
    double refined = best;
    for (int i = 0; i < m; ++i) {
        if (v[i] < floorDb) continue;
        if ((i > 0 && v[i - 1] >= v[i]) || (i + 1 < m && v[i + 1] > v[i])) continue;
        double a = std::log(f[std::max(i - 1, 0)]), b = std::log(f[std::min(i + 1, m - 1)]);
        constexpr double g = 0.6180339887498949;
        double p = b - g * (b - a), q = a + g * (b - a);
        double vp = cascadeDb(c, n, std::exp(p), fs), vq = cascadeDb(c, n, std::exp(q), fs);
        for (int it = 0; it < 26; ++it) {
            if (vp > vq) {
                b = q; q = p; vq = vp;
                p = b - g * (b - a);
                vp = cascadeDb(c, n, std::exp(p), fs);
            } else {
                a = p; p = q; vp = vq;
                q = a + g * (b - a);
                vq = cascadeDb(c, n, std::exp(q), fs);
            }
        }
        refined = std::max({refined, vp, vq});
    }
    return refined;
}

// Largest possible output for any input that stays within full scale: the sum of the
// absolute impulse response. Always at or above curvePeakDb. Work is bounded.
inline double worstCaseDb(const Biquad* c, int n) {
    if (n == 0) return 0.0;
    double radius = 0.0;
    for (int i = 0; i < n; ++i) radius = std::max(radius, c[i].poleRadius());
    const int limit = std::min(1 << 16, (1 << 18) / n);
    const double decay = -std::log(std::min(radius, 1.0 - 1e-12));  // nepers per sample
    const double wanted = 16.0 / std::max(decay, 1e-12);            // down by about 140 dB
    const int length = std::clamp(static_cast<int>(std::min(wanted, 1e9)), 256, limit);

    double s1[kMaxBands] = {}, s2[kMaxBands] = {};
    double sum = 0.0, window = 0.0;
    const int windowStart = length - length / 4;
    double in = 1.0;
    for (int t = 0; t < length; ++t) {
        double x = in;
        in = 0.0;
        for (int k = 0; k < n; ++k) {
            const double y = c[k].b0 * x + s1[k];
            s1[k] = c[k].b1 * x - c[k].a1 * y + s2[k];
            s2[k] = c[k].b2 * x - c[k].a2 * y;
            x = y;
        }
        const double a = std::fabs(x);
        sum += a;
        if (t >= windowStart) window += a;
    }
    // What is left after the last window decays geometrically.
    const double r = std::exp(-decay * (length / 4));
    if (r < 1.0) sum += window * r / (1.0 - r);
    return 20.0 * std::log10(std::max(sum, 1e-20));
}

// ---------------------------------------------------------------------------
// A Settings value turned into something that can be run.

struct Program {
    bool bypass = true;     // copy input to output untouched
    int count = 0;
    uint8_t source[kMaxBands] = {};
    uint32_t type[kMaxBands] = {};
    Biquad filter[kMaxBands];
    double gain = 1.0;      // linear
    double gainDb = 0.0;    // applied preamp, manual or automatic
    double peakDb = 0.0;    // highest point of the curve before the preamp
};

// Gain that keeps a curve with the given maximum below full scale: rounded down to 0.01 dB
// so the number shown is the number applied, and never a boost.
inline double automaticGainDb(double maximumDb) {
    if (maximumDb <= 1e-9) return 0.0;
    return -std::ceil(maximumDb * 100.0 - 1e-7) / 100.0;
}

inline void build(const Settings& s, double fs, Program& p) {
    p.count = 0;
    double centres[kMaxBands], qs[kMaxBands];
    for (uint32_t i = 0; i < s.bandCount && i < static_cast<uint32_t>(kMaxBands); ++i) {
        if (s.bands[i].neutral()) continue;
        p.source[p.count] = static_cast<uint8_t>(i);
        p.type[p.count] = s.bands[i].type;
        centres[p.count] = s.bands[i].freq;
        qs[p.count] = s.bands[i].q;
        p.filter[p.count++] = design(s.bands[i], fs);
    }
    p.peakDb = p.count ? curvePeakDb(p.filter, p.count, centres, qs, fs) : 0.0;
    p.gainDb = s.preamp;
    if (s.autoGain) {
        double maximum = p.peakDb;
        if (s.worstCase && p.count) maximum = std::max(maximum, worstCaseDb(p.filter, p.count));
        p.gainDb = automaticGainDb(maximum);
    }
    p.gain = p.gainDb == 0.0 ? 1.0 : std::pow(10.0, p.gainDb / 20.0);
    p.bypass = !s.power || (p.count == 0 && p.gainDb == 0.0);
    if (p.bypass) {
        p.count = 0;
        p.gain = 1.0;
    }
}

// ---------------------------------------------------------------------------
// Real-time processor. No allocation, locks or system calls after prepare().

class Processor {
public:
    void prepare(double sampleRate, int channels) {
        fs_ = sampleRate;
        channels_ = channels;
        pairs_ = (channels + 1) / 2;
        state_.assign(static_cast<size_t>(pairs_) * kMaxBands * 2, _mm_setzero_pd());
        oldState_ = state_;
        fadeLength_ = std::max(64, static_cast<int>(sampleRate * 0.015));
        fadeLeft_ = 0;
        started_ = false;
        now_ = Program{};
        old_ = Program{};
    }

    bool ready() const { return fs_ > 0; }
    // New settings are accepted between crossfades; callers simply retry on the next block.
    bool idle() const { return fadeLeft_ == 0; }
    // The next block will be an untouched copy.
    bool bitExact() const { return now_.bypass && fadeLeft_ == 0; }
    const Program& program() const { return now_; }
    double sampleRate() const { return fs_; }

    void set(const Settings& s) {
        Program next;
        build(s, fs_, next);
        if (!started_) {  // nothing has been heard yet, no transition needed
            now_ = next;
            return;
        }
        if (now_.bypass && next.bypass) {
            now_ = next;
            return;
        }
        old_ = now_;
        std::swap(state_, oldState_);
        now_ = next;
        std::fill(state_.begin(), state_.end(), _mm_setzero_pd());
        for (int i = 0; i < now_.count; ++i)
            for (int j = 0; j < old_.count; ++j)
                if (now_.source[i] == old_.source[j] && now_.type[i] == old_.type[j])
                    for (int p = 0; p < pairs_; ++p) {
                        stateFor(state_, p)[2 * i] = stateFor(oldState_, p)[2 * j];
                        stateFor(state_, p)[2 * i + 1] = stateFor(oldState_, p)[2 * j + 1];
                    }
        fadeLeft_ = fadeLength_;
    }

    // Read(channel, frame) -> double, Write(channel, frame, double).
    // Must not be called while bitExact(); the caller copies the samples itself then.
    template <class Read, class Write>
    void process(int frames, Read&& read, Write&& write) {
        const FlushDenormals guard;
        started_ = true;
        alignas(16) __m128d wet[kBlock], dry[kBlock];
        for (int start = 0; start < frames; start += kBlock) {
            const int n = std::min(kBlock, frames - start);
            const bool fading = fadeLeft_ > 0;
            const double fadeStep = 1.0 / fadeLength_;
            const double fadeFrom = 1.0 - fadeLeft_ * fadeStep;
            for (int p = 0; p < pairs_; ++p) {
                const int left = 2 * p, right = std::min(2 * p + 1, channels_ - 1);
                for (int i = 0; i < n; ++i) wet[i] = _mm_set_pd(read(right, start + i), read(left, start + i));
                if (fading) {
                    std::memcpy(dry, wet, sizeof(__m128d) * n);
                    run(old_, stateFor(oldState_, p), dry, n);
                }
                run(now_, stateFor(state_, p), wet, n);
                if (fading)
                    for (int i = 0; i < n; ++i) {
                        const double w = std::min(1.0, fadeFrom + (i + 1) * fadeStep);
                        wet[i] = _mm_add_pd(_mm_mul_pd(wet[i], _mm_set1_pd(w)), _mm_mul_pd(dry[i], _mm_set1_pd(1.0 - w)));
                    }
                for (int i = 0; i < n; ++i) {
                    write(left, start + i, _mm_cvtsd_f64(wet[i]));
                    if (right != left) write(right, start + i, _mm_cvtsd_f64(_mm_unpackhi_pd(wet[i], wet[i])));
                }
            }
            if (fading) fadeLeft_ = std::max(0, fadeLeft_ - n);
        }
        recoverFromInvalidInput();
    }

    // Call instead of process() when the block was copied untouched.
    void copied() { started_ = true; }

    // Largest filter memory, used to decide whether a tail is still ringing.
    double residue() const {
        double m = 0.0;
        for (int p = 0; p < pairs_; ++p)
            for (int i = 0; i < 2 * now_.count; ++i) {
                alignas(16) double v[2];
                _mm_store_pd(v, stateFor(state_, p)[i]);
                m = std::max({m, std::fabs(v[0]), std::fabs(v[1])});
            }
        return m;
    }

private:
    static constexpr int kBlock = 128;

    struct FlushDenormals {
        unsigned saved = _mm_getcsr();
        FlushDenormals() { _mm_setcsr(saved | 0x8040); }
        ~FlushDenormals() { _mm_setcsr(saved); }
    };

    static __m128d* stateFor(std::vector<__m128d>& s, int pair) { return s.data() + static_cast<size_t>(pair) * kMaxBands * 2; }
    static const __m128d* stateFor(const std::vector<__m128d>& s, int pair) {
        return s.data() + static_cast<size_t>(pair) * kMaxBands * 2;
    }

    // Transposed direct form II, two channels at a time.
    static void run(const Program& p, __m128d* state, __m128d* x, int n) {
        if (p.gain != 1.0) {
            const __m128d g = _mm_set1_pd(p.gain);
            for (int i = 0; i < n; ++i) x[i] = _mm_mul_pd(x[i], g);
        }
        for (int k = 0; k < p.count; ++k) {
            const Biquad& c = p.filter[k];
            const __m128d b0 = _mm_set1_pd(c.b0), b1 = _mm_set1_pd(c.b1), b2 = _mm_set1_pd(c.b2);
            const __m128d a1 = _mm_set1_pd(c.a1), a2 = _mm_set1_pd(c.a2);
            __m128d s1 = state[2 * k], s2 = state[2 * k + 1];
            for (int i = 0; i < n; ++i) {
                const __m128d in = x[i];
                const __m128d out = _mm_add_pd(_mm_mul_pd(b0, in), s1);
                s1 = _mm_add_pd(_mm_sub_pd(_mm_mul_pd(b1, in), _mm_mul_pd(a1, out)), s2);
                s2 = _mm_sub_pd(_mm_mul_pd(b2, in), _mm_mul_pd(a2, out));
                x[i] = out;
            }
            state[2 * k] = s1;
            state[2 * k + 1] = s2;
        }
    }

    // One NaN or infinity from a misbehaving application must not silence the output for good.
    void recoverFromInvalidInput() {
        for (auto* s : {&state_, &oldState_})
            for (int p = 0; p < pairs_; ++p) {
                const int used = 2 * (s == &state_ ? now_.count : (fadeLeft_ ? old_.count : 0));
                __m128d* v = stateFor(*s, p);
                __m128d sum = _mm_setzero_pd();
                for (int i = 0; i < used; ++i) sum = _mm_add_pd(sum, _mm_sub_pd(v[i], v[i]));
                if (_mm_movemask_pd(_mm_cmpeq_pd(sum, _mm_setzero_pd())) != 3)
                    for (int i = 0; i < used; ++i) v[i] = _mm_setzero_pd();
            }
    }

    double fs_ = 0.0;
    int channels_ = 0, pairs_ = 0;
    std::vector<__m128d> state_, oldState_;
    Program now_, old_;
    int fadeLength_ = 64, fadeLeft_ = 0;
    bool started_ = false;
};

}  // namespace eq
