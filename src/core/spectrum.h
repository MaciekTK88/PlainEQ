// The live spectrum behind the curve. The audio thread only copies samples into a SoundTap;
// everything else happens in the window. No Windows dependency.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <utility>
#include <vector>

namespace eq {

// The last moments of the output. One writer, which never waits, and one reader.
struct SoundTap {
    static constexpr uint32_t kFrames = 16384;
    std::atomic<uint64_t> written;
    std::atomic<float> samples[kFrames * 2];

    // Read(channel, frame) -> sample. More than two channels are folded into two.
    template <class Read>
    void write(int frames, int channels, Read&& read) {
        const uint64_t at = written.load(std::memory_order_relaxed);
        for (int f = std::max(0, frames - static_cast<int>(kFrames)); f < frames; ++f) {
            float l = static_cast<float>(read(0, f)), r = channels > 1 ? static_cast<float>(read(1, f)) : l;
            for (int c = 2; c < channels; ++c) (c & 1 ? r : l) += static_cast<float>(read(c, f));
            const size_t i = (at + f) % kFrames * 2;
            samples[i].store(l, std::memory_order_relaxed);
            samples[i + 1].store(r, std::memory_order_relaxed);
        }
        written.store(at + frames, std::memory_order_release);
    }
};
static_assert(std::atomic<float>::is_always_lock_free);

// Level per sixth of an octave, in dB: a full-scale sine reads 0, and pink noise is flat, so
// that balanced music looks level. Two transforms: a short one that keeps up with the music,
// and one on slowed-down samples that can tell low notes apart.
class Spectrum {
public:
    struct Bar { double low, high; float db; };
    static constexpr int kPerOctave = 6;
    static constexpr float kFloor = -100.0f;
    static constexpr double kSplit = 400.0;       // Hz, between the two transforms
    static constexpr float kFallPerSecond = 40;   // dB

    const std::vector<Bar>& bars() const { return bars_; }

    // Takes what is new. True if there is something new to draw.
    bool update(const SoundTap* tap, double rate, double seconds) {
        bool changed = rate != rate_;
        if (changed) prepare(rate);
        const uint64_t now = tap ? tap->written.load(std::memory_order_acquire) : 0;
        const bool fresh = tap && tap == tap_ && now != seen_;
        if (tap != tap_ || now < seen_) seen_ = now, tap_ = tap, clear();
        if (fresh) {
            if (now - seen_ > SoundTap::kFrames - kMargin) seen_ = now - (SoundTap::kFrames - kMargin), clear();
            for (; seen_ < now; ++seen_) {
                const size_t i = seen_ % SoundTap::kFrames * 2;
                push({tap->samples[i].load(std::memory_order_relaxed), tap->samples[i + 1].load(std::memory_order_relaxed)});
            }
            measure(high_, highAt_, 1, highSum_);
            measure(low_, lowAt_, slow_, lowSum_);
        }
        for (Bar& b : bars_) {
            float db = kFloor;
            if (fresh) {
                const bool low = b.high < kSplit;
                const double power = low ? between(lowSum_, b, rate_ / slow_ / static_cast<double>(low_.size())) : between(highSum_, b, rate_ / static_cast<double>(high_.size()));
                db = std::max(kFloor, static_cast<float>(10 * std::log10(std::max(power, 1e-12))));
            }
            db = std::max({db, b.db - kFallPerSecond * static_cast<float>(seconds), kFloor});
            changed |= db != b.db;
            b.db = db;
        }
        return changed;
    }

private:
    using Pair = std::complex<float>;  // left and right
    static constexpr uint64_t kMargin = 4096;  // the writer may be this far ahead of what it has announced

