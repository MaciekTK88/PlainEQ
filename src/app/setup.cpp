#include "setup.h"

#include <aclapi.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <sddl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winternl.h>
#include <wrl/client.h>

#include <algorithm>
#include <optional>

#include "../apo/ids.h"
#include "../core/live.h"
#include "resource.h"

using Microsoft::WRL::ComPtr;

namespace setup {

namespace {

// Value names in an endpoint's FxProperties key
const std::wstring kEffect = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},";  // + index
const std::wstring kModes = L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},";   // + 5, 6, 7
constexpr wchar_t kEnhancementsOff[] = L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5";
constexpr wchar_t kDefaultMode[] = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}";
constexpr wchar_t kNoGuid[] = L"{00000000-0000-0000-0000-000000000000}";
constexpr wchar_t kProtectionValue[] = L"DisableProtectedAudioDG";
constexpr wchar_t kUninstallKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PlainEQ";
const std::wstring kClassKey = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kPlainEqApoClsidText;
const std::wstring kApoKey = std::wstring(L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\") + kPlainEqApoClsidText;

struct Value {
    DWORD type = REG_NONE;
    std::vector<BYTE> data;
    bool operator==(const Value&) const = default;
};
using Maybe = std::optional<Value>;

class Key {
public:
    Key() = default;
    ~Key() { if (h_) RegCloseKey(h_); }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    bool open(HKEY hive, const std::wstring& path, REGSAM access) { return ok(RegOpenKeyExW(hive, path.c_str(), 0, access | KEY_WOW64_64KEY, &h_)); }
    bool create(HKEY hive, const std::wstring& path, DWORD options = 0) {
        return ok(RegCreateKeyExW(hive, path.c_str(), 0, nullptr, options, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, nullptr, &h_, nullptr));
    }
    Maybe read(const std::wstring& name) const {
        Value v;
        DWORD size = 0;
        if (!h_ || RegQueryValueExW(h_, name.c_str(), nullptr, &v.type, nullptr, &size) != ERROR_SUCCESS) return {};
        v.data.resize(size);
        if (RegQueryValueExW(h_, name.c_str(), nullptr, &v.type, v.data.data(), &size) != ERROR_SUCCESS) return {};
        v.data.resize(size);
        return v;
    }
    bool write(const std::wstring& name, const Maybe& v) {
        if (v) return ok(RegSetValueExW(h_, name.c_str(), 0, v->type, v->data.data(), static_cast<DWORD>(v->data.size())));
        const LSTATUS s = RegDeleteValueW(h_, name.c_str());
        return ok(s == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : s);
    }
    DWORD count(bool subkeys) const {
        DWORD keys = 0, values = 0;
        RegQueryInfoKeyW(h_, nullptr, nullptr, nullptr, &keys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
        return subkeys ? keys : values;
    }
    HKEY get() const { return h_; }
    LSTATUS error() const { return error_; }

private:
    bool ok(LSTATUS s) { error_ = s; return s == ERROR_SUCCESS; }
    HKEY h_ = nullptr;
    LSTATUS error_ = 0;
};

Value textValue(const std::wstring& s) {
    const auto* p = reinterpret_cast<const BYTE*>(s.c_str());
    return {REG_SZ, {p, p + (s.size() + 1) * 2}};
}
Value listValue(const std::vector<std::wstring>& items) {
    std::wstring all;
    for (auto& i : items) all += i + L'\0';
    const auto* p = reinterpret_cast<const BYTE*>(all.c_str());
    return {REG_MULTI_SZ, {p, p + (all.size() + 1) * 2}};
}
Value numberValue(DWORD n) {
    const auto* p = reinterpret_cast<const BYTE*>(&n);
    return {REG_DWORD, {p, p + 4}};
}
std::vector<std::wstring> items(const Maybe& v) {
    if (!v || (v->type != REG_SZ && v->type != REG_MULTI_SZ)) return {};
    std::wstring all(reinterpret_cast<const wchar_t*>(v->data.data()), v->data.size() / 2);
    auto parts = split(all, L'\0');
    if (v->type == REG_SZ && parts.size() > 1) parts.resize(1);
    return parts;
}
DWORD number(const Maybe& v) {
    DWORD n = 0;
    if (v && v->type == REG_DWORD && v->data.size() == 4) memcpy(&n, v->data.data(), 4);
    return n;
}
bool same(const std::wstring& a, const std::wstring& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
bool ours(const std::wstring& clsid) { return same(clsid, kPlainEqApoClsidText); }

// Effects named by a value, without empty entries and without PlainEQ itself.
std::vector<std::wstring> effects(const Maybe& v) {
    auto list = items(v);
    std::erase_if(list, [](const std::wstring& s) { return s.empty() || same(s, kNoGuid) || ours(s); });
    return list;
}

std::wstring problem(const std::wstring& what, LSTATUS code) { return what + L" (error " + std::to_wstring(code) + L")"; }

bool enablePrivilege(const wchar_t* name) {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    TOKEN_PRIVILEGES tp{1, {{{}, SE_PRIVILEGE_ENABLED}}};
    const bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) && AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

// Creates or deletes FxProperties where Windows only lets the audio service do so. The restore
// privilege of an administrator is enough; owner and permissions of the key are left alone.
bool openPrivileged(HKEY hive, const std::wstring& path, Key& key) {
    enablePrivilege(SE_RESTORE_NAME);
    enablePrivilege(SE_BACKUP_NAME);
    return key.create(hive, path, REG_OPTION_BACKUP_RESTORE);
}
void deleteEmptyKey(HKEY hive, const std::wstring& path) {
    {
        Key look;
        if (!look.open(hive, path, KEY_READ) || look.count(true) || look.count(false)) return;
    }
    if (RegDeleteKeyExW(hive, path.c_str(), KEY_WOW64_64KEY, 0) == ERROR_SUCCESS) return;
    Key k;
    if (!openPrivileged(hive, path, k)) return;
    using Fn = NTSTATUS(NTAPI*)(HANDLE);
    if (auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtDeleteKey"))) fn(k.get());
}

std::wstring deviceState(const Roots& r, const std::wstring& guid) { return r.state + L"\\Devices\\" + guid; }
std::wstring fxPath(const Roots& r, const std::wstring& guid) { return r.render + L"\\" + guid + L"\\FxProperties"; }

}  // namespace

std::vector<std::wstring> split(const std::wstring& text, wchar_t separator) {
    std::vector<std::wstring> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(separator, at);
        if (end == std::wstring::npos) end = text.size();
        if (end > at) out.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

// ---------------------------------------------------------------------------
// One device

Attachment attachment(const Roots& roots, const std::wstring& guid) {
    Key state, fx;
    if (!state.open(roots.hive, deviceState(roots, guid), KEY_READ)) return Attachment::No;
    if (!fx.open(roots.hive, fxPath(roots, guid), KEY_READ) || number(fx.read(kEnhancementsOff)) != 0) return Attachment::Lost;
    const auto slot = items(state.read(L"Slot"));
    const auto list = slot.empty() ? std::vector<std::wstring>{} : items(fx.read(slot[0]));
    return std::any_of(list.begin(), list.end(), ours) ? Attachment::Yes : Attachment::Lost;
}

std::vector<std::wstring> attachedDevices(const Roots& roots) {
    std::vector<std::wstring> out;
    Key k;
    if (!k.open(roots.hive, roots.state + L"\\Devices", KEY_READ)) return out;
    wchar_t name[128];
    for (DWORD i = 0;; ++i) {
        DWORD n = 128;
        if (RegEnumKeyExW(k.get(), i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        out.push_back(name);
    }
    return out;
}

std::wstring attach(const Roots& roots, const std::wstring& guid, Slot slot) {
    if (std::wstring e = detach(roots, guid); !e.empty()) return e;  // always start from the original state

    Key device;
    if (!device.open(roots.hive, roots.render + L"\\" + guid, KEY_READ)) return problem(L"This output no longer exists", device.error());
    const std::wstring path = fxPath(roots, guid);
    Key fx;
    bool created = false;
    if (!fx.open(roots.hive, path, KEY_READ | KEY_SET_VALUE)) {
        if (fx.error() != ERROR_FILE_NOT_FOUND) return problem(L"Cannot open the effect list of this output", fx.error());
        created = true;
        if (!fx.create(roots.hive, path) && !openPrivileged(roots.hive, path, fx)) return problem(L"Cannot create the effect list of this output", fx.error());
    }

    // What is there now?
    auto at = [&](int i) { return fx.read(kEffect + std::to_wstring(i)); };
    const bool composite = at(13) || at(14) || at(15);
    std::vector<std::wstring> stream, mode, endpoint;
    if (composite) {
        stream = effects(at(13)), mode = effects(at(14)), endpoint = effects(at(15));
    } else {
        stream = effects(at(5)), mode = effects(at(6)), endpoint = effects(at(7));
        if (stream.empty() && mode.empty() && endpoint.empty()) stream = effects(at(1)), mode = effects(at(2));  // Windows 7 style driver
    }
    // The user (or the driver) switched the manufacturer's enhancements off. PlainEQ needs the
    // switch on, so it takes them out of the list instead: they stay as silent as before.
    const bool vendorOff = number(fx.read(kEnhancementsOff)) != 0;
    if (vendorOff) stream.clear(), mode.clear(), endpoint.clear();
    auto& target = slot == Slot::Endpoint ? endpoint : mode;
    target.insert(target.begin(), kPlainEqApoClsidText);
    const bool lists = composite || stream.size() > 1 || mode.size() > 1 || endpoint.size() > 1;

    std::vector<std::pair<std::wstring, Maybe>> plan;
    auto put = [&](const std::wstring& name, const Maybe& v) {
        if (fx.read(name) != v) plan.emplace_back(name, v);
    };
    const std::vector<std::wstring>* chain[3] = {&stream, &mode, &endpoint};
    for (int i = 0; i < 3; ++i) {
        const std::wstring single = kEffect + std::to_wstring(5 + i), multi = kEffect + std::to_wstring(13 + i);
        if (lists) {
            put(multi, chain[i]->empty() ? Maybe{} : listValue(*chain[i]));
            if (vendorOff && !effects(fx.read(single)).empty()) put(single, {});
        } else if (!chain[i]->empty()) {
            const auto now = items(fx.read(single));
            if (now.size() != 1 || !same(now[0], chain[i]->front())) put(single, textValue(chain[i]->front()));
        } else if (!effects(fx.read(single)).empty()) {
            put(single, {});
        }
    }
    if (vendorOff)
        for (int i : {1, 2})
            if (!effects(at(i)).empty()) put(kEffect + std::to_wstring(i), {});
    if (vendorOff) put(kEnhancementsOff, numberValue(0));
    const int index = slot == Slot::Endpoint ? 7 : 6;
    if (items(fx.read(kModes + std::to_wstring(index))).empty()) put(kModes + std::to_wstring(index), listValue({kDefaultMode}));
    if (!fx.read(kEffect + L"0")) put(kEffect + L"0", textValue(kNoGuid));  // applies to every jack type

    // Write down how to undo it before touching anything.
    const std::wstring base = deviceState(roots, guid);
    Key state, original, written;
    if (!state.create(roots.hive, base) || !original.create(roots.hive, base + L"\\Original") || !written.create(roots.hive, base + L"\\Written"))
        return problem(L"Cannot store the backup", state.error());
    std::vector<std::wstring> touched;
    bool ok = true;
    for (auto& [name, v] : plan) {
        touched.push_back(name);
        if (const Maybe before = fx.read(name)) ok &= original.write(name, before);
        if (v) ok &= written.write(name, v);
    }
    ok &= state.write(L"Touched", listValue(touched));
    ok &= state.write(L"CreatedKey", numberValue(created));
    ok &= state.write(L"Slot", textValue(kEffect + std::to_wstring((lists ? 13 : 5) + (slot == Slot::Endpoint ? 2 : 1))));
    if (!ok) {
        RegDeleteTreeW(roots.hive, base.c_str());
        return L"Cannot store the backup";
    }
    for (auto& [name, v] : plan)
        if (!fx.write(name, v)) {
            const LSTATUS code = fx.error();
            detach(roots, guid);
            return problem(L"Windows refused the change to this output", code);
        }
    return {};
}

std::wstring detach(const Roots& roots, const std::wstring& guid) {
    const std::wstring base = deviceState(roots, guid);
    Key state;
    if (!state.open(roots.hive, base, KEY_READ)) return {};  // nothing of ours here
    {
        Key fx, original, written;
        original.open(roots.hive, base + L"\\Original", KEY_READ);
        written.open(roots.hive, base + L"\\Written", KEY_READ);
        if (fx.open(roots.hive, fxPath(roots, guid), KEY_READ | KEY_SET_VALUE)) {
            for (const std::wstring& name : items(state.read(L"Touched"))) {
                const Maybe now = fx.read(name), before = original.read(name);
                bool ok = true;
                if (now == written.read(name)) {
                    ok = fx.write(name, before);
                } else {
                    // A driver update or Windows changed it meanwhile: respect that, only remove PlainEQ.
                    const auto all = items(now);
                    if (std::any_of(all.begin(), all.end(), ours)) {
                        const auto rest = effects(now);
                        ok = fx.write(name, rest.empty() ? before : now->type == REG_SZ ? textValue(rest[0]) : listValue(rest));
                    }
                }
                if (!ok) return problem(L"Cannot restore the effect list", fx.error());
            }
        } else if (fx.error() != ERROR_FILE_NOT_FOUND) {
            return problem(L"Cannot open the effect list of this output", fx.error());
        }
    }
    if (number(state.read(L"CreatedKey"))) deleteEmptyKey(roots.hive, fxPath(roots, guid));
    RegDeleteTreeW(roots.hive, base.c_str());
    return {};
}

// ---------------------------------------------------------------------------
// The whole installation

namespace {

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

std::wstring effectPath() { return programFolder() + L"\\PlainEqApo.dll"; }
std::wstring programPath() { return programFolder() + L"\\PlainEQ.exe"; }
std::wstring shortcutPath() { return knownFolder(FOLDERID_CommonPrograms) + L"\\PlainEQ.lnk"; }
std::wstring resultPath() { return live::sharedFolder() + L"\\setup-result.txt"; }

std::wstring ownPath() {
    wchar_t p[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, p, MAX_PATH * 2);
    return p;
}

void setAside(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES || DeleteFileW(path.c_str())) return;
    const std::wstring old = path + L"." + std::to_wstring(GetTickCount64()) + L".old";  // still in use by a program
    if (MoveFileExW(path.c_str(), old.c_str(), 0)) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

bool writeFile(const std::wstring& path, const void* data, DWORD size) {
    setAside(path);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    const bool ok = WriteFile(f, data, size, &done, nullptr) && done == size;
    CloseHandle(f);
    return ok;
}

struct Resource {
    explicit Resource(int id) {
        HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        if (HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr) data = LockResource(g), size = SizeofResource(nullptr, r);
    }
    const void* data = nullptr;
    DWORD size = 0;
};
bool extract(int id, const std::wstring& path) {
    const Resource r(id);
    return r.data && writeFile(path, r.data, r.size);
}

// Two paths can lead to one file, for example through a folder link.
bool sameFile(const std::wstring& a, const std::wstring& b) {
    BY_HANDLE_FILE_INFORMATION info[2];
    const std::wstring* paths[] = {&a, &b};
    for (int i = 0; i < 2; ++i) {
        HANDLE f = CreateFileW(paths[i]->c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        const BOOL ok = GetFileInformationByHandle(f, &info[i]);
        CloseHandle(f);
        if (!ok) return false;
    }
    return info[0].dwVolumeSerialNumber == info[1].dwVolumeSerialNumber && info[0].nFileIndexHigh == info[1].nFileIndexHigh && info[0].nFileIndexLow == info[1].nFileIndexLow;
}

std::wstring pluginIn(const std::wstring& folder) { return folder + (folder.ends_with(L'\\') ? L"" : L"\\") + L"PlainEQ.vst3"; }

// Windows Audio, plus whatever depends on it.
class AudioService {
public:
    AudioService() {
        manager_ = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (manager_) service_ = OpenServiceW(manager_, L"Audiosrv", SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP | SERVICE_ENUMERATE_DEPENDENTS);
    }
    ~AudioService() {
        start();
        if (service_) CloseServiceHandle(service_);
        if (manager_) CloseServiceHandle(manager_);
    }
    bool stop() {
        if (!service_) return false;
        DWORD need = 0, n = 0;
        EnumDependentServicesW(service_, SERVICE_ACTIVE, nullptr, 0, &need, &n);
        std::vector<BYTE> buffer(need);
        auto* list = reinterpret_cast<ENUM_SERVICE_STATUSW*>(buffer.data());
        if (need && EnumDependentServicesW(service_, SERVICE_ACTIVE, list, need, &need, &n))
            for (DWORD i = 0; i < n; ++i)
                if (SC_HANDLE s = OpenServiceW(manager_, list[i].lpServiceName, SERVICE_QUERY_STATUS | SERVICE_STOP)) {
                    if (halt(s)) dependents_.push_back(list[i].lpServiceName);
                    CloseServiceHandle(s);
                }
        stopped_ = true;
        return halt(service_);
    }
    bool start() {
        if (!stopped_) return true;
        stopped_ = false;
        bool ok = StartServiceW(service_, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
        ok = ok && wait(service_, SERVICE_RUNNING);
        for (auto& name : dependents_)
            if (SC_HANDLE s = OpenServiceW(manager_, name.c_str(), SERVICE_START)) {
                StartServiceW(s, 0, nullptr);
                CloseServiceHandle(s);
            }
        dependents_.clear();
        return ok;
    }

private:
    static bool wait(SC_HANDLE s, DWORD state) {
        SERVICE_STATUS st{};
        for (int i = 0; i < 150; ++i) {
            if (!QueryServiceStatus(s, &st)) return false;
            if (st.dwCurrentState == state) return true;
            Sleep(100);
        }
        return false;
    }
    static bool halt(SC_HANDLE s) {
        SERVICE_STATUS st{};
        if (!ControlService(s, SERVICE_CONTROL_STOP, &st) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) return false;
        return wait(s, SERVICE_STOPPED);
    }
    SC_HANDLE manager_ = nullptr, service_ = nullptr;
    std::vector<std::wstring> dependents_;
    bool stopped_ = false;
};

enum class Test { Works, NotLoaded, NotPossible };

// Opens the output for a moment, in silence, and sees whether the audio engine really started PlainEQ.
Test testDevice(const std::wstring& guid) {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    DWORD state = 0;
    for (int i = 0; i < 30; ++i) {  // endpoints come back a moment after the service
        devices.Reset(), device.Reset();
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
            SUCCEEDED(devices->GetDevice((L"{0.0.0.00000000}." + guid).c_str(), &device)) && SUCCEEDED(device->GetState(&state)))
            break;
        Sleep(100);
    }
    if (!device || state != DEVICE_STATE_ACTIVE) return Test::NotPossible;
    live::Mapping<live::StatusPage> status;
    if (!status.open(live::statusPath(guid), true, true)) return Test::NotPossible;
    const uint32_t before = status.get()->starts.load();
    WAVEFORMATEX* format = nullptr;
    HRESULT hr = E_FAIL;
    for (int i = 0; i < 20 && FAILED(hr); ++i) {
        client.Reset();
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
        if (SUCCEEDED(hr) && !format) hr = client->GetMixFormat(&format);
        if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, format, nullptr);
        if (FAILED(hr)) Sleep(150);
    }
    UINT32 frames = 0;
    BYTE* data = nullptr;
    if (SUCCEEDED(hr) && SUCCEEDED(client->GetBufferSize(&frames)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))) && SUCCEEDED(render->GetBuffer(frames, &data)))
        render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT);
    if (SUCCEEDED(hr)) client->Start();
    bool started = false;
    for (int i = 0; i < 20 && !started; ++i) {
        started = status.get()->starts.load() != before;
        if (!started) Sleep(50);
    }
    if (client) client->Stop();
    CoTaskMemFree(format);
    if (started) return Test::Works;
    return FAILED(hr) ? Test::NotPossible : Test::NotLoaded;
}

std::wstring deviceName(const std::wstring& guid) {
    Key k;
    const Roots r;
    if (!k.open(r.hive, r.render + L"\\" + guid + L"\\Properties", KEY_READ)) return guid;
    const auto name = items(k.read(L"{a45c254e-df1c-4efd-8020-67d146a850e0},2")), adapter = items(k.read(L"{b3f8fa53-0004-438e-9003-51a46e139bfc},6"));
    return (name.empty() ? guid : name[0]) + (adapter.empty() ? L"" : L" (" + adapter[0] + L")");
}

// Data folder: users change settings, the audio engine (LOCAL SERVICE) reads them and reports back.
std::wstring prepareDataFolder() {
    const std::wstring folder = live::sharedFolder();
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)(A;OICI;0x1301bf;;;LS)", SDDL_REVISION_1, &sd, nullptr))
        return L"Cannot prepare permissions";
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    std::wstring error;
    if (!CreateDirectoryW(folder.c_str(), &sa)) {
        const DWORD attributes = GetFileAttributesW(folder.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error = L"Cannot create " + folder;
        } else {
            PACL acl = nullptr;
            BOOL present = FALSE, defaulted = FALSE;
            GetSecurityDescriptorDacl(sd, &present, &acl, &defaulted);
            std::wstring path = folder;
            SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);
        }
    }
    LocalFree(sd);
    return error;
}

void report(const std::wstring& text) {
    HANDLE f = CreateFileW(resultPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, text.data(), static_cast<DWORD>(text.size() * 2), &n, nullptr);
    CloseHandle(f);
}

bool registerEffect() {
    Key cls, server, apo;
    if (!cls.create(HKEY_LOCAL_MACHINE, kClassKey) || !server.create(HKEY_LOCAL_MACHINE, kClassKey + L"\\InprocServer32") || !apo.create(HKEY_LOCAL_MACHINE, kApoKey)) return false;
    bool ok = cls.write(L"", textValue(L"PlainEQ")) && server.write(L"", textValue(effectPath())) && server.write(L"ThreadingModel", textValue(L"Both"));
    ok = ok && apo.write(L"FriendlyName", textValue(L"PlainEQ")) && apo.write(L"Copyright", textValue(L"PlainEQ"));
    const std::pair<const wchar_t*, DWORD> numbers[] = {{L"MajorVersion", 1}, {L"MinorVersion", 0}, {L"Flags", 0xF}, {L"MinInputConnections", 1}, {L"MaxInputConnections", 1},
                                                        {L"MinOutputConnections", 1}, {L"MaxOutputConnections", 1}, {L"MaxInstances", 0xFFFFFFFF}, {L"NumAPOInterfaces", 1}};
    for (auto& [name, n] : numbers) ok = ok && apo.write(name, numberValue(n));
    return ok && apo.write(L"APOInterface0", textValue(L"{FD7F2B29-24D0-4B5C-B177-592C39F9CA10}"));  // IAudioProcessingObject
}

bool createShortcut() {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link->SetPath(programPath().c_str())) &&
           SUCCEEDED(link->SetDescription(L"Parametric equalizer for everything you hear")) && SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Save(shortcutPath().c_str(), TRUE));
}

