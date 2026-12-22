// Carries audio from the clock of one sound device to the clock of another, with a small delay.
// Samples are copied untouched. Two clocks can drift apart a little, typically by 0 to 100
// millionths (a few samples per second at most). That is dealt with in three ways:
//  1. The delay may float by 10 ms. The drift is measured and remembered; if input will run short,
//     10 ms or 15 minutes' worth of it is kept in store from the start.
//  2. In silence, such as between two songs, the delay is brought back to what it should be.
//  3. If neither is enough, the signal is read slightly faster or slower for a minute, until the delay
//     is back, with a 64-point windowed sinc (error below -120 dB). Then it is copied again.
//     Or, if jumps(true) was called, up to 12 ms are left out or repeated at once, where it fits best.
// No system calls and no allocation after prepare(); used from one thread.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace route {

// Windows adds its own dither of up to 2^-31 to everything it plays. 16- and 24-bit audio lies on
// a grid 256 times coarser, so the original sample can be restored exactly.
inline float clean(float x) {
    const double q = std::nearbyint(x * 8388608.0) / 8388608.0;
    return std::fabs(x - q) <= 5e-10 ? static_cast<float>(q) + 0.0f : x;
}

class Bridge {
public:
    static constexpr int kHalf = 32;

    // drift: what drift() returned for the same two devices earlier.
    void prepare(int channels, double rate, double drift = 0) {
        channels_ = channels;
        rate_ = rate;
        margin_ = rate * 0.0035;
        ring_.assign(static_cast<size_t>(kFrames) * channels, 0.0f);
        for (int k = 0; k < 2 * kHalf; ++k) {
            const double a = kPi * (k - kHalf + 1) / kHalf;
            cos_[k] = std::cos(a), sin_[k] = std::sin(a);
        }
        known_ = 0;
        cushion_ = 0;
        learn(drift);
        reset();
    }
    // Starts over, but keeps the measured drift.
    void reset() {
        std::fill(ring_.begin(), ring_.end(), 0.0f);
        read_ = write_ = kFrames;
        playing_ = false;
        part_ = speed_ = 0;
        gapAt_ = -1;
        restartAverage();
    }

    // Never plays faster or slower, but jumps instead: every sample heard is an original one.
    void jumps(bool on) {
        jumps_ = on;
        if (on) speed_ = 0;
        else searching_ = false;
    }
    uint32_t jumped() const { return jumped_; }  // how often

    // Interleaved input that arrived at time t (seconds); null means silence.
    void push(const float* x, int frames, double t) {
        if (frames <= 0 || frames > kFrames / 4) return;
        if (gapAt_ >= 0 && t - gapAt_ < 0.1) margin_ = std::min(margin_ * 1.5, rate_ * 0.02);  // the input was late: allow more time
        gapAt_ = -1;
        if (write_ - read_ + frames > kFrames / 2) read_ = write_, playing_ = false, part_ = 0;  // nobody is listening
        period_ = std::max(period_, frames);
        for (int i = 0; i < frames;) {
            const int at = static_cast<int>(write_ & (kFrames - 1)), n = std::min(frames - i, kFrames - at);
            float* to = &ring_[static_cast<size_t>(at) * channels_];
            if (x) for (int k = 0; k < n * channels_; ++k) to[k] = clean(x[i * channels_ + k]);
            else std::fill(to, to + n * channels_, 0.0f);
            write_ += n;
            i += n;
        }
        arrived_ = t;
    }

    // Interleaved output wanted at time t; always filled, with silence if there is nothing to play.
    void pull(float* out, int frames, double t) {
        int i = 0;
        const double level = available() + std::clamp((t - arrived_) * rate_, 0.0, static_cast<double>(period_));  // as if input arrived evenly
        const double target = period_ + margin_ + kHalf + cushion_;
        if (!playing_) {
            const double wait = target + frames - level;
            if (available() == 0 || wait >= frames) {
                std::fill(out, out + frames * channels_, 0.0f);
                return;
            }
            i = std::max(0, static_cast<int>(wait));
            std::fill(out, out + i * channels_, 0.0f);
            playing_ = true;
            part_ = speed_ = waiting_ = 0;
            settling_ = 2;
            restartAverage();
        }
        if (settling_ == 0 && std::fabs(waiting_) > rate_ * 0.0005) catchUp(frames);
        int taken = frames - i, seam = -1, by = 0;
        if (searching_ && speed_ == 0 && part_ == 0 && findSeam(taken, seam, by)) seam += i, taken += by;
        while (i < frames) {
            if (i == seam) {
                seam = -1;
                read_ += by;
                waiting_ -= by, start_ -= by;
                ++jumped_;
                restartAverage();
                settle();
            }
            if ((speed_ != 0 || part_ != 0) && available() > kHalf + 1) {
                between(part_, out + i * channels_);
                if (trace) trace[i] = position();
                ++i, ++read_;
                if (speed_ != 0) {
                    part_ += speed_;
                } else {  // the clocks agree: glide to the nearest whole sample, then copy again
                    const double glide = 1.0 / 4096;
                    if (part_ < glide || part_ > 1 - glide) part_ = std::round(part_);
                    else part_ += part_ < 0.5 ? -glide : glide;
                }
                if (part_ >= 1) ++read_, part_ -= 1;
                else if (part_ < 0) --read_, part_ += 1;
                continue;
            }
            part_ = 0;  // exact, or running dry: then what is left is copied
            const int at = static_cast<int>(read_ & (kFrames - 1)), n = std::min({(seam > i ? seam : frames) - i, kFrames - at, available()});
            if (n == 0) {
                std::fill(out + i * channels_, out + frames * channels_, 0.0f);
                playing_ = false;
                gapAt_ = t;
                ++gaps_;
                return;
            }
            memcpy(out + i * channels_, &ring_[static_cast<size_t>(at) * channels_], sizeof(float) * n * channels_);
            if (trace) for (int k = 0; k < n; ++k) trace[i + k] = position() + k;
            read_ += n;
            i += n;
        }
        if (count_ < kLevels) levels_[count_++] = static_cast<float>(level - taken);
        span_ += frames;
        if (span_ >= rate_) {
            // The median does not care about single late wake-ups.
            std::nth_element(levels_, levels_ + count_ / 2, levels_ + count_);
            waiting_ = levels_[count_ / 2] - target;
            restartAverage();
            if (settling_ == 0) follow();
            else if (--settling_ == 0) settle(), start_ = waiting_, applied_ = 0, age_ = 0;  // devices start unevenly; the resulting level is kept
        }
    }

