#include "setup_view.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>

#include "setup.h"

namespace {
enum { kPlugin = 1000, kApply, kCancel, kRoute, kEngine, kListen, kSpare, kAutostart, kCable, kGetCable, kCablePanel, kFolder };
}

SetupView::~SetupView() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (process_) CloseHandle(process_);
}

bool SetupView::create(HWND parent, RECT r, float scale) {
    static const ATOM atom = [] {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"PlainEQ.Setup";
        return RegisterClassExW(&wc);
    }();
    if (!atom) return false;
    scale_ = scale;
    pal_ = &gfx::palette(gfx::systemUsesDark());
    load(false);
    plugin_ = setup::pluginInstalled();
    folder_ = setup::pluginFolder();
    hwnd_ = CreateWindowExW(0, L"PlainEQ.Setup", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP, r.left, r.top, r.right - r.left, r.bottom - r.top, parent, nullptr, GetModuleHandleW(nullptr), this);
    if (hwnd_) SetFocus(hwnd_);
    return hwnd_ != nullptr;
}

LRESULT CALLBACK SetupView::windowProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* self = static_cast<SetupView*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<SetupView*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (m == WM_NCDESTROY && self) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
        self = nullptr;
    }
    return self ? self->handle(m, w, l) : DefWindowProcW(h, m, w, l);
}