void registerProgram() {
    Key k;
    if (!k.create(HKEY_LOCAL_MACHINE, kUninstallKey)) return;
    const std::wstring exe = programPath();
    k.write(L"DisplayName", textValue(L"PlainEQ"));
    k.write(L"DisplayVersion", textValue(L"" PLAINEQ_VERSION));
    k.write(L"Publisher", textValue(L"PlainEQ"));
    k.write(L"DisplayIcon", textValue(exe));
    k.write(L"InstallLocation", textValue(programFolder()));
    k.write(L"UninstallString", textValue(L"\"" + exe + L"\" --uninstall"));
    k.write(L"EstimatedSize", numberValue(1500));
    k.write(L"NoModify", numberValue(1));
    k.write(L"NoRepair", numberValue(1));
}

bool validGuid(const std::wstring& s) {
    GUID g;
    return s.size() == 38 && SUCCEEDED(CLSIDFromString(s.c_str(), &g));
}

}  // namespace

std::wstring programFolder() { return knownFolder(FOLDERID_ProgramFiles) + L"\\PlainEQ"; }
std::wstring standardPluginFolder(const Roots& roots) { return roots.plugins.empty() ? knownFolder(FOLDERID_ProgramFilesCommon) + L"\\VST3" : roots.plugins; }
std::wstring pluginFolder(const Roots& roots) {
    Key state;
    const auto chosen = state.open(roots.hive, roots.state, KEY_READ) ? items(state.read(L"PluginFolder")) : std::vector<std::wstring>{};
    return chosen.empty() || chosen[0].empty() ? standardPluginFolder(roots) : chosen[0];
}
bool pluginInstalled(const Roots& roots) { return GetFileAttributesW(pluginIn(pluginFolder(roots)).c_str()) != INVALID_FILE_ATTRIBUTES; }
bool programInstalled() { return GetFileAttributesW(programPath().c_str()) != INVALID_FILE_ATTRIBUTES; }
bool needsUpdate() { return programInstalled() && !same(ownPath(), programPath()); }