    void prepare(double rate) {
        rate_ = rate;
        size_t size = 4096;
        while (static_cast<double>(size) < 4096 * rate / 68000) size *= 2;  // about 12 Hz apart
        high_.assign(size, {});
        slow_ = std::max(1, static_cast<int>(std::lround(rate / 6000)));
        low_.assign(2048, {});  // about 3 Hz apart
        average_.assign(1, 1.0f);  // three plain averages in a row; quiet where slowing down would fold
        for (int pass = 0; pass < 3; ++pass) {
            std::vector<float> next(average_.size() + slow_ - 1, 0.0f);
            for (size_t i = 0; i < average_.size(); ++i)
                for (int k = 0; k < slow_; ++k) next[i + k] += average_[i] / static_cast<float>(slow_);
            average_ = std::move(next);
        }
        turn_.resize(std::max(size, low_.size()) / 2);
        for (size_t i = 0; i < turn_.size(); ++i) turn_[i] = std::polar(1.0f, static_cast<float>(-3.14159265358979 * static_cast<double>(i) / static_cast<double>(turn_.size())));
        bars_.clear();
        const double half = std::exp2(0.5 / kPerOctave);
        for (int i = -34; i <= 26; ++i) {  // 20 Hz to 20 kHz
            const double f = 1000 * std::exp2(static_cast<double>(i) / kPerOctave);
            if (f * half < rate / 2) bars_.push_back({f / half, f * half, kFloor});
        }
        clear();
    }
    void clear() {
        std::fill(high_.begin(), high_.end(), Pair{});
        std::fill(low_.begin(), low_.end(), Pair{});
        highAt_ = lowAt_ = 0;
        phase_ = 0;
    }

    void push(Pair x) {
        if (!(std::norm(x) < 1e12f)) x = {};  // also catches what is not a number
        high_[highAt_] = x;
        highAt_ = (highAt_ + 1) % high_.size();
        if (++phase_ < slow_) return;
        phase_ = 0;
        Pair v{};
        const size_t n = high_.size();
        for (size_t i = 0; i < average_.size(); ++i) v += high_[(highAt_ + n - 1 - i) % n] * average_[i];
        low_[lowAt_] = v;
        lowAt_ = (lowAt_ + 1) % low_.size();
    }

    // Running sum of the power up to each frequency.
    void measure(const std::vector<Pair>& ring, size_t at, int slow, std::vector<double>& sum) {
        const size_t n = ring.size(), whole = turn_.size();
        work_.resize(n);
        for (size_t i = 0, j = 0; i < n; ++i) {  // Hann window, in bit-reversed order
            const size_t angle = std::min(i, n - i) * (2 * whole / n);
            work_[j] = ring[(at + i) % n] * (0.5f - 0.5f * (angle < whole ? turn_[angle].real() : -1.0f));
            size_t bit = n >> 1;
            for (; bit && (j & bit); bit >>= 1) j ^= bit;
            j |= bit;
        }
        for (size_t half = 1; half < n; half *= 2) {
            const size_t step = whole / half;
            for (size_t a = 0; a < n; a += 2 * half)
                for (size_t k = 0; k < half; ++k) {
                    const Pair p = work_[a + k], q = work_[a + k + half], t = turn_[k * step];
                    const Pair r{q.real() * t.real() - q.imag() * t.imag(), q.real() * t.imag() + q.imag() * t.real()};
                    work_[a + k] = p + r, work_[a + k + half] = p - r;
                }
        }
        const double scale = 32.0 / (3.0 * static_cast<double>(n) * static_cast<double>(n)) / 4;
        sum.resize(n / 2 + 1);
        double total = 0;
        for (size_t k = 0; k < n / 2; ++k) {
            double p = (std::norm(work_[k]) + std::norm(work_[(n - k) % n])) * scale;  // both channels together
            if (slow > 1 && k) {  // what the averages took away
                const double w = 3.14159265358979 * static_cast<double>(k) / static_cast<double>(n);
                p /= std::pow(std::sin(w) / (slow * std::sin(w / slow)), 6);
            }
            sum[k] = total;
            total += p;
        }
        sum[n / 2] = total;
    }
    static double between(const std::vector<double>& sum, const Bar& b, double spacing) {
        auto upTo = [&](double f) {
            const double x = std::clamp(f / spacing + 0.5, 0.0, static_cast<double>(sum.size() - 1));
            const size_t i = std::min(static_cast<size_t>(x), sum.size() - 2);
            return sum[i] + (sum[i + 1] - sum[i]) * (x - static_cast<double>(i));
        };
        return upTo(b.high) - upTo(b.low);
    }

    double rate_ = 0;
    int slow_ = 1, phase_ = 0;
    const SoundTap* tap_ = nullptr;
    uint64_t seen_ = 0;
    std::vector<Pair> high_, low_, work_, turn_;
    size_t highAt_ = 0, lowAt_ = 0;
    std::vector<float> average_;
    std::vector<double> highSum_, lowSum_;
    std::vector<Bar> bars_;
};

}  // namespace eq
