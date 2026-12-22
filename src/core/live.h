// Settings and status shared between the window and the effect inside the Windows audio engine.
//
// Each output device has two small files in %ProgramData%\PlainEQ:
//   {device}.eq      written by the window, read by the effect (also the permanent storage, so
//                    the equalizer keeps working when the window is closed and after a restart)
//   {device}.status  written by the effect, read by the window
// Both are memory-mapped, so a change is picked up on the next audio block without any
// file or system call on the audio thread.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <string>

#include "eq.h"
#include "spectrum.h"

namespace live {

constexpr uint32_t kMagic = 0x51454C50;  // "PLEQ"
constexpr uint32_t kVersion = 1;
constexpr wchar_t kProductKey[] = L"SOFTWARE\\PlainEQ";

struct SettingsPage {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> sequence;  // odd while being written
    uint32_t reserved;
    eq::Settings settings;
    wchar_t preset[64];              // name shown in the window, not used by the effect
    std::atomic<uint64_t> watchTick; // refreshed while a window is showing the level meter
    static constexpr DWORD kKind = FILE_ATTRIBUTE_NORMAL;
};

struct StatusPage {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> starts;      // how often the audio engine started the effect
    std::atomic<uint32_t> running;     // currently part of an audio stream
    uint32_t sampleRate;
    uint32_t channels;
    std::atomic<uint64_t> processTick; // last processed block, only updated while watched
    std::atomic<float> peak;           // highest output sample since the window last asked
    std::atomic<uint32_t> bitExact;    // the last block was an untouched copy
    eq::SoundTap sound;                // the output itself, for the spectrum, only updated while watched
    static constexpr DWORD kKind = FILE_ATTRIBUTE_TEMPORARY;  // worth nothing later, so Windows need not write it to disk
};

static_assert(sizeof(SettingsPage) <= 4096 && offsetof(StatusPage, sound) < 1024);
static_assert(std::atomic<uint32_t>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free);

inline std::wstring sharedFolder() {
    wchar_t buffer[MAX_PATH];
    const DWORD n = ExpandEnvironmentStringsW(L"%ProgramData%\\PlainEQ", buffer, MAX_PATH);
    return n > 0 && n <= MAX_PATH ? buffer : L"C:\\ProgramData\\PlainEQ";
}
// Used instead of the shared folder while PlainEQ works without being installed (app/route.h).
inline std::wstring& privateFolder() {
    static std::wstring folder;
    return folder;
}
inline std::wstring dataFolder() {
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"PLAINEQ_DATA", buffer, MAX_PATH);  // tests and sandbox mode
    if (n > 0 && n < MAX_PATH) return buffer;
    return privateFolder().empty() ? sharedFolder() : privateFolder();
}

inline std::wstring settingsPath(const std::wstring& deviceGuid) { return dataFolder() + L"\\" + deviceGuid + L".eq"; }
inline std::wstring statusPath(const std::wstring& deviceGuid) { return dataFolder() + L"\\" + deviceGuid + L".status"; }

// One small mapped file.
template <class Page>
class Mapping {
public:
    static constexpr DWORD kBytes = (sizeof(Page) + 4095) / 4096 * 4096;
    Mapping() = default;
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    ~Mapping() { close(); }

    bool open(const std::wstring& path, bool writable, bool create) {
        close();
        const DWORD access = GENERIC_READ | (writable ? GENERIC_WRITE : 0);
        if (writable && Page::kKind != FILE_ATTRIBUTE_NORMAL) SetFileAttributesW(path.c_str(), Page::kKind);
        HANDLE file = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  create ? OPEN_ALWAYS : OPEN_EXISTING, Page::kKind, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        GetFileSizeEx(file, &size);
        if (size.QuadPart >= kBytes || writable) {
            HANDLE map = CreateFileMappingW(file, nullptr, writable ? PAGE_READWRITE : PAGE_READONLY, 0, kBytes, nullptr);
            if (map) {
                page_ = static_cast<Page*>(MapViewOfFile(map, writable ? FILE_MAP_READ | FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, kBytes));
                CloseHandle(map);
            }
        }
        CloseHandle(file);
        return page_ != nullptr;
    }
    void close() {
        if (page_) UnmapViewOfFile(page_);
        page_ = nullptr;
    }
    void keepInMemory() {
        if (!page_) return;
        VirtualLock(page_, 4096);
        if constexpr (kBytes > 4096) VirtualLock(page_, kBytes);  // may be more than the process is allowed; then only the first page stays
    }
    Page* get() const { return page_; }
    explicit operator bool() const { return page_ != nullptr; }

private:
    Page* page_ = nullptr;
};

// Window side.
class SettingsWriter {
public:
    bool open(const std::wstring& deviceGuid, bool create) {
        if (!map_.open(settingsPath(deviceGuid), true, create)) return false;
        SettingsPage* p = map_.get();
        if (p->magic != kMagic || p->version != kVersion) {
            if (!create) { map_.close(); return false; }
            p->settings = eq::Settings{};
            wcscpy_s(p->preset, L"Flat");
            p->sequence.store(0);
            p->version = kVersion;
            p->magic = kMagic;
        } else if (p->sequence.load() & 1) {
            p->sequence.fetch_add(1);  // a writer died half way; sanitize() on read covers the content
        }
        return true;
    }
    void close() { map_.close(); }
    explicit operator bool() const { return static_cast<bool>(map_); }

    eq::Settings load() const {
        eq::Settings s = map_.get()->settings;
        eq::sanitize(s);
        return s;
    }
    void store(eq::Settings s) {
        eq::sanitize(s);
        SettingsPage* p = map_.get();
        p->sequence.fetch_add(1, std::memory_order_acq_rel);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        p->settings = s;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        p->sequence.fetch_add(1, std::memory_order_release);
    }
    std::wstring preset() const {
        const wchar_t* t = map_.get()->preset;
        return std::wstring(t, wcsnlen(t, 64));
    }
    void setPreset(const std::wstring& name) { wcsncpy_s(map_.get()->preset, name.c_str(), _TRUNCATE); }
    uint32_t sequence() const { return map_.get()->sequence.load(); }
    void watch() { map_.get()->watchTick.store(GetTickCount64(), std::memory_order_relaxed); }

private:
    Mapping<SettingsPage> map_;
};

// Audio engine side. read() is safe on the audio thread.
class SettingsReader {
public:
    bool open(const std::wstring& deviceGuid) {
        seen_ = ~0u;
        if (!map_.open(settingsPath(deviceGuid), false, false)) return false;
        if (map_.get()->magic != kMagic || map_.get()->version != kVersion) {
            map_.close();
            return false;
        }
        map_.keepInMemory();
        return true;
    }
    void close() { map_.close(); }

    // True when settings changed since the last successful call.
    bool read(eq::Settings& out) {
        const SettingsPage* p = map_.get();
        if (!p) return false;
        const uint32_t before = p->sequence.load(std::memory_order_acquire);
        if (before == seen_ || (before & 1)) return false;
        eq::Settings copy = p->settings;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (p->sequence.load(std::memory_order_acquire) != before) return false;  // retry on the next block
        eq::sanitize(copy);
        out = copy;
        seen_ = before;
        return true;
    }
    bool watched(uint64_t now) const {
        const SettingsPage* p = map_.get();
        return p && now - p->watchTick.load(std::memory_order_relaxed) < 2000;
    }

private:
    Mapping<SettingsPage> map_;
    uint32_t seen_ = ~0u;
};

}  // namespace live
