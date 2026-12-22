// The path between two sound devices, with simulated device clocks.
#include <chrono>
#include <random>
#include <string>

#include "../src/core/bridge.h"
#include "check.h"

using route::Bridge;

static void grid() {
    std::mt19937 r(1);
    std::uniform_real_distribution<double> dither(-4.6566e-10, 4.6566e-10);
    int wrong = 0;
    for (int bits : {16, 24})
        for (int i = 0; i < 400000; ++i) {
            const double full = std::ldexp(1.0, bits - 1);
            const float x = static_cast<float>(std::floor(std::uniform_real_distribution<double>(-full, full)(r)) / full);
            const float heard = static_cast<float>(x + dither(r)), back = route::clean(heard);
            wrong += memcmp(&back, &x, 4) != 0;
        }
    CHECK(wrong == 0, "%d of 800000 16- and 24-bit samples not restored exactly", wrong);
    double worst = 0;
    for (int i = 0; i < 400000; ++i) {
        const float x = static_cast<float>(std::uniform_real_distribution<double>(-1, 1)(r));
        worst = std::max(worst, std::fabs(static_cast<double>(route::clean(x)) - x));
    }
    CHECK(worst <= 5e-10, "other audio changed by %g", worst);
}

struct Outcome { double worstDb = -400; uint32_t gaps = 0; double ppm = 0; long long same = 0, all = 0; double least = 1e9, most = -1e9; bool exact = true, untouched = true; };

// Two devices whose clocks differ by ppm, woken up with some jitter; the input is a tone.
static Outcome simulate(double rate, int period, double ppm, double seconds, double jitterMs, bool pauses = false) {
    Bridge b;
    b.prepare(2, rate);
    std::mt19937 r(7);
    std::uniform_real_distribution<double> jitter(0, jitterMs / 1000);
    const double step = 2 * 3.14159265358979323846 * 997 / rate, in = period / (rate * (1 + ppm * 1e-6)), out = period / rate;
    auto tone = [&](double n) { return pauses && std::fmod(n, rate * 12) < rate * 0.3 ? 0.0 : 0.9 * std::sin(step * n); };  // with a pause every 12 seconds
    std::vector<float> x(period * 2), y(period * 2);
    std::vector<double> at(period);
    b.trace = at.data();
    Outcome o;
    int64_t written = 0;
    double nextIn = 0, nextOut = 0.0037, ti = nextIn, to = nextOut;
    while (nextOut < seconds) {
        if (ti <= to) {
            for (int i = 0; i < period; ++i, ++written) x[i * 2] = static_cast<float>(tone(static_cast<double>(written))), x[i * 2 + 1] = -x[i * 2];
            b.push(x.data(), period, ti);
            nextIn += in;
            ti = nextIn + jitter(r);
        } else {
            std::fill(at.begin(), at.end(), -1.0);
            b.pull(y.data(), period, to);
            for (int i = 0; i < period; ++i) {
                if (at[i] < 0) continue;
                ++o.all, o.same += at[i] == std::floor(at[i]);
                const double want = tone(at[i]), error = std::fabs(y[i * 2] - want);
                if (at[i] > 100) o.worstDb = std::max(o.worstDb, 20 * std::log10(error + 1e-20));
                if (at[i] == std::floor(at[i]) && y[i * 2] != route::clean(static_cast<float>(want))) o.exact = false;
                CHECK(y[i * 2 + 1] == -y[i * 2], "channels differ");
            }
            if (b.correction() != 0) o.untouched = false;
            o.ppm = std::max(o.ppm, std::fabs(b.correction()));
            if (nextOut > 3 && at[0] >= 0) {
                const double delay = (nextOut * (1 + ppm * 1e-6) * rate - at[0]) / rate;  // from the first possible moment to the hand-over
                o.least = std::min(o.least, delay), o.most = std::max(o.most, delay);
            }
            nextOut += out;
            to = nextOut + jitter(r) + (nextOut < 0.06 ? 0.008 : 0);  // devices do not start evenly
        }
    }
    o.gaps = b.gaps();
    return o;
}

