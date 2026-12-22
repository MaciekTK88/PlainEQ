// PlainEQ desktop program: the equalizer window, the notification area icon and setup.
// There are two ways to work. Installed, all sound processing happens inside the Windows audio engine
// (src/apo); this program only edits the settings and does not have to be running. Without being
// installed, the sound takes a detour through this program (route.h), which then has to keep running.
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <optional>
#include <utility>

#include "../core/live.h"
#include "../core/preset.h"
#include "../ui/view.h"
#include "devices.h"
#include "resource.h"
#include "route.h"
#include "setup.h"
#include "setup_view.h"

namespace {

constexpr wchar_t kWindowClass[] = L"PlainEQ.Window";
constexpr wchar_t kUserKey[] = L"Software\\PlainEQ";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr UINT kTrayMessage = WM_APP + 1, kDevicesMessage = WM_APP + 2, kSetupDone = WM_APP + 3, kQuitMessage = WM_APP + 4, kVolumeMessage = WM_APP + 5;

DWORD userNumber(const wchar_t* name) {
    DWORD v = 0, size = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, kUserKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v;
}
void setUserNumber(const wchar_t* name, DWORD v) { RegSetKeyValueW(HKEY_CURRENT_USER, kUserKey, name, REG_DWORD, &v, sizeof v); }

std::wstring userText(const wchar_t* name) {
    wchar_t b[200];
    DWORD size = sizeof b;
    return RegGetValueW(HKEY_CURRENT_USER, kUserKey, name, RRF_RT_REG_SZ, nullptr, b, &size) ? L"" : b;
}
void setUserText(const wchar_t* name, const std::wstring& v) { RegSetKeyValueW(HKEY_CURRENT_USER, kUserKey, name, REG_SZ, v.c_str(), static_cast<DWORD>((v.size() + 1) * 2)); }

std::wstring exePath() {
    wchar_t b[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, b, MAX_PATH * 2);
    return b;
}
bool startsWithWindows() { return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"PlainEQ", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS; }
void startWithWindows(bool on) {
    if (!on) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"PlainEQ");
        return;
    }
    const std::wstring command = L"\"" + (setup::programInstalled() ? setup::programFolder() + L"\\PlainEQ.exe" : exePath()) + L"\" --tray";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"PlainEQ", REG_SZ, command.c_str(), static_cast<DWORD>((command.size() + 1) * 2));
}
std::wstring privateFolder() {
    wchar_t b[MAX_PATH];
    const DWORD n = ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\PlainEQ", b, MAX_PATH);
    return n > 0 && n <= MAX_PATH ? b : L"";
}

