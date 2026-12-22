#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

struct IMMDeviceEnumerator;

struct Device {
    std::wstring guid;     // {xxxxxxxx-...}, lower case
    std::wstring name;     // "Headphones (USB DAC)"
    bool isDefault = false;
    bool plugged = true;
    double sampleRate = 48000;
    bool digital = false;  // S/PDIF: a socket that rarely has anything connected
    bool cable = false;    // VB-CABLE: a virtual sound card that only passes sound on to programs
    int channels = 2;
    bool driverLoopback = false;  // see route.h: not suited for the detour
};

// Playback devices that are connected or merely unplugged; the default one first.
std::vector<Device> listDevices();

// Calls back (on some other thread) when devices or the default change.
class DeviceWatcher {
public:
    explicit DeviceWatcher(std::function<void()> changed);
    ~DeviceWatcher();
    DeviceWatcher(const DeviceWatcher&) = delete;
    DeviceWatcher& operator=(const DeviceWatcher&) = delete;

private:
    struct Client;
    Client* client_ = nullptr;
    IMMDeviceEnumerator* enumerator_ = nullptr;
};
