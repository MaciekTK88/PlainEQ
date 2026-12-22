// Everything PlainEQ changes on the system, and how it is put back.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace setup {

// Registry locations; the tests point these at a copy.
struct Roots {
    HKEY hive = HKEY_LOCAL_MACHINE;
    std::wstring render = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render";
    std::wstring state = L"SOFTWARE\\PlainEQ";
    std::wstring protection = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Audio";
    std::wstring equalizerApo = L"SOFTWARE\\EqualizerAPO";
    std::wstring plugins;  // where every DAW looks for VST3 plugins; empty: the real folder
};

enum class Slot { Endpoint, Mode };  // preferred position in the effect chain, and the fallback
enum class Attachment {
    No,
    Yes,
    Lost  // was attached, but a driver update or a sound setting removed or disabled it
};

Attachment attachment(const Roots& roots, const std::wstring& deviceGuid);
std::vector<std::wstring> attachedDevices(const Roots& roots);
bool allowUnsignedEffects(const Roots& roots);
void restoreProtection(const Roots& roots, bool always = false);  // does nothing while an output still uses PlainEQ
// Both return an empty string on success, otherwise what went wrong.
std::wstring attach(const Roots& roots, const std::wstring& deviceGuid, Slot slot);
std::wstring detach(const Roots& roots, const std::wstring& deviceGuid);

std::wstring programFolder();
std::wstring standardPluginFolder(const Roots& roots = {});
std::wstring pluginFolder(const Roots& roots = {});  // the chosen one, or the standard one
bool pluginInstalled(const Roots& roots = {});
// Puts the plugin into a folder, or removes it if that is empty. Returns what went wrong.
std::wstring placePlugin(const Roots& roots, const std::wstring& folder, const void* data, DWORD size);
bool programInstalled();  // there is a copy in Program Files
bool needsUpdate();  // PlainEQ is installed, but this is another copy of the program

// Run in the elevated copy of the program. The outcome is written for the window to show.
int applyElevated(const std::vector<std::wstring>& devices, const std::wstring& pluginFolder);  // empty: no plugin
int removeElevated();
std::wstring lastResult();

std::vector<std::wstring> split(const std::wstring& text, wchar_t separator);
std::wstring quoted(const std::wstring& path);  // for a command line

}  // namespace setup