LRESULT SetupView::handle(UINT m, WPARAM w, LPARAM l) {
    const gfx::Point p{GET_X_LPARAM(l) / scale_, GET_Y_LPARAM(l) / scale_};
    auto at = [&] {
        for (auto& [id, r] : areas_) if (gfx::contains(r, p)) return id;
        return -1;
    };
    switch (m) {
    case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(w)); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        paint();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS: InvalidateRect(hwnd_, nullptr, FALSE); return 0;
    case WM_TIMER: poll(); return 0;
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    case WM_MOUSEMOVE:
        if (const int id = at(); id != hover_) hover_ = id, InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd_);
        keyboard_ = false;
        focus_ = at();
        click(focus_);
        return 0;
    case WM_KEYDOWN:
        if (w == VK_TAB && !areas_.empty()) {
            const int n = static_cast<int>(areas_.size()), d = GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
            int i = d > 0 ? -1 : 0;
            for (int k = 0; k < n; ++k) if (areas_[k].first == focus_) i = k;
            focus_ = areas_[(i + d + n) % n].first;
            keyboard_ = true;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (w == VK_SPACE || w == VK_RETURN) return click(focus_ < 0 && w == VK_RETURN ? kApply : focus_), 0;
        if (w == VK_ESCAPE && !first_) return click(kCancel), 0;
        break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

void SetupView::load(bool keepChecks) {
    const auto attached = setup::attachedDevices({});
    std::vector<Row> rows;
    for (Device d : listDevices()) {
        if (!inUse_.empty()) d.isDefault = d.guid == inUse_;
        const bool on = std::any_of(attached.begin(), attached.end(), [&](auto& g) { return _wcsicmp(g.c_str(), d.guid.c_str()) == 0; });
        bool checked = on || (attached.empty() && d.isDefault);
        if (keepChecks) for (auto& r : rows_) if (r.device.guid == d.guid) checked = r.checked;
        rows.push_back({d, checked, on});
    }
    rows_ = std::move(rows);
    pickOutputs();
}

const Device* SetupView::find(const std::wstring& guid) const {
    for (auto& r : rows_) if (r.device.plugged && r.device.guid == guid) return &r.device;
    return nullptr;
}

const Device* SetupView::cable() const {
    const Device* best = nullptr;  // there may be several, and one with 16 channels
    for (auto& r : rows_) if (r.device.plugged && r.device.cable && r.device.channels <= 8 && (!best || (r.device.channels == 2 && best->channels != 2))) best = &r.device;
    return best;
}

// Sensible outputs where none, or one that is gone, was chosen: listen on the current one, and
// use a digital socket as the spare, because there is rarely anything connected to it.
void SetupView::pickOutputs() {
    auto best = [&](const std::wstring& not_, auto score) {
        std::wstring guid;
        int top = 0;
        for (auto& r : rows_) if (r.device.plugged && !r.device.cable && r.device.guid != not_ && score(r.device) > top) top = score(r.device), guid = r.device.guid;
        return guid;
    };
    if (!find(choice_.listen)) choice_.listen = best(find(choice_.spare) ? choice_.spare : L"", [](const Device& d) { return 1 + 2 * !d.digital + 4 * d.isDefault; });
    if (const Device* d = find(choice_.spare); !d || d->cable || choice_.spare == choice_.listen) choice_.spare = best(choice_.listen, [](const Device& d) { return 1 + 8 * !d.driverLoopback + 4 * d.digital + !d.isDefault; });
    if (choice_.spare.empty() && !choice_.cable) {
        if (cable()) choice_.cable = true;
        else choice_.route = false;
    }
}

void SetupView::devicesChanged() {
    if (busy()) return;
    load(true);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SetupView::checkbox(int id, gfx::Rect r, const std::wstring& title, const std::wstring& note, bool on) {
    if (!busy()) areas_.emplace_back(id, r);
    c_.fill(r, hover_ == id && !busy() ? pal_->control : pal_->surface, 6);
    const gfx::Rect b = gfx::box(r.left + 14, (r.top + r.bottom) / 2 - 9, 18, 18);
    if (on) {
        c_.fill(b, pal_->accent, 4);
        c_.line(b.left + 4.5f, b.top + 9.5f, b.left + 7.8f, b.top + 12.8f, pal_->onAccent, 1.8f, c_.round());
        c_.line(b.left + 7.8f, b.top + 12.8f, b.left + 13.5f, b.top + 5.8f, pal_->onAccent, 1.8f, c_.round());
    } else {
        c_.frame(b, pal_->lineStrong, 4, 1.5f);
    }
    const float nw = note.empty() ? 0 : c_.textWidth(note, 12) + 12;
    c_.text(title, {r.left + 46, r.top, r.right - 12 - nw, r.bottom}, pal_->text, 14);
    if (nw > 0) c_.text(note, {r.right - 12 - nw, r.top, r.right - 14, r.bottom}, pal_->text2, 12, gfx::Right);
    if (keyboard_ && focus_ == id) c_.frame(r, pal_->accent, 6, 1.5f);
}

float SetupView::button(int id, float right, float y, const std::wstring& text, bool primary) {
    const float w = c_.textWidth(text, 14, true) + 40;
    const gfx::Rect r = gfx::box(right - w, y, w, 36);
    areas_.emplace_back(id, r);
    c_.fill(r, primary ? (hover_ == id ? gfx::fade(pal_->accent, 0.88f) : pal_->accent) : (hover_ == id ? pal_->hover : pal_->control), 6);
    c_.text(text, r, primary ? pal_->onAccent : pal_->text, 14, gfx::Center, primary);
    if (keyboard_ && focus_ == id) c_.frame(gfx::inset(r, -3), pal_->accent, 8, 1.5f);
    return r.left - 10;
}

// One of the ways to work, as a card with a radio button; brief: only the title. Returns the height.
float SetupView::way(int id, float x, float y, float width, const std::wstring& title, const std::wstring& tag, const std::wstring& about, bool on, bool enabled, bool brief) {
    brief = brief && !on;
    const float h = brief ? 42 : 40 + c_.textHeight(about, 13, width - 62) + 12;
    const gfx::Rect r = gfx::box(x, y, width, h);
    if (!busy() && enabled) areas_.emplace_back(id, r);
    c_.fill(r, hover_ == id && !busy() ? pal_->control : pal_->surface, 6);
    if (on) c_.frame(r, pal_->accent, 6, 1.5f);
    const gfx::Point dot{x + 23, y + 21};
    c_.ring(dot, 8, on ? pal_->accent : pal_->lineStrong, 1.5f);
    if (on) c_.circle(dot, 4.5f, pal_->accent);
    c_.text(title, gfx::box(x + 46, y + 8, width - 160, 26), enabled ? pal_->text : pal_->text3, 15, gfx::Left, true);
    c_.text(tag, gfx::box(x + width - 134, y + 8, 120, 26), pal_->accent, 12, gfx::Right);
    if (!brief) c_.text(about, {x + 46, y + 36, x + width - 16, y + h}, pal_->text2, 13, gfx::Left, false, true);
    if (keyboard_ && focus_ == id) c_.frame(gfx::inset(r, -3), pal_->accent, 8, 1.5f);
    return h;
}

void SetupView::picker(int id, gfx::Rect r, const std::wstring& title, const std::wstring& note, const std::wstring& value) {
    c_.text(title, {r.left, r.top, r.left + 120, r.bottom}, pal_->text, 13);
    const gfx::Rect box{r.left + 124, r.top + 2, r.right - 176, r.bottom - 2};
    if (!busy()) areas_.emplace_back(id, box);
    c_.fill(box, hover_ == id && !busy() ? pal_->hover : pal_->control, 6);
    c_.text(value, {box.left + 12, box.top, box.right - 28, box.bottom}, pal_->text, 13);
    c_.chevron({box.right - 16, (box.top + box.bottom) / 2}, pal_->text2);
    c_.text(note, {box.right + 12, r.top, r.right, r.bottom}, pal_->text2, 12);
    if (keyboard_ && focus_ == id) c_.frame(gfx::inset(box, -2), pal_->accent, 8, 1.5f);
}

void SetupView::paint(HDC dc) {
    if (!c_.begin(hwnd_, scale_, dc)) return;
    areas_.clear();
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float w = rc.right / scale_, h = rc.bottom / scale_;
    c_.clear(pal_->back);
    const float width = std::min(700.0f, w - 64), x = (w - width) / 2, inner = x + 46;
    const bool brief = h < 730, tight = h < 640;
    const Device* const virtualCable = cable();
    const Device *listen = find(choice_.listen), *spare = find(choice_.spare);
    const bool possible = spare && !spare->cable, direct = choice_.route && !choice_.cable, setting = virtualCable && virtualCable->driverLoopback, waiting = choice_.route && choice_.cable && (!virtualCable || setting);
    const float gap = tight ? 4.0f : 8.0f;
    float y = tight ? 8.0f : 26.0f;
    c_.text(L"How should PlainEQ work?", gfx::box(x, y, width, 32), pal_->text, 22, gfx::Left, true);
    y += tight ? 36 : 46;

    auto outputs = [&] {
        picker(kListen, gfx::box(inner, y, width - 46, 34), L"You listen on", listen && listen->isDefault ? L"in use now" : L"", listen ? listen->name : L"");
        y += 36;
        if (direct) picker(kSpare, gfx::box(inner, y, width - 46, 34), L"Unused output", spare && spare->driverLoopback ? L"its driver alters the sound" : spare && spare->digital ? L"leave it unconnected" : L"will be kept muted", spare ? spare->name : L""), y += 38;
        checkbox(kAutostart, gfx::box(inner - 14, y, width - 32, 34), L"Start with Windows, in the notification area", L"", choice_.autostart);
        y += tight ? 42 : 46;
    };
    y += way(kRoute, x, y, width, L"Without installing anything", possible ? L"least invasive" : L"",
             possible ? L"No administrator rights, no driver, no security setting. The sound takes a detour through an output you do not use, which adds 10 to 25 ms. PlainEQ has to keep running."
                      : L"Needs a second output that you do not use, such as a digital socket or a monitor. This computer has none connected right now.",
             direct, possible, brief) + gap;
    if (direct) outputs();
    y += way(kCable, x, y, width, L"Through VB-CABLE", setting ? L"one setting left" : virtualCable ? L"installed" : L"needs a driver",
             L"The same detour, but through a virtual sound card, so that none of your outputs is used up. VB-CABLE is a separate program by VB-Audio with its own driver.", choice_.route && choice_.cable, true, brief) + gap;
    if (waiting) {
        const std::wstring steps = setting
            ? L"VB-CABLE is installed, but its own loopback delays the sound and rounds it. In its control panel, untick Options > Enable Loopback Streaming, then restart the computer."
            : L"VB-CABLE is not installed yet. Get it from VB-Audio (donationware), run its setup as administrator and restart the computer. This page notices when it is there.";
        const float left = setting ? button(kCablePanel, x + width, y, L"Open its control panel", false) : button(kGetCable, x + width, y, L"Open vb-audio.com", false);
        c_.text(steps, {inner, y - 2, left - 8, y + 60}, pal_->text2, 13, gfx::Left, false, true);
        y += 58;
    } else if (choice_.route && choice_.cable) {
        outputs();
    }
    y += way(kEngine, x, y, width, L"Inside Windows' audio engine", L"no delay",
             L"Nothing to keep running. Needs administrator rights and turns off Windows' protected audio mode, a security setting.", !choice_.route, true, brief) + gap;
    if (!choice_.route) {
        const int all = static_cast<int>(rows_.size()), room = std::max(1, static_cast<int>((h - y - (tight ? 200 : 215) - (plugin_ ? 36 : 0)) / 36)), most = all > room ? room - (room > 1) : all;
        for (int i = 0; i < most; ++i) {
            const Row& r = rows_[i];
            checkbox(i, gfx::box(inner - 14, y, width - 32, 33), r.device.name, r.device.isDefault ? L"in use now" : r.device.plugged ? L"" : L"nothing plugged in", r.checked);
            y += 36;
        }
        if (all > most) c_.text(std::to_wstring(all - most) + L" more: make the window larger to see them", gfx::box(inner, y, width, 30), pal_->text2, 13), y += 32;
        if (rows_.empty()) c_.text(L"Windows reports no playback devices.", gfx::box(inner, y, width, 34), pal_->text2, 14), y += 36;
        y += 8;
    }
    checkbox(kPlugin, gfx::box(x, y, width, 38), L"VST3 plugin for FL Studio, Ableton Live and other DAWs", choice_.route ? L"needs administrator permission once" : L"for ASIO outputs", plugin_);
    if (plugin_) picker(kFolder, gfx::box(inner, y + 40, width - 46, 34), L"Plugin folder", _wcsicmp(folder_.c_str(), setup::standardPluginFolder().c_str()) ? L"FL Studio does not look here" : L"every DAW looks here", folder_), y += 36;
    y += tight ? 42 : 52;

    const std::wstring about = choice_.route
        ? L"While PlainEQ runs, Windows plays into " + std::wstring(choice_.cable ? L"VB-CABLE" : L"the unused output") + L", and 100 % on its volume control is as loud as you have it now. When PlainEQ ends, even by a crash, everything is "
          L"switched back. Programs that use a particular output, exclusive mode or ASIO are "
          L"not equalized, and copy-protected video may stay silent. Settings are kept in your user folder."
        : L"PlainEQ adds itself to the effect list of the selected outputs and restarts Windows Audio, so sound stops for a few seconds. Windows only loads effects without a Microsoft "
          L"signature when its protected audio mode is off (DisableProtectedAudioDG). Then programs with administrator rights could reach the audio stream, and some copy-protected video may "
          L"refuse to play. Uninstalling restores everything.";
    if (!message_.empty()) {
        const float mh = c_.textHeight(message_, 13, width - 28) + 20;
        c_.fill(gfx::box(x, y, width, mh), gfx::fade(pal_->bands[1], 0.16f), 6);
        c_.text(message_, {x + 14, y + 10, x + width - 14, y + mh}, pal_->text, 13, gfx::Left, false, true);
        y += mh + 12;
    }
    c_.text(L"What changes on this computer", gfx::box(x, y, width, 20), pal_->text, 13, gfx::Left, true);
    y += 23;
    c_.text(about, {x, y, x + width, y + 200}, pal_->text2, 13, gfx::Left, false, true);
    y = h - 54;
    c_.fill({0, y - 10, w, h}, pal_->back);
    if (busy()) {
        c_.text(L"Setting up and checking\u2026", gfx::box(x, y, width, 36), pal_->text2, 14, gfx::Right);
    } else {
        const bool elevate = !choice_.route || update_ || pluginChanges() || !setup::attachedDevices({}).empty();
        const float right = waiting ? x + width : button(kApply, x + width, y, choice_.route && !elevate ? L"Start" : first_ ? L"Install" : update_ ? L"Update" : L"Apply", true);
        if (!first_ || changed_) button(kCancel, right, y, changed_ ? L"Continue" : L"Cancel", false);
    }
    c_.end();
}

void SetupView::chooseFrom(bool spare, int id) {
    HMENU menu = CreatePopupMenu();
    std::vector<std::wstring> guids;
    for (auto& r : rows_) {
        if (!r.device.plugged || r.device.cable) continue;
        guids.push_back(r.device.guid);
        AppendMenuW(menu, MF_STRING | (r.device.guid == (spare ? choice_.spare : choice_.listen) ? MF_CHECKED : 0), guids.size(), r.device.name.c_str());
    }
    const POINT p = below(id);
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (r <= 0) return;
    const std::wstring before = spare ? choice_.spare : choice_.listen;
    std::wstring &chosen = spare ? choice_.spare : choice_.listen, &other = spare ? choice_.listen : choice_.spare;
    chosen = guids[r - 1];
    if (chosen == other) other = before;  // swap
}

POINT SetupView::below(int id) const {
    POINT p{};
    for (auto& [i, r] : areas_) if (i == id) p = {static_cast<LONG>(r.left * scale_), static_cast<LONG>((r.bottom + 2) * scale_)};
    ClientToScreen(hwnd_, &p);
    return p;
}

bool SetupView::pluginChanges() const { return plugin_ != setup::pluginInstalled() || (plugin_ && _wcsicmp(folder_.c_str(), setup::pluginFolder().c_str())); }

void SetupView::chooseFolder() {
    const std::wstring standard = setup::standardPluginFolder();
    const bool other = _wcsicmp(folder_.c_str(), standard.c_str()) != 0;
    auto label = [](std::wstring s) {
        for (size_t i = 0; (i = s.find(L'&', i)) != s.npos; i += 2) s.insert(i, 1, L'&');
        return s;
    };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (other ? 0 : MF_CHECKED), 1, label(standard).c_str());
    if (other) AppendMenuW(menu, MF_STRING | MF_CHECKED, 2, label(folder_).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, L"Choose another folder\u2026");
    const HWND self = hwnd_;  // this object can go while a dialog is open
    const POINT p = below(kFolder);
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, self, nullptr);
    DestroyMenu(menu);
    if (!IsWindow(self)) return;
    if (r == 1) folder_ = standard;
    if (r == 3) {
        using Microsoft::WRL::ComPtr;
        ComPtr<IFileOpenDialog> dialog;
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(L"Folder for the VST3 plugin");
        if (SUCCEEDED(SHCreateItemFromParsingName(folder_.c_str(), nullptr, IID_PPV_ARGS(&item)))) dialog->SetFolder(item.Get());
        const bool chosen = SUCCEEDED(dialog->Show(GetAncestor(self, GA_ROOT))) && SUCCEEDED(dialog->GetResult(item.ReleaseAndGetAddressOf())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path));
        if (!IsWindow(self)) return CoTaskMemFree(path);
        if (chosen) folder_ = path;
        CoTaskMemFree(path);
    }
    InvalidateRect(self, nullptr, FALSE);
}