bool isGuid(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

class App final : public ViewHost {
public:
    App(bool sandbox) : sandbox_(sandbox) {}

    int run(bool startInTray) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);
        const UINT dpi = GetDpiForSystem();
        RECT r{0, 0, MulDiv(EqView::kWidth, dpi, 96), MulDiv(EqView::kHeight, dpi, 96)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        RECT work;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int w = std::min(r.right - r.left, work.right - work.left), h = std::min(r.bottom - r.top, work.bottom - work.top);
        CreateWindowExW(0, kWindowClass, L"PlainEQ", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, w, h, nullptr, nullptr,
                        wc.hInstance, this);
        if (!hwnd_) return 1;
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        ChangeWindowMessageFilterEx(hwnd_, kQuitMessage, MSGFLT_ALLOW, nullptr);
        applyTheme();
        if (!sandbox_) route::repair();  // in case the last run was cut short
        useRoute(!sandbox_ && userNumber(L"Mode") == kRouteMode && setup::attachedDevices({}).empty());
        if (route_ && startsWithWindows()) startWithWindows(true);  // the file may have been moved
        watcher_ = std::make_unique<DeviceWatcher>([h = hwnd_] { PostMessageW(h, kDevicesMessage, 0, 0); });
        refreshDevices(true);
        if (tray()) updateTray(NIM_ADD);
        if (!startInTray || !tray()) show();
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return static_cast<int>(m.wParam);
    }

    // ViewHost
    eq::Settings load() override { return writer_ ? writer_.load() : eq::Settings{}; }
    void store(const eq::Settings& s) override {
        if (writer_) writer_.store(s);
        if (tray()) updateTray(NIM_MODIFY);
    }
    uint32_t revision() override { return writer_ ? writer_.sequence() : 0; }
    double sampleRate() override {
        const live::StatusPage* p = status_.get();
        if (p && p->running.load() && p->sampleRate >= 8000 && p->sampleRate <= 768000) return p->sampleRate;
        const Device* d = current();
        return d ? d->sampleRate : 48000;
    }
    Level level() override {
        Level l;
        if (!writer_) return l;
        writer_.watch();
        live::StatusPage* p = status_.get();
        if (!p) {
            if (++statusRetry_ % 30 == 0) status_.open(live::statusPath(guid_), true, false);
            return l;
        }
        l.playing = GetTickCount64() - p->processTick.load() < 400;
        l.peak = p->peak.exchange(0.0f);
        return l;
    }
    const eq::SoundTap* sound() override { return status_ ? &status_.get()->sound : nullptr; }
    bool keepsChoices() override { return !sandbox_; }
    std::wstring presetName() override { return writer_ ? writer_.preset() : preset::kFlat; }
    void setPresetName(const std::wstring& n) override {
        if (writer_) writer_.setPreset(n);
        if (tray()) updateTray(NIM_MODIFY);
    }
    double addedDelay() override { return route_ && path_.connected() ? path_.delayMs() : 0; }
    std::wstring flatText() override {
        for (const Device& d : devices_) if (route_ && d.driverLoopback && isGuid(d.guid, spare_)) return L"Flat, but the detour's driver alters the sound";
        if (!route_ || !path_.connected() || (path_.sameRate() && path_.correction() == 0)) return ViewHost::flatText();
        if (!path_.sameRate()) return L"Flat, but Windows converts the sample rate";
        return L"Flat: clocks matched, change below \u2212120 dB";
    }
    double volumeLimit() override {
        if (!detour_.active()) return -1;
        if (const ULONGLONG now = GetTickCount64(); now - limitRead_ > 1000) limit_ = detour_.loudest(), limitRead_ = now;
        return limit_;
    }
    void setVolumeLimit(double percent) override {
        detour_.setLoudest(percent);
        limitRead_ = 0;
    }
    bool hasDevices() override { return true; }
    std::wstring deviceName() override {
        const Device* d = current();
        return d ? d->name : L"Output not connected";
    }
    void deviceMenu(POINT at) override {
        HMENU menu = CreatePopupMenu();
        std::vector<std::wstring> guids;
        for (const Device& d : devices_) {
            if (route_ ? isGuid(d.guid, spare_) || d.cable || !d.plugged : !attached(d.guid)) continue;
            guids.push_back(d.guid);
            AppendMenuW(menu, MF_STRING | (isGuid(d.guid, guid_) ? MF_CHECKED : 0), guids.size(), (d.name + (d.isDefault || isGuid(d.guid, detour_.listen()) ? L"\tin use" : d.plugged ? L"" : L"\tunplugged")).c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 900, L"Setup\u2026");
        const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, at.x, at.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        if (r == 900) openSetup();
        else if (r > 0 && route_) engage(guids[r - 1]), select(guids[r - 1]);
        else if (r > 0) select(guids[r - 1]);
    }
    void moreMenu(POINT at) override {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, L"Setup\u2026");
        const bool automatic = route_ ? startsWithWindows() : tray();
        AppendMenuW(menu, MF_STRING | (automatic ? MF_CHECKED : 0), 2, route_ ? L"Start with Windows" : L"Icon in the notification area, start with Windows");
        if (route_) AppendMenuW(menu, MF_STRING | (userNumber(L"Jumps") ? MF_CHECKED : 0), 5, L"Never stretch the sound, make a rare short jump instead");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"Uninstall\u2026");
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 4, L"PlainEQ " PLAINEQ_VERSION);
        const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN, at.x, at.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        if (r == 1) openSetup();
        else if (r == 2 && route_) startWithWindows(!automatic);
        else if (r == 2) setTray(!tray());
        else if (r == 3) uninstall(hwnd_);
        else if (r == 5) {
            setUserNumber(L"Jumps", !userNumber(L"Jumps"));
            path_.jumps(userNumber(L"Jumps") != 0);
        }
    }
    std::wstring notice() override {
        if (sandbox_) return {};
        if (route_) {
            if (!problem_.empty()) return problem_;
            if (playing_.empty()) return L"The output you listen on is not connected.";
            if (path_.connected()) connectedAt_ = GetTickCount64();
            if (GetTickCount64() - connectedAt_ > 3000) return L"The outputs cannot be opened. Another program may be using one of them exclusively.";
            return {};
        }
        if (lost_) return L"Windows removed PlainEQ from this output. This happens after driver updates or when audio enhancements are turned off.";
        const Device* d = current();
        const Device* used = devices_.empty() || !devices_[0].isDefault ? nullptr : &devices_[0];
        if (used && d != used && !attached(used->guid)) return L"Sound is playing through " + used->name + L", where PlainEQ is not set up.";
        return {};
    }
    std::wstring noticeButton() override { return lost_ ? L"Repair" : route_ ? L"Setup" : L"Choose outputs"; }
    void noticeClicked() override { openSetup(); }

    static void uninstall(HWND owner) {
        const bool installed = setup::programInstalled();
        const bool restarts = !setup::attachedDevices({}).empty();
        if (MessageBoxW(owner, restarts ? L"Remove PlainEQ and restore the original sound settings?\n\nWindows Audio restarts, so sound stops for a few seconds." : L"Remove PlainEQ and restore the original sound settings?", L"PlainEQ",
                        MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
        if (installed) {
            const std::wstring exe = exePath();
            SHELLEXECUTEINFOW x{sizeof x};
            x.fMask = SEE_MASK_NOASYNC;
            x.hwnd = owner;
            x.lpVerb = L"runas";
            x.lpFile = exe.c_str();
            x.lpParameters = L"--remove";
            x.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&x)) return;
        }
        // A running window puts the outputs back when it closes, so that comes first.
        DWORD_PTR ignored;
        if (HWND w = FindWindowW(kWindowClass, nullptr)) SendMessageTimeoutW(w, kQuitMessage, 0, 0, SMTO_NORMAL, 10000, &ignored);
        route::repair();
        startWithWindows(false);
        RegDeleteTreeW(HKEY_CURRENT_USER, kUserKey);
        const std::wstring data = privateFolder();
        WIN32_FIND_DATAW fd;
        for (const wchar_t* pattern : {L"\\*.eq", L"\\*.status"}) {
            HANDLE h = data.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW((data + pattern).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do DeleteFileW((data + L"\\" + fd.cFileName).c_str());
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (!data.empty()) RemoveDirectoryW(data.c_str());
        if (!installed) MessageBoxW(nullptr, L"PlainEQ has been removed and your sound settings are back as they were. You can delete PlainEQ.exe now.\n\nYour presets were kept in %APPDATA%\\PlainEQ.", L"PlainEQ", MB_OK | MB_ICONINFORMATION);
        PostQuitMessage(0);
    }

private:
    static LRESULT CALLBACK windowProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* self = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->hwnd_ = h;
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        return self ? self->handle(m, w, l) : DefWindowProcW(h, m, w, l);
    }

    LRESULT handle(UINT m, WPARAM w, LPARAM l) {
        switch (m) {
        case WM_SIZE:
            if (HWND c = child()) SetWindowPos(c, nullptr, 0, 0, LOWORD(l), HIWORD(l), SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        case WM_SETFOCUS:
            if (HWND c = child()) SetFocus(c);
            return 0;
        case WM_GETMINMAXINFO: {
            const UINT dpi = GetDpiForWindow(hwnd_);
            RECT r{0, 0, MulDiv(EqView::kMinWidth, dpi, 96), MulDiv(EqView::kMinHeight, dpi, 96)};
            AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
            reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT& r = *reinterpret_cast<const RECT*>(l);
            if (view_) view_->setScale(LOWORD(w) / 96.0f);
            if (setup_) setup_->setScale(LOWORD(w) / 96.0f);
            SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (l && !wcscmp(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet")) {
                applyTheme();
                if (view_) view_->reload();
            }
            break;
        case WM_CLOSE:
            if (setup_ && setup_->busy()) return 0;
            if (setup_ && configured()) closeSetup();
            if (tray() && !setup_) {
                ShowWindow(hwnd_, SW_HIDE);
                if (route_ && !userNumber(L"Hinted")) {
                    setUserNumber(L"Hinted", 1);
                    updateTray(NIM_MODIFY, L"PlainEQ keeps running here, because the sound passes through it. To stop, right-click this icon.");
                }
            } else {
                DestroyWindow(hwnd_);
            }
            return 0;
        case WM_ENDSESSION:
            if (w) release();
            return 0;
        case kVolumeMessage:
            detour_.keysPressed(w != 0, l != 0);
            path_.gain(detour_.gain());
            return 0;
        case kQuitMessage: DestroyWindow(hwnd_); return 0;
        case WM_DESTROY:
            updateTray(NIM_DELETE);
            watcher_.reset();
            view_.reset();
            release();
            PostQuitMessage(0);
            return 0;
        case kDevicesMessage:  // several arrive at once
            SetTimer(hwnd_, 1, 250, nullptr);
            return 0;
        case WM_TIMER:
            KillTimer(hwnd_, 1);
            refreshDevices(false);
            return 0;
        case kSetupDone: closeSetup(); return 0;
        case kTrayMessage:
            if (LOWORD(l) == WM_LBUTTONUP) show();
            else if (LOWORD(l) == WM_RBUTTONUP) trayMenu();
            return 0;
        default:
            if (m == taskbarCreated_ && m && tray()) updateTray(NIM_ADD);
        }
        return DefWindowProcW(hwnd_, m, w, l);
    }

    HWND child() const { return setup_ ? setup_->hwnd() : view_ ? view_->hwnd() : nullptr; }
    float scale() const { return GetDpiForWindow(hwnd_) / 96.0f; }

    void show() {
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
    }

    void applyTheme() {
        const BOOL dark = gfx::systemUsesDark();
        DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    }

    const Device* current() const {
        for (const Device& d : devices_) if (isGuid(d.guid, guid_)) return &d;
        return nullptr;
    }
    bool attached(const std::wstring& guid) const {
        return std::any_of(attached_.begin(), attached_.end(), [&](auto& g) { return isGuid(g, guid); });
    }

    bool configured() const { return route_ || !attached_.empty(); }
    bool plugged(const std::wstring& guid) const {
        return std::any_of(devices_.begin(), devices_.end(), [&](auto& d) { return d.plugged && isGuid(d.guid, guid); });
    }

    void useRoute(bool on) {
        route_ = on;
        live::privateFolder() = on ? privateFolder() : L"";
        if (on) CreateDirectoryW(live::privateFolder().c_str(), nullptr);
        spare_ = userText(L"Spare"), preferred_ = userText(L"Listen");
        path_.jumps(userNumber(L"Jumps") != 0);
        problem_.clear();
    }
    // Ends the detour; everything is as it was before.
    void release() {
        path_.stop();
        detour_.end();
        playing_.clear();
    }

    // Keeps the detour going while outputs come, go, or are chosen by the user in Windows.
    void follow() {
        if (!route_ || suspended_) return;
        if (!plugged(spare_)) {
            release();
            problem_ = L"The output for the detour is not there any more, so the sound plays without the equalizer.";
            return;
        }
        // A virtual cable is never what somebody listens on; Windows likes to switch to it when it gets installed.
        auto usable = [&](const std::wstring& g) {
            return std::any_of(devices_.begin(), devices_.end(), [&](auto& d) { return d.plugged && !d.cable && isGuid(d.guid, g) && !isGuid(g, spare_); });
        };
        const std::wstring now = route::standardOutput();
        std::wstring to = usable(now) ? now : usable(preferred_) ? preferred_ : usable(detour_.listen()) ? detour_.listen() : L"";
        for (const Device& d : devices_) if (to.empty() && usable(d.guid) && !d.digital) to = d.guid;
        if (to.empty()) {  // nothing to listen on right now
            path_.stop();
            playing_.clear();
            return;
        }
        if (usable(now) && detour_.active()) {  // chosen by the user, or by a program that insists
            const ULONGLONG t = GetTickCount64();
            if (t - insistedAt_ > 15000) insisted_ = 0;
            insistedAt_ = t;
            if (++insisted_ > 6) {
                release();
                suspended_ = true;
                problem_ = L"Another program keeps changing the output in Windows, so PlainEQ stopped. Start it again from Setup.";
                return;
            }
        }
        if (usable(now) || preferred_.empty()) setUserText(L"Listen", preferred_ = to);
        engage(to);
    }
    void engage(const std::wstring& listen) {
        const auto spare = std::find_if(devices_.begin(), devices_.end(), [&](auto& d) { return isGuid(d.guid, spare_); });
        if (spare == devices_.end()) return;
        if (!isGuid(playing_, listen)) path_.stop(), playing_.clear();
        const bool ready = detour_.active() ? detour_.listenOn(listen) : detour_.begin(spare_, listen, !spare->digital && !spare->cable);
        if (!ready) {
            release();
            problem_ = L"Windows did not allow the output to be switched, so the sound plays without the equalizer.";
            return;
        }
        problem_ = !spare->driverLoopback ? L"" : spare->cable
            ? L"VB-CABLE's own loopback is on: the sound is delayed and not bit-exact. Setup shows what to change."
            : L"The driver of the unused output alters the sound a little. Choose another one in Setup if you can.";
        limitRead_ = 0;
        if (!std::exchange(guarded_, true)) route::startGuard();
        path_.gain(detour_.gain());
        if (playing_.empty()) {
            live::SettingsWriter w;  // so that there is something to read
            w.open(listen, true);
            playing_ = listen;
            connectedAt_ = GetTickCount64();
            path_.start(spare_, listen);
        }
    }

    void refreshDevices(bool pickDefault) {
        const std::wstring before = devices_.empty() ? L"" : devices_[0].guid;
        if (sandbox_) {
            devices_ = {{L"{00000000-0000-0000-0000-00000000da7a}", L"Headphones (USB Audio Interface)", true, true, 48000}};
            attached_ = {devices_[0].guid};
        } else {
            devices_ = listDevices();
            attached_ = setup::attachedDevices({});
            follow();
        }
        if (setup_) {
            setup_->devicesChanged();
            return;
        }
        if (!configured() || update_) {
            openSetup();
            return;
        }
        if (route_) {
            const std::wstring to = detour_.active() ? detour_.listen() : !preferred_.empty() ? preferred_ : before;
            if (!view_ || !isGuid(to, guid_)) select(to);
            return;
        }
        // Follow Windows when the default output changes to one with an equalizer.
        const bool defaultChanged = !devices_.empty() && devices_[0].guid != before;
        if ((pickDefault || defaultChanged) && !devices_.empty() && attached(devices_[0].guid)) guid_ = devices_[0].guid;
        if (!attached(guid_)) {
            guid_ = attached_[0];
            for (const Device& d : devices_) if (attached(d.guid)) { guid_ = d.guid; break; }
        }
        select(guid_);
    }

    void select(const std::wstring& guid) {
        guid_ = guid;
        CharLowerW(guid_.data());
        writer_.open(guid_, sandbox_ || route_);
        status_.open(live::statusPath(guid_), true, false);
        lost_ = !sandbox_ && !route_ && setup::attachment({}, guid_) == setup::Attachment::Lost;
        if (view_) view_->reload();
        else {
            seedPresets();
            RECT c;
            GetClientRect(hwnd_, &c);
            view_ = std::make_unique<EqView>(*this);
            view_->create(hwnd_, c, scale());
        }
        if (tray()) updateTray(NIM_MODIFY);
    }

    void openSetup() {
        if (setup_ || sandbox_) return;
        view_.reset();
        RECT c;
        GetClientRect(hwnd_, &c);
        SetupView::Choice now;
        const bool known = configured_ = configured();
        if (known) {
            const bool cable = std::any_of(devices_.begin(), devices_.end(), [&](auto& d) { return d.cable && isGuid(d.guid, spare_); });
            now = {route_, cable, detour_.active() ? detour_.listen() : preferred_, spare_, startsWithWindows()};
        }
        setup_ = std::make_unique<SetupView>(!known, std::exchange(update_, false), now, [this](const SetupView::Choice* c) {
            if (c) chosen_ = *c;
            PostMessageW(hwnd_, kSetupDone, 0, 0);
        });
        setup_->create(hwnd_, c, scale());
    }
    void closeSetup() {
        setup_.reset();
        attached_ = setup::attachedDevices({});
        const auto chosen = std::exchange(chosen_, std::nullopt);
        if (chosen) {
            // The equalizer stays as it is when the way of working changes.
            std::optional<std::pair<eq::Settings, std::wstring>> carry;
            if (chosen->route != route_ && configured_ && writer_) carry.emplace(load(), presetName());
            const std::wstring device = guid_;
            writer_.close();
            status_.close();
            guid_.clear();
            release();
            suspended_ = false;
            setUserNumber(L"Mode", chosen->route ? kRouteMode : 0);
            if (chosen->route) {
                setUserText(L"Spare", chosen->spare);
                setUserText(L"Listen", chosen->listen);
                startWithWindows(chosen->autostart);
            } else if (route_) {
                setTray(false);
            }
            useRoute(chosen->route && attached_.empty());
            devices_ = listDevices();
            if (route_) engage(chosen->listen);
            if (carry) {
                live::SettingsWriter w;
                if (w.open(device, route_)) w.store(carry->first), w.setPreset(carry->second);
            }
            updateTray(tray() ? NIM_ADD : NIM_DELETE);
        }
        if (!configured()) {
            if (chosen) MessageBoxW(hwnd_, L"No output is selected, so there is nothing to adjust in this window. The equalizer is available as a plugin in your DAW.", L"PlainEQ", MB_OK | MB_ICONINFORMATION);
            DestroyWindow(hwnd_);
            return;
        }
        refreshDevices(true);
        if (HWND c = child()) SetFocus(c);
    }

    void seedPresets() {
        const std::wstring name = L"Sennheiser HD490 Pro (Mixing Pads)";
        if (!sandbox_ && userNumber(L"Seeded")) return;
        if (!preset::exists(name))
            if (HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PRESET), RT_RCDATA)) {
                std::ofstream f(preset::folder() + L"\\" + name + L".txt", std::ios::binary);
                f.write(static_cast<const char*>(LockResource(LoadResource(nullptr, r))), SizeofResource(nullptr, r));
            }
        if (!sandbox_) setUserNumber(L"Seeded", 1);
    }

    // Notification area
    bool tray() const { return !sandbox_ && (route_ || tray_); }
    void setTray(bool on) {
        tray_ = on;
        setUserNumber(L"Tray", on);
        startWithWindows(on);
        updateTray(on ? NIM_ADD : NIM_DELETE);
    }
    void updateTray(DWORD action, const wchar_t* hint = nullptr) {
        NOTIFYICONDATAW n{sizeof n};
        n.hWnd = hwnd_;
        n.uID = 1;
        n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        n.uCallbackMessage = kTrayMessage;
        n.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        const std::wstring tip = writer_ ? L"PlainEQ: " + (load().power ? presetName() : std::wstring(L"off")) : L"PlainEQ";
        wcsncpy_s(n.szTip, tip.c_str(), _TRUNCATE);
        if (hint) {
            n.uFlags |= NIF_INFO;
            n.dwInfoFlags = NIIF_NOSOUND;
            wcscpy_s(n.szInfoTitle, L"PlainEQ");
            wcsncpy_s(n.szInfo, hint, _TRUNCATE);
        }
        Shell_NotifyIconW(action, &n);
    }
    void trayMenu() {
        const eq::Settings s = load();
        const auto names = preset::list();
        const std::wstring now = presetName();
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING | (s.power ? MF_CHECKED : 0) | (writer_ ? 0 : MF_GRAYED), 1, L"Equalizer on");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (now == preset::kFlat ? MF_CHECKED : 0) | (writer_ ? 0 : MF_GRAYED), 2, preset::kFlat);
        for (size_t i = 0; i < names.size() && writer_; ++i) AppendMenuW(menu, MF_STRING | (names[i] == now ? MF_CHECKED : 0), 1000 + i, names[i].c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"Open PlainEQ");
        AppendMenuW(menu, MF_STRING, 4, route_ ? L"Exit (sound without the equalizer)" : L"Close (the equalizer keeps working)");
        SetMenuDefaultItem(menu, 3, FALSE);
        POINT p;
        GetCursorPos(&p);
        SetForegroundWindow(hwnd_);
        const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        if (r == 1) {
            eq::Settings n = s;
            n.power = !n.power;
            store(n);
        } else if (r == 2 || r >= 1000) {
            if (view_) view_->applyPreset(r == 2 ? preset::kFlat : names[r - 1000]);
        } else if (r == 3) {
            show();
        } else if (r == 4) {
            DestroyWindow(hwnd_);
        }
    }

    bool sandbox_ = false, tray_ = userNumber(L"Tray") != 0, lost_ = false;
    bool update_ = !sandbox_ && setup::needsUpdate();  // a different copy than the installed one was started
    HWND hwnd_ = nullptr;
    UINT taskbarCreated_ = 0;
    // Working without being installed
    static constexpr DWORD kRouteMode = 1;
    bool route_ = false, guarded_ = false, suspended_ = false, configured_ = false;
    std::wstring spare_, preferred_, playing_, problem_;  // playing_: where the sound path leads to
    route::Detour detour_{[this](bool muted, bool moved) { PostMessageW(hwnd_, kVolumeMessage, muted, moved); }};
    route::Path path_;
    std::optional<SetupView::Choice> chosen_;
    double limit_ = -1;
    ULONGLONG limitRead_ = 0, connectedAt_ = 0, insistedAt_ = 0;
    int insisted_ = 0;
    std::vector<Device> devices_;
    std::vector<std::wstring> attached_;
    std::wstring guid_;
    live::SettingsWriter writer_;
    live::Mapping<live::StatusPage> status_;
    int statusRetry_ = 0;
    std::unique_ptr<DeviceWatcher> watcher_;
    std::unique_ptr<EqView> view_;
    std::unique_ptr<SetupView> setup_;
};