// Windows only loads effects without a Microsoft signature when this is set.
bool allowUnsignedEffects(const Roots& roots) {
    Key audio, state;
    if (!audio.create(roots.hive, roots.protection) || !state.create(roots.hive, roots.state)) return false;
    const Maybe now = audio.read(kProtectionValue);
    if (number(now) == 1) return true;  // already set, by us or by another program
    state.write(L"ProtectionBefore", now ? *now : numberValue(0));
    state.write(L"ProtectionChanged", numberValue(now ? 2 : 1));
    return audio.write(kProtectionValue, numberValue(1));
}
// Undone as soon as no output needs it, unless another program does.
void restoreProtection(const Roots& roots, bool always) {
    Key audio, state, other;
    if ((!always && !attachedDevices(roots).empty()) || !state.open(roots.hive, roots.state, KEY_READ | KEY_SET_VALUE)) return;
    const DWORD how = number(state.read(L"ProtectionChanged"));
    if (!how || other.open(roots.hive, roots.equalizerApo, KEY_READ)) return;
    if (!audio.open(roots.hive, roots.protection, KEY_READ | KEY_SET_VALUE)) return;
    if (!audio.write(kProtectionValue, how == 2 ? state.read(L"ProtectionBefore") : Maybe{})) return;
    state.write(L"ProtectionBefore", {});
    state.write(L"ProtectionChanged", {});
}