    double delay() const { return (period_ + margin_ + kHalf + cushion_ + waiting_) / rate_; }  // seconds
    double position() const { return static_cast<double>(read_ - kFrames) + part_; }  // of the next output sample
    double* trace = nullptr;  // for tests: receives the input position of each output sample
    bool playing() const { return playing_; }
    bool exact() const { return speed_ == 0 && part_ == 0; }
    double waiting() const { return waiting_; }           // input in store beyond the plan, samples; for tests
    double drift() const { return known_; }               // samples per second at 48 kHz
    double correction() const { return speed_ * 1e6; }  // millionths
    uint32_t gaps() const { return gaps_; }

private:
    static constexpr int kFrames = 1 << 16;
    static constexpr double kPi = 3.14159265358979323846;
    int available() const { return static_cast<int>(write_ - read_); }
    bool quietAt(int64_t at, float limit) const {
        const float* x = &ring_[static_cast<size_t>(at & (kFrames - 1)) * channels_];
        return std::all_of(x, x + channels_, [=](float v) { return std::fabs(v) <= limit; });
    }
    void restartAverage() { count_ = 0, span_ = 0; }

    // From here on the delay floats freely around the present level.
    void settle() {
        usual_ = std::clamp(waiting_, -rate_ * 0.0005, rate_ * 0.012);
        speed_ = 0;
        searching_ = false;
    }

    // With a known shortage of input, more of it is kept in store.
    void learn(double drift) {
        known_ = std::clamp(drift, -48.0, 48.0);
        const double wanted = std::clamp(-known_ * 900, 0.0, 480.0) / 48000 * rate_;
        if (std::fabs(wanted - cushion_) < rate_ * 0.002 && (wanted > 0 || cushion_ == 0)) return;
        const double change = wanted - cushion_;
        cushion_ = wanted;
        waiting_ -= change, usual_ -= change, start_ -= change;
    }

    // Once per second. All in samples at 48 kHz.
    void follow() {
        const double unit = 48000 / rate_;
        ++age_;
        applied_ += speed_ * 48000;
        const double drift = ((waiting_ - start_) * unit + applied_) / age_;  // how fast input piles up
        if (age_ >= 60) learn(drift);
        if (age_ >= 600) start_ = waiting_, applied_ = 0, age_ = 0;  // clocks change with temperature
        if (speed_ == 0 && waiting_ * unit > -72 - cushion_ * unit && (waiting_ - usual_) * unit < std::max(96.0, 480 - usual_ * unit)) return;
        const double error = waiting_ * unit;
        if (std::fabs(error) < 24) return settle();
        if (jumps_) {  // the seam may take up to 20 seconds to find, or half a millisecond of drift
            if (!searching_) searching_ = true, patience_ = 0;
            impatience_ = std::max(1 / 20.0, std::fabs(age_ ? drift : known_) / 24);
            return;
        }
        const bool urgent = error < -90 - cushion_ * unit;
        speed_ = std::clamp((age_ ? drift : known_) + (urgent ? 0.3 * error : std::clamp(0.1 * error, -12.0, 12.0)), -48.0, 48.0) / 48000;
    }

