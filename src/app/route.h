// Working without any installation: Windows plays into an output nobody listens to, PlainEQ
// picks the sound up there (WASAPI loopback), equalizes it and plays it on the real output.
//
//   programs -> Windows mixer -> spare output -> PlainEQ -> the output you listen on
//
// Needs no driver, no administrator rights and no change to Windows' protected audio mode.
#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <thread>

namespace route {

// The sound path. Runs on its own thread; settings come from, and the meter goes to, the same
// mapped files that the effect inside Windows uses (see core/live.h).
class Path {
public:
    ~Path() { stop(); }
    void start(const std::wstring& spare, const std::wstring& listen);
    void stop();
    void gain(double g) { gain_ = static_cast<float>(g); }  // from Detour::gain()
    void jumps(bool on) { jumps_ = on; }  // see Bridge::jumps(); may be changed at any time

    bool connected() const { return connected_; }    // both outputs could be opened
    double delayMs() const { return delay_; }        // what the detour adds
    bool sameRate() const { return sameRate_; }      // no sample rate conversion by Windows on the way
    double correction() const { return correction_; }  // speed difference of the two devices being evened out, millionths
    uint32_t gaps() const { return gaps_; }
    uint32_t jumped() const { return jumped_; }  // since the start
    double drift() const { return drift_; }      // how fast the first device runs ahead, samples per second at 48 kHz
    double waiting() const { return waiting_; }  // tests: input in store beyond the plan, samples

    // Tests: sees every block handed to the output.
    std::function<void(const float* samples, int frames, int channels)> tap;

private:
    void run();
    bool session();  // false if an output could not be opened
    std::wstring spare_, listen_;
    std::thread thread_;
    HANDLE stop_ = nullptr;
    std::atomic<float> gain_{1};
    std::atomic<bool> connected_{false}, sameRate_{true}, jumps_{false};
    std::atomic<double> delay_{0}, correction_{0}, waiting_{0}, drift_{0};
    std::atomic<uint32_t> gaps_{0}, jumped_{0};
};

// The Windows side: which output is the standard one, and the volumes. What is changed is noted in
// the registry (HKCU\Software\PlainEQ\Route) first, so it can be put back after a crash or power cut.
class Detour {
public:
    explicit Detour(std::function<void(bool muted, bool volumeMoved)> volumeKeys) : volumeKeys_(std::move(volumeKeys)) {}
    ~Detour() { end(); }
    // keepSilent: something that could be heard is connected to the spare output, so it stays muted.
    bool begin(const std::wstring& spare, const std::wstring& listen, bool keepSilent);
    // Makes the spare output the standard one again if it is not, and continues on this output.
    bool listenOn(const std::wstring& listen);
    void end();                                 // everything back
    bool active() const { return !spare_.empty(); }
    const std::wstring& spare() const { return spare_; }
    const std::wstring& listen() const { return listen_; }
    bool keptSilent() const { return keptSilent_; }

    // What the path has to do about the volume control: 0 when muted; otherwise 1, because Windows has
    // already applied the volume, unless the spare output has a volume control in hardware.
    double gain() const;
    void keysPressed(bool nowMuted, bool volumeMoved);  // hand over what volumeKeys reported, on the main thread

    // Level of the real output: what 100 % on the Windows volume control means. 0..100
    double loudest() const;
    void setLoudest(double percent);

private:
    struct Watch;
    void attach(const std::wstring& listen);
    void setMuted(bool on);
    void matchRate();
    std::wstring spare_, listen_;
    bool keptSilent_ = false, muted_ = false, hardwareVolume_ = false;
    unsigned long triedRate_ = 0;
    float reference_ = 1;  // level of the real output in decibels, 1 if unknown
    std::function<void(bool, bool)> volumeKeys_;
    Watch* watch_ = nullptr;
};

// Whether recording what an output plays gives the driver's version of it, which may be late or altered,
// instead of Windows' own exact copy. Empty if this version of Windows does not tell.
std::optional<bool> driverLoopback(const std::wstring& guid);

std::wstring standardOutput(bool calls = false);
bool makeStandard(const std::wstring& guid, bool media, bool calls);  // calls: for communication programs
bool canBeSilenced(const std::wstring& guid);  // muting it does not mute what PlainEQ picks up
bool isActive(const std::wstring& guid);

// Puts back what a PlainEQ that is no longer running left behind. True if there was something.
bool repair();
void startGuard();            // a tiny second process that calls repair() should this one crash
int guard(DWORD processId);   // its main function

}  // namespace route