std::wstring placePlugin(const Roots& roots, const std::wstring& folder, const void* data, DWORD size) {
    const std::wstring before = pluginIn(pluginFolder(roots)), now = pluginIn(folder);
    const bool standard = folder.empty() || same(folder, standardPluginFolder(roots));
    if (!folder.empty()) {
        CreateDirectoryW(folder.c_str(), nullptr);
        if (PathIsRelativeW(folder.c_str()) || !data || !writeFile(now, data, size)) return L"The VST3 plugin could not be written to " + folder + L".";
    }
    Key state;
    if (standard ? state.open(roots.hive, roots.state, KEY_READ | KEY_SET_VALUE) : state.create(roots.hive, roots.state)) state.write(L"PluginFolder", standard ? Maybe{} : textValue(folder));
    if (folder.empty() || !sameFile(before, now)) setAside(before);  // or a DAW would find two
    return {};
}

void removeEffect() {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kClassKey.c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kApoKey.c_str());
    setAside(effectPath());
}

int applyElevated(const std::vector<std::wstring>& wanted, const std::wstring& pluginFolder) {
    if (std::wstring e = prepareDataFolder(); !e.empty()) return 2;
    report(L"");
    const Roots roots;
    std::wstring messages;
    auto fail = [&](const std::wstring& text) {
        report(text);
        return 1;
    };
    if (!CreateDirectoryW(programFolder().c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return fail(L"Cannot create " + programFolder());
    if (!same(ownPath(), programPath())) {
        setAside(programPath());
        if (!CopyFileW(ownPath().c_str(), programPath().c_str(), FALSE)) return fail(L"Cannot copy the program to " + programFolder());
    }

    const bool effect = !wanted.empty() || !attachedDevices(roots).empty();
    AudioService audio;
    if (effect && !audio.stop()) messages += L"Windows Audio did not stop in time; a restart of the computer may be needed.\n";
    if (!wanted.empty() && (!extract(IDR_EFFECT, effectPath()) || !registerEffect())) return fail(L"Cannot install the audio effect.");
    if (!wanted.empty() && !allowUnsignedEffects(roots)) return fail(L"Cannot allow the audio effect to load.");

    for (const std::wstring& guid : attachedDevices(roots))
        if (std::none_of(wanted.begin(), wanted.end(), [&](auto& w) { return same(w, guid); })) {
            if (std::wstring e = detach(roots, guid); !e.empty()) messages += deviceName(guid) + L": " + e + L"\n";
        }
    std::vector<std::wstring> open;
    for (const std::wstring& guid : wanted) {
        if (!validGuid(guid)) continue;
        live::SettingsWriter w;
        std::wstring e = w.open(guid, true) ? attach(roots, guid, Slot::Endpoint) : L"Cannot create the settings file";
        if (e.empty()) open.push_back(guid);
        else messages += deviceName(guid) + L": " + e + L"\n";
    }
    if (attachedDevices(roots).empty()) {
        restoreProtection(roots);
        removeEffect();
    }
    audio.start();

    // Trust nothing: play silence through each output and see whether the effect is really there.
    for (const Slot next : {Slot::Mode, Slot::Endpoint}) {
        std::vector<std::wstring> missing;
        for (const std::wstring& guid : open)
            if (testDevice(guid) == Test::NotLoaded) missing.push_back(guid);
        if (missing.empty()) break;
        audio.stop();
        for (const std::wstring& guid : missing) {
            if (next == Slot::Mode) {
                attach(roots, guid, Slot::Mode);
            } else {
                detach(roots, guid);
                messages += deviceName(guid) + L": Windows does not load the equalizer on this output, so it was put back as it was.\n";
            }
        }
        open = missing;
        restoreProtection(roots);
        audio.start();
    }

    const Resource plugin(IDR_PLUGIN);
    if (std::wstring e = placePlugin(roots, pluginFolder, plugin.data, plugin.size); !e.empty()) messages += e + L"\n";
    if (!createShortcut()) messages += L"The Start menu entry could not be created.\n";
    registerProgram();
    report(messages);
    return messages.empty() ? 0 : 1;
}

int removeElevated() {
    const Roots roots;
    std::wstring problems;
    {
        AudioService audio;
        if (GetFileAttributesW(effectPath().c_str()) != INVALID_FILE_ATTRIBUTES || !attachedDevices(roots).empty()) audio.stop();
        for (const std::wstring& guid : attachedDevices(roots))
            if (std::wstring e = detach(roots, guid); !e.empty()) problems += deviceName(guid) + L": " + e + L"\n";
        restoreProtection(roots, true);
        removeEffect();
    }
    placePlugin(roots, L"", nullptr, 0);
    DeleteFileW(shortcutPath().c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kUninstallKey);
    if (problems.empty()) RegDeleteTreeW(HKEY_LOCAL_MACHINE, live::kProductKey);
    const std::wstring data = live::sharedFolder();
    WIN32_FIND_DATAW fd;
    for (const wchar_t* pattern : {L"\\*.eq", L"\\*.status", L"\\setup-result.txt"}) {
        HANDLE h = FindFirstFileW((data + pattern).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do DeleteFileW((data + L"\\" + fd.cFileName).c_str());
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(data.c_str());

    MessageBoxW(nullptr, problems.empty() ? L"PlainEQ has been removed and your sound settings are back as they were.\n\nYour presets were kept in %APPDATA%\\PlainEQ."
                                          : (L"PlainEQ has been removed, but some outputs could not be restored:\n\n" + problems).c_str(),
                L"PlainEQ", MB_OK | MB_SETFOREGROUND | (problems.empty() ? MB_ICONINFORMATION : MB_ICONWARNING));

    // The program file is in use until this process ends.
    std::wstring command = L"cmd.exe /d /c ping -n 3 127.0.0.1 >nul & del /q \"" + programPath() + L"\" & rmdir \"" + programFolder() + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    if (CreateProcessW((std::wstring(system) + L"\\cmd.exe").c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, system, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return problems.empty() ? 0 : 1;
}

std::wstring quoted(const std::wstring& path) { return L"\"" + path + (path.ends_with(L'\\') ? L"\\\"" : L"\""); }

std::wstring lastResult() {
    HANDLE f = CreateFileW(resultPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    wchar_t b[4096];
    DWORD n = 0;
    ReadFile(f, b, sizeof b, &n, nullptr);
    CloseHandle(f);
    return std::wstring(b, n / 2);
}

}  // namespace setup