    // In a pause, some of the silence is left out or repeated, so that the delay is as planned again.
    // Beyond 5 ms, noise below -84 dB counts as silence too, because many recordings have no other.
    void catchUp(int frames) {
        const int around = static_cast<int>(rate_ * 0.003), surplus = static_cast<int>(waiting_);
        const float quiet = std::fabs(waiting_) > rate_ * 0.005 ? 1.0f / 16384 : 0.0f;
        const int look = std::min(available() - frames - kHalf, std::max(surplus, 0) + around);
        int n = 0;
        while (n < look && quietAt(read_ + n, quiet)) ++n;
        if (n < around) return;  // a zero crossing, not a pause
        if (surplus > 0) {
            n -= around;
        } else {
            n = 0;
            while (n < -surplus && quietAt(read_ - 1 - n, quiet)) ++n;
            n = n < around && n < -surplus ? 0 : -n;
        }
        if (n == 0) return;
        read_ += n;
        waiting_ -= n, start_ -= n;
        restartAverage();
        settle();
        part_ = 0;
    }

    // Where to jump within the next frames, and how far: to a place where the sound goes on almost as it
    // would have without the jump. The longer none turns up, the less similar it has to be.
    bool findSeam(int frames, int& at, int& by) {
        constexpr int kSide = 8;
        patience_ += frames / rate_ * impatience_;
        const int wanted = static_cast<int>(std::fabs(waiting_)), step = std::max(1, static_cast<int>(rate_ / 48000 + 0.5)) * 8;
        const bool leaveOut = waiting_ > 0;
        const int least = std::max(1, leaveOut ? wanted * 4 / 10 : wanted * 6 / 10);
        const int most = leaveOut ? wanted : std::max(wanted, std::min(wanted + static_cast<int>(rate_ * 0.004), static_cast<int>(rate_ * 0.012)));  // a little more in store does no harm
        double best = 0.01 * std::pow(200.0, std::min(patience_, 1.0));  // from -40 dB to anything
        best *= best;
        bool found = false;
        for (int p = kSide; p < frames; p += step) {
            for (int n = least; n <= most; ++n) {
                const int shift = leaveOut ? n : -n;
                if (leaveOut && available() < frames + n + kSide) break;
                double apart = 0, loud = 2 * kSide * channels_ * 1e-9;
                for (int k = -kSide; k < kSide; ++k) {
                    const float* a = &ring_[static_cast<size_t>((read_ + p + k) & (kFrames - 1)) * channels_];
                    const float* b = &ring_[static_cast<size_t>((read_ + p + k + shift) & (kFrames - 1)) * channels_];
                    for (int c = 0; c < channels_; ++c) {
                        const double x = a[c], y = b[c];
                        apart += (x - y) * (x - y), loud += x * x + y * y;
                    }
                }
                if (apart < best * loud) best = apart / loud, at = p, by = shift, found = true;
            }
        }
        return found;
    }

    // The signal at read_ + d, 0 <= d < 1.
    void between(double d, float* out) const {
        if (d == 0) {
            memcpy(out, &ring_[static_cast<size_t>(read_ & (kFrames - 1)) * channels_], sizeof(float) * channels_);
            return;
        }
        const double s = std::sin(kPi * d) / kPi, ca = std::cos(kPi * d / kHalf), sa = std::sin(kPi * d / kHalf);
        double weight[2 * kHalf], sum = 0;
        for (int i = 0; i < 2 * kHalf; ++i) {
            const int k = i - kHalf + 1;
            const double c = ca * cos_[i] + sa * sin_[i], c2 = 2 * c * c - 1, c3 = c * (2 * c2 - 1);  // Blackman-Harris window
            weight[i] = (k & 1 ? -s : s) / (d - k) * (0.35875 + 0.48829 * c + 0.14128 * c2 + 0.01168 * c3);
            sum += weight[i];
        }
        for (int ch = 0; ch < channels_; ++ch) {
            double y = 0;
            for (int i = 0; i < 2 * kHalf; ++i) y += weight[i] * ring_[static_cast<size_t>((read_ + i - kHalf + 1) & (kFrames - 1)) * channels_ + ch];
            out[ch] = static_cast<float>(y / sum);
        }
    }

    int channels_ = 2, period_ = 0, count_ = 0, settling_ = 2, age_ = 0;
    double part_ = 0;    // the read position is read_ + part_
    double speed_ = 0;   // read this much faster than one sample per sample
    double known_ = 0;   // how fast input piles up, samples per second at 48 kHz, measured over at least a minute
    double cushion_ = 0; // input kept in store because of it
    double rate_ = 48000, margin_ = 120, arrived_ = 0, gapAt_ = -1, span_ = 0, waiting_ = 0;
    double usual_ = 0;   // the level of waiting_ after the start
    double start_ = 0;   // waiting_ when age_ was 0
    double applied_ = 0; // corrected since then
    int64_t read_ = 0, write_ = 0;
    bool playing_ = false, jumps_ = false, searching_ = false;
    double patience_ = 0, impatience_ = 0.05;  // 0..1, and how much it grows per second
    uint32_t gaps_ = 0, jumped_ = 0;
    static constexpr int kLevels = 1024;
    float levels_[kLevels]{};
    std::vector<float> ring_;
    double cos_[2 * kHalf]{}, sin_[2 * kHalf]{};
};

}  // namespace route