// Dark popup menus in dark mode; harmless where Windows does not offer it.
void allowDarkMenus() {
    if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (auto fn = reinterpret_cast<int(WINAPI*)(int)>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))) fn(1);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    PWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    auto option = [&](const wchar_t* name) {
        for (int i = 1; i < argc; ++i) if (!wcscmp(argv[i], name)) return i;
        return 0;
    };
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    if (const int i = option(L"--guard")) return route::guard(i + 1 < argc ? static_cast<DWORD>(_wtoi(argv[i + 1])) : 0);
    if (option(L"--repair")) return route::repair(), 0;
    if (option(L"--apply") || option(L"--remove")) SetEnvironmentVariableW(L"PLAINEQ_DATA", nullptr);  // not to be trusted with administrator rights
    if (const int i = option(L"--apply")) {
        const int plugin = option(L"--vst3");
        return setup::applyElevated(i + 1 < argc ? setup::split(argv[i + 1], L',') : std::vector<std::wstring>{}, plugin && plugin + 1 < argc ? argv[plugin + 1] : L"");
    }
    if (option(L"--remove")) return setup::removeElevated();
    if (option(L"--uninstall")) return App::uninstall(nullptr), 0;
    const int sandbox = option(L"--sandbox");  // try the window without touching the system
    if (sandbox && sandbox + 1 < argc) {
        CreateDirectoryW(argv[sandbox + 1], nullptr);
        SetEnvironmentVariableW(L"PLAINEQ_DATA", argv[sandbox + 1]);
    } else {
        CreateMutexW(nullptr, FALSE, L"Local\\PlainEQ.SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND w = FindWindowW(kWindowClass, nullptr)) PostMessageW(w, kTrayMessage, 0, WM_LBUTTONUP);
            return 0;
        }
    }
    allowDarkMenus();
    INITCOMMONCONTROLSEX cc{sizeof cc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&cc);
    int code;
    {
        App app(sandbox != 0);
        code = app.run(option(L"--tray") != 0);
    }
    CoUninitialize();
    return code;
}