// An hour of sound without any pause. The positions of all samples are known, so every one that is
// not being corrected is compared with the original.
static void hour(double ppm, double known, bool jumps) {
    constexpr int kPeriod = 480, kTable = 4801;
    Bridge b;
    b.prepare(2, 48000, known);
    b.jumps(jumps);
    std::mt19937 r(3);
    std::uniform_real_distribution<double> jitter(0, 0.001);
    std::vector<float> table(kTable), x(kPeriod * 2), y(kPeriod * 2);
    for (float& v : table) v = static_cast<float>(static_cast<int>(r() % 60000) - 30000) / 32768;
    std::vector<double> at(kPeriod);
    b.trace = at.data();
    const double in = kPeriod / (48000 * (1 + ppm * 1e-6)), out = 0.01;
    double nextIn = 0, nextOut = 0.0037, ti = 0, to = nextOut, firstCorrection = 0, most = 0;
    long long same = 0, all = 0, wrong = 0;
    double least = 1, before = -1, farthest = 0;
    uint32_t seams = 0;
    int64_t written = 0;
    while (nextOut < 3600) {
        if (ti <= to) {
            for (int i = 0; i < kPeriod; ++i, ++written) x[i * 2] = x[i * 2 + 1] = table[written % kTable];
            b.push(x.data(), kPeriod, ti);
            nextIn += in;
            ti = nextIn + jitter(r);
        } else {
            std::fill(at.begin(), at.end(), -1.0);
            b.pull(y.data(), kPeriod, to);
            for (int i = 0; i < kPeriod; ++i) {
                if (at[i] < 0) continue;
                const int64_t n = static_cast<int64_t>(at[i]);
                ++all;
                if (before >= 0 && jumps && at[i] != before + 1) ++seams, farthest = std::max(farthest, std::fabs(at[i] - before - 1));
                before = at[i];
                if (static_cast<double>(n) == at[i]) ++same, wrong += y[i * 2] != table[n % kTable] || y[i * 2 + 1] != table[n % kTable];
            }
            if (!firstCorrection && b.correction() != 0) firstCorrection = nextOut;
            most = std::max(most, b.delay()), least = std::min(least, b.delay());
            nextOut += out;
            to = nextOut + jitter(r);
        }
    }
    printf("  an hour without a pause, clocks %+5.1f ppm apart%s: %.2f %% of samples untouched, first correction after %.0f min, %u gaps, delay %.1f to %.1f ms, drift measured %+.1f ppm\n", ppm, known ? " (known)" : "", 100.0 * same / all,
           firstCorrection / 60, b.gaps(), least * 1000, most * 1000, b.drift() / 0.048);
    if (jumps) {
        printf("  only by jumping: %u times in the hour, by up to %.1f ms\n", seams, farthest / 48);
        CHECK(same == all && firstCorrection == 0, "not every sample is an original one");
        CHECK(seams == b.jumped() && seams > 0 && seams <= 3600 / 60 && farthest < 48 * 12.5, "%u seams, %u jumps, %.0f samples", seams, b.jumped(), farthest);
    }
    CHECK(b.gaps() == 0 && wrong == 0, "%u gaps, %lld wrong samples", b.gaps(), wrong);
    CHECK(same > all * 0.85, "corrected too much");
    CHECK(least > 0.012, "only %.1f ms left", least * 1000);
    CHECK(most < 0.026, "delay %.1f ms", most * 1000);
    CHECK(std::fabs(b.drift() / 0.048 - ppm) < 3, "measured %.1f", b.drift() / 0.048);
}

// How well the seams of the jumps are hidden, with a chord that never repeats exactly, and some noise.
static void seams(double rate, double ppm) {
    const int period = static_cast<int>(rate / 100);
    Bridge b;
    b.prepare(2, rate);
    b.jumps(true);
    std::mt19937 r(5);
    std::normal_distribution<double> noise(0, 0.0005);
    std::vector<float> all, x(period * 2), y(period * 2);
    std::vector<double> at(period);
    b.trace = at.data();
    double nextIn = 0, nextOut = 0.0037, before = -1, worst = 0, sum = 0;
    int count = 0;
    bool original = true;
    double slowest = 0;
    while (nextOut < 100) {
        if (nextIn <= nextOut) {
            for (int i = 0; i < period; ++i) {
                const double t = static_cast<double>(all.size()) / rate;
                double v = noise(r);
                for (double f : {110.0, 164.81, 220.7, 277.2, 329.6, 659.3, 1318.5, 2489.0}) v += 0.09 * std::exp(-std::fmod(t * 1.7 + f, 1.0) * 2) * std::sin(6.283185307179586 * f * t + 0.3 * std::sin(t * 5));
                all.push_back(static_cast<float>(v));
                x[i * 2] = all.back(), x[i * 2 + 1] = 0.5f * all.back();
            }
            b.push(x.data(), period, nextIn);
            nextIn += period / (rate * (1 + ppm * 1e-6));
        } else {
            std::fill(at.begin(), at.end(), -1.0);
            const auto begin = std::chrono::steady_clock::now();
            b.pull(y.data(), period, nextOut);
            slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
            for (int i = 0; i < period; ++i) {
                if (at[i] < 0) continue;
                const auto n = static_cast<size_t>(at[i]);
                original = original && static_cast<double>(n) == at[i] && y[i * 2] == route::clean(all[n]);
                if (before >= 0 && at[i] != before + 1) {  // what follows, compared with what would have followed
                    double apart = 0, loud = 0;
                    for (int k = 0; k < 8; ++k) {
                        const double p = all[static_cast<size_t>(before) + 1 + k], q = n + k < all.size() ? all[n + k] : 0;
                        apart += (p - q) * (p - q);
                    }
                    for (int k = 0; k < 480; ++k) loud += std::pow(all[n - k], 2);
                    const double part = std::sqrt(apart / 8 / (loud / 480));
                    worst = std::max(worst, part), sum += part, ++count;
                }
                before = at[i];
            }
            nextOut += period / rate;
        }
    }
    printf("  %6.0f Hz, clocks %+4.0f ppm apart, jumping: %d seams in 100 s, step %.0f dB on average, %.0f dB at worst, %u gaps, search takes up to %.2f ms\n", rate, ppm, count, 20 * std::log10(sum / std::max(count, 1) + 1e-9), 20 * std::log10(worst + 1e-9), b.gaps(), slowest);
    CHECK(original && b.gaps() == 0 && b.correction() == 0, "every sample must be an original one");
    CHECK(count > 0 && worst < (std::fabs(ppm) < 200 ? 0.1 : 0.25), "a seam can be heard: %.3f", worst);
}

