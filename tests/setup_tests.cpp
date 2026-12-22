// Runs the install logic on a private copy (under HKEY_CURRENT_USER) of this computer's real
// playback devices and checks that uninstalling restores every value exactly.
#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "../src/apo/ids.h"
#include "../src/app/setup.h"
#include "check.h"

static const std::wstring kBase = L"Software\\PlainEQ-SelfTest";
static const std::wstring kFx = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},";
static const wchar_t kOff[] = L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5";

using Snapshot = std::map<std::wstring, std::pair<DWORD, std::vector<BYTE>>>;

static void dump(HKEY root, const std::wstring& path, const std::wstring& prefix, Snapshot& out) {
    HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &k)) return;
    out[prefix + L"\\"] = {0, {}};
    std::vector<wchar_t> name(16384);
    for (DWORD i = 0;; ++i) {
        DWORD n = 16384, type = 0, size = 0;
        if (RegEnumValueW(k, i, name.data(), &n, nullptr, &type, nullptr, &size)) break;
        std::vector<BYTE> data(size);
        RegQueryValueExW(k, name.data(), nullptr, &type, data.data(), &size);
        std::wstring lowered = name.data();
        CharLowerW(lowered.data());
        out[prefix + L"\\" + lowered] = {type, data};
    }
    std::vector<std::wstring> keys;
    for (DWORD i = 0;; ++i) {
        DWORD n = 16384;
        if (RegEnumKeyExW(k, i, name.data(), &n, nullptr, nullptr, nullptr, nullptr)) break;
        keys.push_back(name.data());
    }
    RegCloseKey(k);
    for (auto& s : keys) dump(root, path + L"\\" + s, prefix + L"\\" + s, out);
}
static Snapshot snap(const std::wstring& path) {
    Snapshot s;
    dump(HKEY_CURRENT_USER, path, L"", s);
    return s;
}
static std::vector<std::wstring> get(const std::wstring& key, const std::wstring& name) {
    wchar_t b[4096];
    DWORD size = sizeof b, type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ, &type, b, &size)) return {};
    if (type == REG_SZ) return {b};
    return setup::split(std::wstring(b, size / 2), L'\0');
}
static DWORD num(const std::wstring& key, const wchar_t* name) {
    DWORD v = 0, size = 4;
    RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v;
}
static std::string text(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
static int files(const std::wstring& folder) {
    std::error_code e;
    int n = 0;
    for (auto& f : std::filesystem::directory_iterator(folder, e)) n += f.is_regular_file();
    return n;
}

// The plugin: written, moved, replaced and removed, and never in two places.
static void plugin(setup::Roots roots) {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / L"PlainEQ-SelfTest";
    fs::remove_all(base);
    const std::wstring a = roots.plugins = (base / L"standard").wstring(), b = (base / L"D\u0179wi\u0119k & VST 3").wstring(), c = (base / L"link").wstring(), name = L"\\PlainEQ.vst3";
    fs::create_directories(base), fs::create_directory(b);
    auto place = [&](const std::wstring& folder, const char* what) { return setup::placePlugin(roots, folder, what, static_cast<DWORD>(strlen(what))); };
    CHECK(setup::pluginFolder(roots) == a && !setup::pluginInstalled(roots), "nothing yet, standard folder");
    CHECK(place(a, "one").empty() && text(a + name) == "one" && setup::pluginInstalled(roots) && setup::pluginFolder(roots) == a, "standard folder is created");
    CHECK(place(b, "two").empty() && text(b + name) == "two" && setup::pluginInstalled(roots) && setup::pluginFolder(roots) == b && files(a) == 0, "moved to another folder");
    CHECK(place(b, "three").empty() && text(b + name) == "three" && files(b) == 1, "updated there");
    {
        std::ofstream(base / L"file") << "x";
        CHECK(!place((base / L"file").wstring(), "four").empty() && !place(L"VST3", "four").empty() && place(L"", "").empty(), "places that cannot work, then removed");
    }
    CHECK(!setup::pluginInstalled(roots) && files(b) == 0 && setup::pluginFolder(roots) == a, "removed, and the folder forgotten");
    CHECK(place(b, "five").empty() && !place((base / L"file").wstring(), "six").empty() && text(b + name) == "five" && setup::pluginFolder(roots) == b, "a failed move leaves the old one");
    {
        HMODULE used = nullptr;  // as in a DAW that is running
        wchar_t system[MAX_PATH];
        GetSystemDirectoryW(system, MAX_PATH);
        CopyFileW((std::wstring(system) + L"\\version.dll").c_str(), (b + name).c_str(), FALSE);
        used = LoadLibraryExW((b + name).c_str(), nullptr, 0);
        CHECK(used && place(a, "seven").empty() && text(a + name) == "seven" && GetFileAttributesW((b + name).c_str()) == INVALID_FILE_ATTRIBUTES, "moved while in use");
        if (used) FreeLibrary(used);
    }
    // A link to the standard folder is the same place: the plugin must not be deleted as "the other copy".
    _wsystem((L"mklink /J \"" + c + L"\" \"" + a + L"\" >nul").c_str());
    CHECK(GetFileAttributesW((c + name).c_str()) != INVALID_FILE_ATTRIBUTES, "link");
    CHECK(place(c, "eight").empty() && text(a + name) == "eight" && text(c + name) == "eight", "through a link");
    CHECK(place(a, "nine").empty() && text(a + name) == "nine" && setup::pluginFolder(roots) == a, "and back");
    CHECK(place(L"", "").empty() && files(a) == 0, "removed");
    for (const std::wstring& path : {std::wstring(L"D:\\"), b, a}) {
        int n = 0;
        PWSTR* argv = CommandLineToArgvW((L"x.exe --vst3 " + setup::quoted(path) + L" --more").c_str(), &n);
        CHECK(n == 4 && path == argv[2], "command line");
        LocalFree(argv);
    }
    RemoveDirectoryW(c.c_str());
    fs::remove_all(base);
}

static bool isOurs(const std::wstring& s) { return _wcsicmp(s.c_str(), kPlainEqApoClsidText) == 0; }
static bool real(const std::wstring& s) { return !s.empty() && s != L"{00000000-0000-0000-0000-000000000000}"; }

// Values and subkeys only; RegCopyTree would also copy the permissions of the audio service.
static void copyKey(HKEY from, HKEY to) {
    std::vector<wchar_t> name(16384);
    for (DWORD i = 0;; ++i) {
        DWORD n = 16384, type = 0, size = 0;
        if (RegEnumValueW(from, i, name.data(), &n, nullptr, &type, nullptr, &size)) break;
        std::vector<BYTE> data(size);
        RegQueryValueExW(from, name.data(), nullptr, &type, data.data(), &size);
        RegSetValueExW(to, name.data(), 0, type, data.data(), size);
    }
    for (DWORD i = 0;; ++i) {
        DWORD n = 16384;
        if (RegEnumKeyExW(from, i, name.data(), &n, nullptr, nullptr, nullptr, nullptr)) break;
        HKEY a, b;
        if (RegOpenKeyExW(from, name.data(), 0, KEY_READ, &a)) continue;
        RegCreateKeyExW(to, name.data(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &b, nullptr);
        copyKey(a, b);
        RegCloseKey(a), RegCloseKey(b);
    }
}

int main() {
    RegDeleteTreeW(HKEY_CURRENT_USER, kBase.c_str());
    setup::Roots roots{HKEY_CURRENT_USER, kBase + L"\\Render", kBase + L"\\State"};
    const wchar_t* live = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render";
    HKEY source, target;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, live, 0, KEY_READ, &source)) return printf("no playback devices to test with\n"), 0;
    RegCreateKeyExW(HKEY_CURRENT_USER, roots.render.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &target, nullptr);
    copyKey(source, target);
    std::vector<std::wstring> guids;
    wchar_t name[128];
    for (DWORD i = 0, n = 128; !RegEnumKeyExW(target, i, name, &n, nullptr, nullptr, nullptr, nullptr); ++i, n = 128) guids.push_back(name);
    // One device without any effect list, as class-compliant interfaces may have.
    const std::wstring bare = L"{00000000-1111-2222-3333-444444444444}";
    HKEY k;
    RegCreateKeyExW(target, bare.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr);
    RegCloseKey(k);
    guids.push_back(bare);

    int vendorOff = 0, composite = 0;
    for (auto slot : {setup::Slot::Endpoint, setup::Slot::Mode})
        for (auto& g : guids) {
            const std::wstring device = roots.render + L"\\" + g, fx = device + L"\\FxProperties";
            const Snapshot before = snap(device);
            const bool off = num(fx, kOff) != 0, multi = !get(fx, kFx + L"13").empty() || !get(fx, kFx + L"14").empty() || !get(fx, kFx + L"15").empty();
            std::vector<std::wstring> vendor[3];
            for (int i = 0; i < 3; ++i)
                for (auto& s : get(fx, kFx + std::to_wstring((multi ? 13 : 5) + i))) if (real(s)) vendor[i].push_back(s);

            CHECK(setup::attachment(roots, g) == setup::Attachment::No, "clean start");
            const std::wstring e = setup::attach(roots, g, slot);
            CHECK(e.empty(), "attach %ls: %ls", g.c_str(), e.c_str());
            CHECK(setup::attachment(roots, g) == setup::Attachment::Yes, "attached %ls", g.c_str());
            CHECK(num(fx, kOff) == 0, "enhancement switch");
            const bool multiNow = !get(fx, kFx + L"13").empty() || !get(fx, kFx + L"14").empty() || !get(fx, kFx + L"15").empty();
            int found = 0;
            for (int i = 0; i < 3; ++i) {
                std::vector<std::wstring> now;
                for (auto& s : get(fx, kFx + std::to_wstring((multiNow ? 13 : 5) + i))) if (real(s)) (isOurs(s) ? (void)++found : now.push_back(s));
                if (off) CHECK(now.empty(), "manufacturer effects were off and must stay off: %ls stage %d", g.c_str(), i);
                else CHECK(now == vendor[i], "manufacturer effects must be kept: %ls stage %d", g.c_str(), i);
            }
            CHECK(found == 1, "exactly one PlainEQ in the chain, found %d", found);
            vendorOff += off, composite += multi;

            CHECK(setup::attach(roots, g, slot).empty(), "attaching twice");
            CHECK(setup::detach(roots, g).empty(), "detach");
            CHECK(snap(device) == before, "device not restored exactly: %ls", g.c_str());
            CHECK(setup::attachment(roots, g) == setup::Attachment::No, "clean end");

            // A driver update replaces the list while PlainEQ is attached: keep the new list, drop PlainEQ.
            CHECK(setup::attach(roots, g, slot).empty(), "attach again");
            const wchar_t fresh[] = L"{99999999-8888-7777-6666-555555555555}";
            const std::wstring single = kFx + std::to_wstring(slot == setup::Slot::Endpoint ? 7 : 6);
            for (int i : {13, 14, 15}) RegDeleteKeyValueW(HKEY_CURRENT_USER, fx.c_str(), (kFx + std::to_wstring(i)).c_str());
            RegSetKeyValueW(HKEY_CURRENT_USER, fx.c_str(), single.c_str(), REG_SZ, fresh, sizeof fresh);
            CHECK(setup::attachment(roots, g) == setup::Attachment::Lost, "loss must be noticed");
            CHECK(setup::detach(roots, g).empty(), "detach after driver update");
            CHECK(get(fx, single) == std::vector<std::wstring>{fresh}, "new driver setting must survive");
            RegDeleteTreeW(HKEY_CURRENT_USER, device.c_str());  // fresh copy for the next round
            if (g != bare) {
                HKEY from, to;
                RegOpenKeyExW(source, g.c_str(), 0, KEY_READ, &from);
                RegCreateKeyExW(target, g.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &to, nullptr);
                copyKey(from, to);
                RegCloseKey(from), RegCloseKey(to);
            } else {
                RegCreateKeyExW(target, bare.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr);
                RegCloseKey(k);
            }
        }
    CHECK(setup::attachedDevices(roots).empty(), "nothing left in the PlainEQ key");

    // The protected audio setting: absent, 0 or 1 before; kept while an output needs it, then put back.
    roots.protection = kBase + L"\\Audio", roots.equalizerApo = kBase + L"\\EqualizerAPO";
    auto protection = [&] {
        DWORD v = 0, size = 4;
        return RegGetValueW(HKEY_CURRENT_USER, roots.protection.c_str(), L"DisableProtectedAudioDG", RRF_RT_REG_DWORD, nullptr, &v, &size) ? -1 : static_cast<int>(v);
    };
    for (int was : {-1, 0, 1}) {
        RegDeleteTreeW(HKEY_CURRENT_USER, roots.protection.c_str());
        const DWORD v = was;
        if (was >= 0) RegSetKeyValueW(HKEY_CURRENT_USER, roots.protection.c_str(), L"DisableProtectedAudioDG", REG_DWORD, &v, 4);
        CHECK(setup::attach(roots, guids[0], setup::Slot::Endpoint).empty(), "attach");
        CHECK(setup::allowUnsignedEffects(roots) && setup::allowUnsignedEffects(roots) && protection() == 1, "effects allowed");
        setup::restoreProtection(roots);
        CHECK(protection() == 1, "still needed by an output");
        CHECK(setup::detach(roots, guids[0]).empty(), "detach");
        setup::restoreProtection(roots);
        CHECK(protection() == was, "was %d, is %d", was, protection());
        CHECK(setup::allowUnsignedEffects(roots) && protection() == 1, "allowed a second time");
        setup::restoreProtection(roots, true);
        CHECK(protection() == was, "second time: was %d, is %d", was, protection());
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, roots.protection.c_str());
    HKEY other;
    RegCreateKeyExW(HKEY_CURRENT_USER, roots.equalizerApo.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &other, nullptr);
    RegCloseKey(other);
    CHECK(setup::allowUnsignedEffects(roots), "allow");
    setup::restoreProtection(roots, true);
    CHECK(protection() == 1, "Equalizer APO is installed and needs it");
    plugin(roots);
    printf("%zu devices, both positions; %d cases with manufacturer effects switched off, %d with effect lists\n", guids.size(), vendorOff, composite);
    RegCloseKey(source), RegCloseKey(target);
    RegDeleteTreeW(HKEY_CURRENT_USER, kBase.c_str());
    return report("setup_tests");
}