void SetupView::click(int id) {
    if (busy()) return;
    if (id >= 0 && id < static_cast<int>(rows_.size())) rows_[id].checked = !rows_[id].checked;
    else if (id == kRoute) choice_.route = true, choice_.cable = false, pickOutputs();
    else if (id == kCable) choice_.route = choice_.cable = true;
    else if (id == kGetCable) ShellExecuteW(GetAncestor(hwnd_, GA_ROOT), L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
    else if (id == kEngine) choice_.route = false;
    else if (id == kListen || id == kSpare) chooseFrom(id == kSpare, id);
    else if (id == kCablePanel) {  // it can only change its settings as administrator
        wchar_t panel[MAX_PATH];
        ExpandEnvironmentStringsW(L"%ProgramW6432%\\VB\\CABLE\\VBCABLE_ControlPanel.exe", panel, MAX_PATH);
        const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(GetAncestor(hwnd_, GA_ROOT), L"runas", panel, nullptr, nullptr, SW_SHOWNORMAL));
        message_ = r == SE_ERR_FNF || r == SE_ERR_PNF ? L"The control panel was not found. It is VBCABLE_ControlPanel.exe in the folder you installed VB-CABLE from." : L"";
    } else if (id == kAutostart) choice_.autostart = !choice_.autostart;
    else if (id == kPlugin) plugin_ = !plugin_;
    else if (id == kFolder) return chooseFolder();
    else if (id == kApply) {
        apply();  // may destroy this object
        return;
    } else if (id == kCancel) {
        finish(changed_);  // "Continue" after a setup that partly worked
        return;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SetupView::finish(bool chosen) {
    const auto done = done_;
    Choice c = choice_;
    if (const Device* d = cable(); c.cable && d) c.spare = d->guid;
    done(chosen ? &c : nullptr);
}

void SetupView::apply() {
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (const Device* d = cable(); choice_.route && choice_.cable && (!d || d->driverLoopback)) return;  // Enter key while something is missing
    const auto attached = setup::attachedDevices({});
    if (choice_.route && attached.empty() && !pluginChanges() && !update_) return finish(true);
    std::wstring list;
    if (!choice_.route) {
        for (auto& r : rows_) if (r.checked) list += (list.empty() ? L"" : L",") + r.device.guid;
        // Attached outputs that are not connected right now are not listed; leave them as they are.
        for (auto& g : attached)
            if (std::none_of(rows_.begin(), rows_.end(), [&](auto& r) { return _wcsicmp(r.device.guid.c_str(), g.c_str()) == 0; })) list += (list.empty() ? L"" : L",") + g;
        if (list.empty() && !plugin_ && first_) {
            message_ = L"Select at least one output or the plugin.";
            return;
        }
    }
    const std::wstring arguments = L"--apply \"" + list + L"\"" + (plugin_ ? L" --vst3 " + setup::quoted(folder_) : L"");
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    SHELLEXECUTEINFOW x{sizeof x};
    x.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    x.hwnd = GetAncestor(hwnd_, GA_ROOT);
    x.lpVerb = L"runas";
    x.lpFile = exe;
    x.lpParameters = arguments.c_str();
    x.nShow = SW_HIDE;
    if (!ShellExecuteExW(&x) || !x.hProcess) {
        message_ = GetLastError() == ERROR_CANCELLED ? L"Nothing was changed: the administrator permission was declined." : L"The setup could not be started.";
        return;
    }
    process_ = x.hProcess;
    message_.clear();
    SetTimer(hwnd_, 1, 100, nullptr);
}

void SetupView::poll() {
    if (!process_ || WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) return;
    KillTimer(hwnd_, 1);
    DWORD code = 1;
    GetExitCodeProcess(process_, &code);
    CloseHandle(process_);
    process_ = nullptr;
    changed_ = true;
    message_ = code == 0 ? L"" : setup::lastResult();
    if (code != 0 && message_.empty()) message_ = L"The setup did not finish.";
    if (code == 0) return finish(true);
    load(true);
    InvalidateRect(hwnd_, nullptr, FALSE);
}