int main(int argc, char** argv) {
    if (argc > 2) {  // hour <ppm> <known drift> [jumps]
        hour(atof(argv[1]), atof(argv[2]), argc > 3);
        return report("route_tests");
    }
    grid();
    const double only = argc > 1 ? atof(argv[1]) : 0;
    for (double rate : {44100.0, 48000.0, 96000.0})
        for (double ppm : {0.0, 70.0, -70.0, 400.0, -400.0}) {
            if (only && rate != only) continue;
            const Outcome o = simulate(rate, static_cast<int>(rate / 100), ppm, 60, 1.0);
            printf("  %6.0f Hz, clocks %+4.0f ppm apart: %3.0f %% of samples untouched, corrected by up to %3.0f, %u gaps, error %.0f dB, delay %.1f to %.1f ms\n", rate, ppm, 100.0 * o.same / o.all, o.ppm, o.gaps, o.worstDb,
                   o.least * 1000, o.most * 1000);
            CHECK(o.gaps == 0, "the sound was interrupted");
            CHECK(o.worstDb < -120, "error %.1f dB", o.worstDb);
            CHECK(o.exact, "whole positions must be untouched samples");
            CHECK(o.most < 0.034, "delay %.1f ms", o.most * 1000);
            CHECK(o.ppm < (std::fabs(ppm) < 100 ? 350 : 1000.5), "corrected by %.0f", o.ppm);
            if (ppm == 0) CHECK(o.untouched && o.worstDb < -140 && o.most - o.least < 0.001, "equal clocks need no correction");
        }
    for (double ppm : {150.0, -60.0, 400.0, -400.0}) seams(only ? only : 48000, ppm);
    // With a pause now and then, moderate drift never needs a correction: every sample stays as it is.
    for (double ppm : {7.0, -7.0, 60.0, -60.0}) {
        const double rate = only ? only : 48000;
        const Outcome o = simulate(rate, static_cast<int>(rate / 100), ppm, 60, 1.0, true);
        printf("  %6.0f Hz, clocks %+4.0f ppm apart, music with pauses: %s, %u gaps, delay %.1f to %.1f ms\n", rate, ppm, o.untouched && o.exact ? "every sample untouched" : "corrected", o.gaps, o.least * 1000, o.most * 1000);
        CHECK(o.untouched && o.exact && o.gaps == 0 && o.most - o.least < 0.012, "not exact");
    }
    // A short sound after silence comes out complete, bit for bit, and is followed by silence.
    Bridge b;
    b.prepare(2, 48000);
    std::vector<float> x(960), y(960), all;
    double t = 0;
    for (int k = 0; k < 960; ++k) x[k] = static_cast<float>(k - 480) / 32768;
    b.push(x.data(), 480, t);
    for (int k = 0; k < 12; ++k, t += 0.01) b.pull(y.data(), 480, t + 0.004), all.insert(all.end(), y.begin(), y.end());
    size_t first = 0;
    while (first < all.size() && all[first] == 0) ++first;
    CHECK(first + 960 <= all.size() && !memcmp(&all[first], x.data(), 960 * 4), "a short sound is incomplete");
    for (size_t k = first + 960; k < all.size(); ++k) CHECK(all[k] == 0, "silence expected");
    // Delay that is only there because the devices started unevenly goes away in the next pause.
    {
        Bridge z;
        z.prepare(2, 48000);
        const double before = 0.008;
        double most = 0, last = 0;
        bool corrected = false;
        for (int k = 0; k < 600; ++k) {
            const bool pause = k > 400 && k < 420;
            for (int i = 0; i < 480; ++i) x[i * 2] = x[i * 2 + 1] = pause ? 0.0f : static_cast<float>((k * 480 + i) % 1000 + 1) / 32768;
            z.push(x.data(), 480, k * 0.01);
            if (k == 1) continue;  // the output misses a turn
            z.pull(y.data(), 480, k * 0.01 + before);
            if (k < 400) most = std::max(most, z.delay());
            last = z.delay();
            corrected = corrected || z.correction() != 0;
        }
        printf("  uneven start: delay %.1f ms, after a pause %.1f ms\n", most * 1000, last * 1000);
        CHECK(last < most - 0.004 && z.gaps() == 0 && !corrected, "extra delay stays");
    }
    return report("route_tests");
}
