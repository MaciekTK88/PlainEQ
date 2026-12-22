#include "view.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

#include "../core/preset.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

constexpr wchar_t kClass[] = L"PlainEQ.View";
constexpr double kAxisLow = 10.0, kAxisHigh = 22000.0;
constexpr float kRow = 28.0f;
constexpr float kSpectrumRange = 72.0f;  // dB over the height of the graph, down from full scale
constexpr wchar_t kUserKey[] = L"Software\\PlainEQ";

HINSTANCE module() { return reinterpret_cast<HINSTANCE>(&__ImageBase); }

double roundDigits(double v, int digits) {
    if (v == 0) return 0;
    const double m = std::pow(10.0, digits - 1 - static_cast<int>(std::floor(std::log10(std::fabs(v)))));
    return std::round(v * m) / m;
}

float decibels(float linear) { return linear > 1e-5f ? 20.0f * std::log10(linear) : -100.0f; }

std::wstring fixed(double v, int decimals) {
    wchar_t b[32];
    swprintf_s(b, L"%.*f", decimals, v);
    return b;
}

std::wstring signedDb(double v) {
    const std::wstring t = preset::format(v, 3);
    return v > 0 ? L"+" + t : t;
}

bool down(int vk) { return GetKeyState(vk) < 0; }

}  // namespace

// ---------------------------------------------------------------------------
// Window

bool EqView::create(HWND parent, RECT r, float scale) {
    static const ATOM atom = [] {
        WNDCLASSEXW wc{sizeof wc};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = windowProc;
        wc.hInstance = module();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        return RegisterClassExW(&wc);
    }();
    if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    scale_ = scale;
    hwnd_ = CreateWindowExW(0, kClass, L"PlainEQ", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_TABSTOP, r.left, r.top, r.right - r.left, r.bottom - r.top, parent, nullptr, module(), this);
    if (!hwnd_) return false;
    DWORD on = 1, size = sizeof on;
    if (host_.keepsChoices() && RegGetValueW(HKEY_CURRENT_USER, kUserKey, L"Spectrum", RRF_RT_REG_DWORD, nullptr, &on, &size) == ERROR_SUCCESS) showSpectrum_ = on != 0;
    reload();
    SetTimer(hwnd_, 1, 33, nullptr);
    return true;
}

EqView::~EqView() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (editFont_) DeleteObject(editFont_);
    if (editBrush_) DeleteObject(editBrush_);
}

void EqView::setScale(float scale) {
    if (edit_) endEdit(true);
    scale_ = scale;
    if (editFont_) DeleteObject(editFont_);
    editFont_ = nullptr;
    repaint();
}

LRESULT CALLBACK EqView::windowProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* self = static_cast<EqView*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<EqView*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self) return DefWindowProcW(h, m, w, l);
    if (m == WM_NCDESTROY) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
        self->edit_ = nullptr;
        return DefWindowProcW(h, m, w, l);
    }
    return self->handle(m, w, l);
}

LRESULT EqView::handle(UINT m, WPARAM w, LPARAM l) {
    const gfx::Point p{GET_X_LPARAM(l) / scale_, GET_Y_LPARAM(l) / scale_};
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        paint();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(w)); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (edit_) endEdit(true);
        repaint();
        return 0;
    case WM_TIMER: tick(); return 0;
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: repaint(); return 0;
    case WM_MOUSEMOVE: {
        if (dragging_) {
            drag(p);
            return 0;
        }
        const Spot s = hit(p);
        if (!(s == hover_)) {
            hover_ = s;
            repaint();
        }
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        hover_ = {};
        repaint();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            const Kind k = hover_.kind;
            const bool text = k == CellFreq || k == CellGain || k == CellQ || k == CellBw || (k == Preamp && !s_.autoGain);
            SetCursor(LoadCursorW(nullptr, text ? IDC_IBEAM : k == Node ? IDC_SIZEALL : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (edit_) endEdit(true);
        ::SetFocus(hwnd_);
        keyboardFocus_ = false;
        press(hit(p), p);
        return 0;
    case WM_LBUTTONUP: release(); return 0;
    case WM_CAPTURECHANGED:
        if (dragging_) release();
        return 0;
    case WM_LBUTTONDBLCLK: {
        const Spot s = hit(p);
        if (s.kind == Graph) {
            remember();
            const int i = addBand(roundDigits(freqAt(p.x), 3), eq::quantize(dbAt(p.y), 10));
            if (i >= 0) changed();
        } else if (s.kind == Node) {
            release();
            beginEdit({CellFreq, s.row});
        } else {
            press(s, p);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        if (edit_) endEdit(true);
        const Spot s = hit(p);
        if (s.row >= 0) {
            selected_ = s.row;
            repaint();
            bandMenu(s.row, screenPoint(p.x, p.y));
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT at{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(hwnd_, &at);
        wheel(GET_WHEEL_DELTA_WPARAM(w), {at.x / scale_, at.y / scale_});
        return 0;
    }
    case WM_KEYDOWN:
        if (key(w)) return 0;
        break;
    case WM_CTLCOLOREDIT: {
        auto dc = reinterpret_cast<HDC>(w);
        auto ref = [](gfx::Color c) { return RGB(static_cast<int>(c.r * 255 + .5f), static_cast<int>(c.g * 255 + .5f), static_cast<int>(c.b * 255 + .5f)); };
        SetTextColor(dc, ref(pal_->text));
        SetBkColor(dc, ref(pal_->control));
        if (editBrush_) DeleteObject(editBrush_);
        editBrush_ = CreateSolidBrush(ref(pal_->control));
        return reinterpret_cast<LRESULT>(editBrush_);
    }
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

POINT EqView::screenPoint(float x, float y) const {
    POINT p{static_cast<LONG>(std::lround(x * scale_)), static_cast<LONG>(std::lround(y * scale_))};
    ClientToScreen(hwnd_, &p);
    return p;
}

// ---------------------------------------------------------------------------
// State

void EqView::reload() {
    pal_ = &gfx::palette(host_.dark());
    s_ = host_.load();
    revision_ = host_.revision();
    presetContent_ = eq::Settings{};
    presetKnown_ = preset::load(host_.presetName(), presetContent_);
    if (selected_ >= static_cast<int>(s_.bandCount)) selected_ = -1;
    recompute();
    repaint();
}

void EqView::recompute() {
    rate_ = host_.sampleRate();
    eq::Settings s = s_;
    s.power = 1;
    eq::build(s, rate_, shown_);
    each_.clear();
    for (uint32_t i = 0; i < s_.bandCount; ++i) {
        eq::Band b = s_.bands[i];
        each_.push_back(eq::hasGain(b.type) && b.gain == 0 ? eq::Biquad{} : eq::design(b, rate_));
    }
}

void EqView::changed() {
    eq::sanitize(s_);
    host_.store(s_);
    revision_ = host_.revision();
    recompute();
    repaint();
}

void EqView::remember() {
    if (!undo_.empty() && undo_.back() == s_) return;
    undo_.push_back(s_);
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
}

void EqView::undo(bool redo) {
    auto& from = redo ? redo_ : undo_;
    auto& to = redo ? undo_ : redo_;
    while (!from.empty() && from.back() == s_) from.pop_back();
    if (from.empty()) return;
    to.push_back(s_);
    s_ = from.back();
    from.pop_back();
    if (selected_ >= static_cast<int>(s_.bandCount)) selected_ = -1;
    changed();
}

int EqView::addBand(double freq, double gain) {
    if (s_.bandCount >= eq::kMaxBands) {
        MessageBeep(MB_OK);
        return -1;
    }
    const int i = static_cast<int>(s_.bandCount++);
    s_.bands[i] = eq::Band{1, eq::Peak, freq, gain, 1.0};
    selected_ = i;
    showRow(i);
    return i;
}

void EqView::removeBand(int row) {
    if (row < 0 || row >= static_cast<int>(s_.bandCount)) return;
    remember();
    std::move(s_.bands + row + 1, s_.bands + s_.bandCount, s_.bands + row);
    --s_.bandCount;
    selected_ = std::min(row, static_cast<int>(s_.bandCount) - 1);
    changed();
}

void EqView::setType(int row, uint32_t type) {
    eq::Band& b = s_.bands[row];
    if (b.type == type) return;
    remember();
    if (!eq::hasGain(type)) b.gain = 0;
    // A shelf or pass filter with the narrow Q of a peak would ring; start from the neutral one.
    if (type != eq::Peak && b.type == eq::Peak && b.q == 1.0) b.q = type == eq::Notch ? 10.0 : type == eq::BandPass || type == eq::AllPass ? 1.0 : 0.71;
    b.type = type;
    changed();
}

bool EqView::presetEdited() const {
    if (!presetKnown_) return true;
    if (s_.bandCount != presetContent_.bandCount || !std::equal(s_.bands, s_.bands + s_.bandCount, presetContent_.bands)) return true;
    return !s_.autoGain && s_.preamp != presetContent_.preamp;
}

void EqView::applyPreset(const std::wstring& name) {
    eq::Settings s = s_;
    if (!preset::load(name, s)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    remember();
    s_ = s;
    selected_ = -1;
    scroll_ = 0;
    host_.setPresetName(name);
    changed();
    reload();
}

void EqView::savePreset(const std::wstring& name) {
    if (preset::save(name, s_, shown_.gainDb)) {
        host_.setPresetName(name);
        reload();
    } else {
        MessageBoxW(hwnd_, L"The preset could not be written to the presets folder.", L"PlainEQ", MB_OK | MB_ICONWARNING);
    }
}

void EqView::tick() {
    if (!IsWindowVisible(hwnd_) || IsIconic(GetAncestor(hwnd_, GA_ROOT))) return;
    if (host_.revision() != revision_ || host_.sampleRate() != rate_) {
        if (!dragging_ && !edit_) reload();
    }
    const Level level = host_.level();
    const float before = meter_, holdBefore = meterHold_;
    const bool playingBefore = playing_;
    if (level.playing) {
        notPlaying_ = 0;
        playing_ = true;
        const float now = decibels(level.peak);
        meter_ = std::max(now, meter_ - 1.2f);
        meterHold_ = std::max(meter_, meterHold_ - 0.25f);
        if (level.peak > 1.0f && !clipped_) clipped_ = true;
    } else if (++notPlaying_ > 10) {
        playing_ = false;
        meter_ = meterHold_ = -100;
    }
    const uint64_t tickNow = GetTickCount64();
    const double seconds = std::min<uint64_t>(tickNow - lastTick_, 1000) / 1000.0;
    lastTick_ = tickNow;
    if (showSpectrum_ && spectrum_.update(host_.sound(), rate_, seconds)) repaint();
    auto step = [](float db) { return static_cast<int>(std::max(db, -61.0f) * 4); };
    if (step(before) != step(meter_) || step(holdBefore) != step(meterHold_) || playingBefore != playing_) repaint();
}

// ---------------------------------------------------------------------------
// Drawing

float EqView::xOf(double f) const {
    return plot_.left + static_cast<float>(std::log(f / kAxisLow) / std::log(kAxisHigh / kAxisLow)) * (plot_.right - plot_.left);
}
float EqView::yOf(double db) const { return plot_.top + static_cast<float>((range_ - db) / (2 * range_)) * (plot_.bottom - plot_.top); }
double EqView::freqAt(float x) const { return kAxisLow * std::pow(kAxisHigh / kAxisLow, (x - plot_.left) / (plot_.right - plot_.left)); }
double EqView::dbAt(float y) const { return range_ - 2 * range_ * (y - plot_.top) / (plot_.bottom - plot_.top); }

// Where the handle of a band sits: its gain, or the resonance at the corner of a pass filter.
double EqView::handleDb(const eq::Band& b) const {
    if (eq::hasGain(b.type)) return b.gain;
    if (b.type == eq::LowPass || b.type == eq::HighPass) return 20 * std::log10(b.q);
    return 0;
}

void EqView::paint(HDC dc) {
    if (!c_.begin(hwnd_, scale_, dc)) return;
    areas_.clear();
    c_.clear(pal_->back);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float w = rc.right / scale_, h = rc.bottom / scale_;
    paintHeader(w);
    float top = 60;
    const std::wstring notice = host_.notice();
    if (!notice.empty()) {
        const gfx::Rect r = gfx::box(16, top, w - 32, 38);
        c_.fill(r, gfx::fade(pal_->bands[1], 0.16f), 6);
        const std::wstring button = host_.noticeButton();
        const float bw = button.empty() ? 0 : c_.textWidth(button, 13, true) + 28;
        c_.text(notice, gfx::box(30, top, w - 60 - bw, 38), pal_->text);
        if (bw > 0) {
            const gfx::Rect b = mark({Notice}, gfx::box(w - 22 - bw, top + 5, bw, 28));
            c_.fill(b, hover_.kind == Notice ? pal_->hover : pal_->control, 5);
            c_.text(button, b, pal_->text, 13, gfx::Center, true);
            focusRing({Notice}, b, 5);
        }
        top += 48;
    }
    const float full = 26 + kRow * 11 + 14;
    const float panel = std::clamp(h * 0.47f, 220.0f, full);
    paintGraph({16, top, w - 16, h - panel - 8});
    const float side = 264;
    paintTable({16, h - panel, w - side - 40, h - 10});
    paintSide({w - side - 16, h - panel, w - 16, h - 12});
    c_.end();
}

void EqView::focusRing(Spot s, gfx::Rect r, float radius) {
    if (keyboardFocus_ && focus_ == s && GetFocus() == hwnd_) c_.frame(gfx::inset(r, -2), pal_->accent, radius + 2, 1.5f);
}

void EqView::dropdown(Spot s, gfx::Rect r, const std::wstring& text, const std::wstring& note, bool enabled) {
    mark(s, r);
    c_.fill(r, hover_ == s ? pal_->hover : pal_->control, 6);
    const float noteWidth = note.empty() ? 0 : c_.textWidth(note, 12) + 10;
    c_.text(text, {r.left + 12, r.top, r.right - 28 - noteWidth, r.bottom}, enabled ? pal_->text : pal_->text3);
    if (!note.empty()) c_.text(note, {r.right - 28 - noteWidth, r.top, r.right - 30, r.bottom}, pal_->text2, 12, gfx::Right);
    c_.chevron({r.right - 16, (r.top + r.bottom) / 2}, pal_->text2);
    focusRing(s, r, 6);
}

void EqView::paintHeader(float w) {
    const float y = 14, h = 34;
    float x = 16;
    {
        const gfx::Rect r = mark({Power}, gfx::box(x, y, 92, h));
        const bool on = s_.power != 0;
        c_.fill(r, on ? (hover_.kind == Power ? gfx::fade(pal_->accent, 0.88f) : pal_->accent) : (hover_.kind == Power ? pal_->hover : pal_->control), 6);
        const gfx::Color ink = on ? pal_->onAccent : pal_->text2;
        const gfx::Point m{r.left + 21, (r.top + r.bottom) / 2};
        gfx::ComPtr<ID2D1PathGeometry> arc;
        gfx::ComPtr<ID2D1GeometrySink> sink;
        c_.factory()->CreatePathGeometry(&arc);
        arc->Open(&sink);
        sink->BeginFigure({m.x - 3.8f, m.y - 4.2f}, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc({{m.x + 3.8f, m.y - 4.2f}, {5.8f, 5.8f}, 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE});
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        c_.path(arc.Get(), ink, 1.7f);
        c_.line(m.x, m.y - 7, m.x, m.y - 1, ink, 1.7f, c_.round());
        c_.text(on ? L"EQ on" : L"EQ off", {r.left + 36, r.top, r.right, r.bottom}, ink, 13, gfx::Left, true);
        focusRing({Power}, r, 6);
        x = r.right + 10;
    }
    const float right = w - 16 - 34 - (host_.hasDevices() ? 0 : -44.0f);
    const float saveWidth = 62;
    float space = right - x - saveWidth - 20;
    if (host_.hasDevices()) {
        const float dw = std::min(340.0f, space * 0.52f);
        dropdown({Device}, gfx::box(x, y, dw, h), host_.deviceName(), L"");
        x += dw + 10;
        space -= dw + 10;
        const gfx::Rect more = mark({More}, gfx::box(w - 16 - 34, y, 34, h));
        c_.fill(more, hover_.kind == More ? pal_->hover : pal_->control, 6);
        for (int i = -1; i <= 1; ++i) c_.circle({(more.left + more.right) / 2 + i * 6.0f, (more.top + more.bottom) / 2}, 1.6f, pal_->text2);
        focusRing({More}, more, 6);
    }
    const float pw = std::min(320.0f, space);
    const bool edited = presetEdited();
    std::wstring name = host_.presetName();
    dropdown({Preset}, gfx::box(x, y, pw, h), name.empty() ? L"No preset" : name, edited ? L"edited" : L"");
    x += pw + 10;
    const gfx::Rect save = mark({Save}, gfx::box(x, y, saveWidth, h));
    c_.fill(save, hover_.kind == Save && edited ? pal_->hover : pal_->control, 6);
    c_.text(L"Save", save, edited ? pal_->text : pal_->text3, 13, gfx::Center);
    focusRing({Save}, save, 6);
}

void EqView::paintGraph(gfx::Rect r) {
    plot_ = {r.left + 36, r.top + 6, r.right - 8, r.bottom - 22};
    if (plot_.bottom - plot_.top < 40) return;
    mark({Graph}, plot_);
    const bool on = s_.power != 0;

    if (!dragging_) {
        double need = std::max(std::fabs(shown_.peakDb), std::fabs(shown_.gainDb));
        for (uint32_t i = 0; i < s_.bandCount; ++i) need = std::max(need, std::fabs(handleDb(s_.bands[i])));
        range_ = 48;
        for (double t : {36.0, 24.0, 18.0, 12.0, 9.0}) if (need <= t - 1.5) range_ = t;
    }
    c_.fill(plot_, pal_->surface, 4);

    // Grid
    for (double decade : {10.0, 100.0, 1000.0, 10000.0})
        for (int i = 1; i < 10; ++i) {
            const double f = decade * i;
            if (f <= kAxisLow || f >= kAxisHigh) continue;
            c_.line(xOf(f), plot_.top, xOf(f), plot_.bottom, i == 1 ? pal_->lineStrong : pal_->line, i == 1 ? 0.75f : 1.0f);
        }
    for (double f : {20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0})
        c_.text(f >= 1000 ? preset::format(f / 1000) + L"k" : preset::format(f), gfx::box(xOf(f) - 24, plot_.bottom + 3, 48, 16), pal_->text2, 11, gfx::Center);
    const double step = range_ <= 9 ? 3 : range_ <= 24 ? 6 : 12;
    for (double db = -std::floor(range_ / step) * step; db <= range_; db += step) {
        const float y = yOf(db);
        if (y > plot_.top + 1 && y < plot_.bottom - 1) c_.line(plot_.left, y, plot_.right, y, db == 0 ? pal_->lineStrong : pal_->line, db == 0 ? 1.25f : 1.0f);
        c_.text(signedDb(db), gfx::box(r.left - 8, std::clamp(y - 8, plot_.top - 6, plot_.bottom - 10), 38, 16), pal_->text2, 11, gfx::Right);
    }
    c_.clip(plot_);
    if (showSpectrum_)
        for (const eq::Spectrum::Bar& b : spectrum_.bars())
            if (b.db > -kSpectrumRange) c_.fill({xOf(b.low) + 1, plot_.top - (plot_.bottom - plot_.top) * b.db / kSpectrumRange, xOf(b.high) - 1, plot_.bottom}, gfx::fade(pal_->text3, 0.34f));
    {
        const gfx::Rect chip = mark({SpectrumSwitch}, gfx::box(plot_.left + 8, plot_.top + 8, 88, 22));
        const gfx::Color ink = showSpectrum_ ? pal_->accent : pal_->text3;
        c_.fill(chip, hover_.kind == SpectrumSwitch ? pal_->hover : pal_->control, 5);
        const float tall[] = {5, 10, 7, 3};
        for (int i = 0; i < 4; ++i) c_.fill(gfx::box(chip.left + 8 + i * 4.0f, chip.bottom - 6 - tall[i], 3, tall[i]), ink);
        c_.text(L"Spectrum", {chip.left + 29, chip.top, chip.right, chip.bottom}, showSpectrum_ ? pal_->text : pal_->text2, 11);
        focusRing({SpectrumSwitch}, chip, 5);
    }

    const int points = std::max(2, static_cast<int>(plot_.right - plot_.left) + 1);
    auto trace = [&](auto&& db, bool closed) {
        gfx::ComPtr<ID2D1PathGeometry> g;
        gfx::ComPtr<ID2D1GeometrySink> sink;
        c_.factory()->CreatePathGeometry(&g);
        g->Open(&sink);
        const float zero = yOf(0);
        for (int i = 0; i < points; ++i) {
            const float x = plot_.left + i;
            const gfx::Point p{x, std::clamp(yOf(db(std::min(freqAt(x), rate_ / 2))), plot_.top - 50, plot_.bottom + 50)};
            if (i == 0) {
                sink->BeginFigure(closed ? gfx::Point{x, zero} : p, closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
                if (closed) sink->AddLine(p);
            } else {
                sink->AddLine(p);
            }
        }
        if (closed) sink->AddLine({plot_.left + points - 1, zero});
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        sink->Close();
        return g;
    };

    const int active = hover_.row >= 0 && hover_.row < static_cast<int>(s_.bandCount) ? hover_.row : selected_;
    for (int i = 0; i < static_cast<int>(s_.bandCount); ++i) {
        const eq::Biquad& q = each_[i];
        const float dim = on && s_.bands[i].on ? 1.0f : 0.35f;
        auto db = [&](double f) { return eq::cascadeDb(&q, 1, f, rate_); };
        if (i == active) c_.area(trace(db, true).Get(), gfx::fade(bandColor(i), 0.20f * dim));
        c_.path(trace(db, false).Get(), gfx::fade(bandColor(i), (i == active ? 0.95f : 0.45f) * dim), 1.2f);
    }
    auto total = [&](double f) { return shown_.count ? eq::cascadeDb(shown_.filter, shown_.count, f, rate_) : 0.0; };

    // Everything above this line would exceed full scale; automatic gain moves it to the top of the curve.
    const double ceiling = -shown_.gainDb;
    const bool over = shown_.peakDb + shown_.gainDb > 0.005;
    if (on && (shown_.count || shown_.gainDb != 0)) {
        const float y = yOf(ceiling);
        if (over) c_.fill({plot_.left, plot_.top, plot_.right, y}, gfx::fade(pal_->danger, 0.10f));
        c_.line(plot_.left, y, plot_.right, y, over ? pal_->danger : pal_->text2, 1.0f, c_.dashed());
        c_.text(over ? L"can clip above 0 dBFS" : L"0 dBFS", gfx::box(plot_.right - 166, y > plot_.top + 20 ? y - 18 : y + 2, 160, 16), over ? pal_->danger : pal_->text2, 11, gfx::Right);
    }
    c_.path(trace(total, false).Get(), gfx::fade(pal_->text, on ? 1.0f : 0.4f), 2.2f);

    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < static_cast<int>(s_.bandCount); ++i) {
            if ((i == active) != (pass == 1)) continue;
            const eq::Band& b = s_.bands[i];
            const gfx::Point p{std::clamp(xOf(b.freq), plot_.left, plot_.right), std::clamp(yOf(handleDb(b)), plot_.top, plot_.bottom)};
            const float rad = i == active ? 11.0f : 9.5f;
            if (b.on) {
                c_.circle(p, rad, bandColor(i));
                if (i == selected_) c_.ring(p, rad + 2.5f, pal_->text, 1.5f);
            } else {
                c_.circle(p, rad, pal_->surface);
                c_.ring(p, rad, gfx::fade(bandColor(i), 0.8f), 1.5f);
            }
            c_.text(std::to_wstring(i + 1), gfx::box(p.x - 14, p.y - 9, 28, 17), b.on ? pal_->back : bandColor(i), 11, gfx::Center, true);
            mark({Node, i}, gfx::box(p.x - 13, p.y - 13, 26, 26));
        }
    c_.unclip();

    if (s_.bandCount == 0) c_.text(L"Flat. Double-click here to add a band, or use the table below.", {plot_.left, yOf(0) + 16, plot_.right, yOf(0) + 40}, pal_->text2, 13, gfx::Center);
    if (dragging_ && selected_ >= 0) {
        const eq::Band& b = s_.bands[selected_];
        std::wstring t = preset::format(b.freq, 1) + L" Hz";
        if (eq::hasGain(b.type)) t += L"   " + signedDb(b.gain) + L" dB";
        t += L"   Q " + preset::format(b.q);
        const float tw = c_.textWidth(t, 12) + 20;
        const float x = std::clamp(xOf(b.freq) - tw / 2, plot_.left + 4, plot_.right - tw - 4);
        const float ny = std::clamp(yOf(handleDb(b)), plot_.top, plot_.bottom);
        const gfx::Rect tag = gfx::box(x, ny > plot_.top + 44 ? ny - 40 : ny + 18, tw, 22);
        c_.fill(tag, pal_->hover, 5);
        c_.text(t, tag, pal_->text, 12, gfx::Center);
    }
}

void EqView::field(Spot s, gfx::Rect r, const std::wstring& value, const std::wstring& unit, bool enabled, float size) {
    if (editing_ == s && edit_) {
        c_.fill(r, pal_->control, 4);
        c_.frame(r, pal_->accent, 4, 1.5f);
        mark(s, r);
        return;
    }
    if (enabled) {
        mark(s, r);
        if (hover_ == s) c_.fill(r, pal_->hover, 4);
    }
    const float uw = unit.empty() ? 0 : c_.textWidth(unit, 12) + 5;
    c_.text(value, {r.left + 4, r.top, r.right - 8 - uw, r.bottom}, enabled ? pal_->text : pal_->text3, size, gfx::Right);
    if (!unit.empty()) c_.text(unit, {r.right - 8 - uw, r.top, r.right - 6, r.bottom}, pal_->text3, 12, gfx::Right);
    focusRing(s, r, 4);
}

void EqView::paintTable(gfx::Rect r) {
    const float w = r.right - r.left;
    const float stretch = std::clamp(w / 600.0f, 1.0f, 1.25f);
    const float x0 = r.left, xType = x0 + 44, xFreq = xType + 126 * stretch, xGain = xFreq + 122 * stretch, xQ = xGain + 108 * stretch, xBw = xQ + 84 * stretch, xDel = xBw + 86 * stretch;
    auto head = [&](const wchar_t* t, float a, float b, gfx::Align al) { c_.text(t, {a, r.top, b, r.top + 22}, pal_->text2, 12, al); };
    head(L"Band", x0, xType, gfx::Left);
    head(L"Type", xType + 10, xFreq, gfx::Left);
    head(L"Frequency", xFreq, xGain - 14, gfx::Right);
    head(L"Gain", xGain, xQ - 14, gfx::Right);
    head(L"Q", xQ, xBw - 14, gfx::Right);
    head(L"Bandwidth", xBw, xDel - 14, gfx::Right);

    const gfx::Rect body{r.left, r.top + 26, std::min(r.right, xDel + 34), r.bottom};
    const int rows = static_cast<int>(s_.bandCount) + (s_.bandCount < eq::kMaxBands ? 1 : 0);
    visibleRows_ = std::max(1, static_cast<int>((body.bottom - body.top) / kRow));
    scroll_ = std::clamp(scroll_, 0.0f, static_cast<float>(std::max(0, rows - visibleRows_)));
    const int first = static_cast<int>(scroll_);
    c_.clip({body.left - 3, body.top - 3, body.right + 8, body.bottom + 3});
    for (int i = first; i < rows && i < first + visibleRows_; ++i) {
        const float y = body.top + (i - first) * kRow;
        if (i == static_cast<int>(s_.bandCount)) {
            const gfx::Rect add = mark({AddBand}, gfx::box(x0, y + 2, 104, kRow - 4));
            c_.fill(add, hover_.kind == AddBand ? pal_->hover : pal_->control, 5);
            c_.line(add.left + 13, y + kRow / 2, add.left + 21, y + kRow / 2, pal_->text2, 1.5f, c_.round());
            c_.line(add.left + 17, y + kRow / 2 - 4, add.left + 17, y + kRow / 2 + 4, pal_->text2, 1.5f, c_.round());
            c_.text(L"Add band", {add.left + 28, add.top, add.right, add.bottom}, pal_->text);
            focusRing({AddBand}, add, 5);
            break;
        }
        const eq::Band& b = s_.bands[i];
        if (i == selected_) c_.fill(gfx::box(x0, y + 1, body.right - x0, kRow - 2), pal_->surface, 5);
        const gfx::Rect sw = mark({BandSwitch, i}, gfx::box(x0 + 4, y + 3, 32, kRow - 6));
        const gfx::Point dot{x0 + 18, y + kRow / 2};
        if (b.on) c_.circle(dot, 9.5f, hover_ == Spot{BandSwitch, i} ? gfx::fade(bandColor(i), 0.8f) : bandColor(i));
        else c_.ring(dot, 8.8f, gfx::fade(bandColor(i), hover_ == Spot{BandSwitch, i} ? 1.0f : 0.7f), 1.5f);
        c_.text(std::to_wstring(i + 1), {dot.x - 14, dot.y - 9, dot.x + 14, dot.y + 8}, b.on ? pal_->back : bandColor(i), 11, gfx::Center, true);
        focusRing({BandSwitch, i}, sw, 5);

        const gfx::Color ink = b.on ? pal_->text : pal_->text3;
        const gfx::Rect type = mark({CellType, i}, gfx::box(xType, y + 2, xFreq - xType - 6, kRow - 4));
        if (hover_ == Spot{CellType, i}) c_.fill(type, pal_->hover, 4);
        c_.text(preset::typeName(b.type), {type.left + 10, type.top, type.right - 22, type.bottom}, ink);
        c_.chevron({type.right - 13, y + kRow / 2}, pal_->text3);
        focusRing({CellType, i}, type, 4);

        auto cell = [&](Kind k, float a, float z, const wchar_t* unit) { field({k, i}, gfx::box(a, y + 2, z - a - 6, kRow - 4), valueText({k, i}), unit, true); };
        cell(CellFreq, xFreq, xGain, L"Hz");
        if (eq::hasGain(b.type)) cell(CellGain, xGain, xQ, L"dB");
        cell(CellQ, xQ, xBw, L"");
        if (b.type != eq::LowPass && b.type != eq::HighPass) cell(CellBw, xBw, xDel, L"oct");

        const gfx::Rect del = mark({BandRemove, i}, gfx::box(xDel, y + 3, 24, kRow - 6));
        if (hover_.row == i || selected_ == i) {
            const gfx::Point m{(del.left + del.right) / 2, (del.top + del.bottom) / 2};
            if (hover_ == Spot{BandRemove, i}) c_.fill(del, pal_->hover, 4);
            c_.line(m.x - 4, m.y - 4, m.x + 4, m.y + 4, pal_->text2, 1.4f, c_.round());
            c_.line(m.x - 4, m.y + 4, m.x + 4, m.y - 4, pal_->text2, 1.4f, c_.round());
        }
    }
    c_.unclip();
    if (rows > visibleRows_) {
        const float track = visibleRows_ * kRow, size = track * visibleRows_ / rows;
        c_.fill(gfx::box(body.right + 4, body.top + (track - size) * scroll_ / (rows - visibleRows_), 4, size), pal_->lineStrong, 2);
    }
}

void EqView::toggle(Spot s, gfx::Rect r, const std::wstring& label, bool on, bool enabled) {
    if (enabled) mark(s, r);
    c_.text(label, {r.left, r.top, r.right - 44, r.bottom}, enabled ? pal_->text : pal_->text3, 13, gfx::Left, true);
    const gfx::Rect t = gfx::box(r.right - 36, (r.top + r.bottom) / 2 - 9, 36, 18);
    const float a = enabled ? 1.0f : 0.45f;
    c_.fill(t, gfx::fade(on ? pal_->accent : (hover_ == s ? pal_->hover : pal_->control), a), 9);
    if (!on) c_.frame(t, gfx::fade(pal_->lineStrong, a), 9);
    c_.circle({on ? t.right - 9 : t.left + 9, t.top + 9}, 6, gfx::fade(on ? pal_->onAccent : pal_->text2, a));
    focusRing(s, t, 9);
}

void EqView::paintSide(gfx::Rect r) {
    float y = r.top;
    c_.text(L"Preamp", gfx::box(r.left, y, 90, 30), pal_->text, 13, gfx::Left, true);
    if (s_.autoGain) {
        c_.text(fixed(shown_.gainDb, 2) + L" dB", gfx::box(r.right - 130, y, 124, 30), pal_->text, 15, gfx::Right);
    } else {
        const gfx::Rect f = gfx::box(r.right - 104, y + 1, 104, 28);
        c_.fill(f, pal_->control, 4);
        field({Preamp}, f, valueText({Preamp}), L"dB", true, 15);
    }
    y += 36;
    toggle({AutoGain}, gfx::box(r.left, y, r.right - r.left, 24), L"Automatic gain", s_.autoGain != 0, true);
    y += 25;
    const std::wstring about = L"Turns the level down by exactly the height of the curve, so boosts cannot clip. A fixed gain, never compression.";
    c_.text(about, {r.left, y, r.right - 6, y + 52}, pal_->text2, 12, gfx::Left, false, true);
    y += c_.textHeight(about, 12, r.right - r.left - 6) + 9;
    toggle({WorstCase}, gfx::box(r.left, y, r.right - r.left, 24), L"Worst-case headroom", s_.worstCase != 0, s_.autoGain != 0);
    y += 25;
    const std::wstring worst = L"Also covers rare peaks that overshoot the curve.";
    if (y + 18 < r.bottom - (host_.volumeLimit() >= 0 ? 94 : 0)) c_.text(worst, {r.left, y, r.right, y + 34}, s_.autoGain ? pal_->text2 : pal_->text3, 12, gfx::Left, false, true);

    // Meter and state, anchored to the bottom
    y = r.bottom - 58;
    if (y < r.top + 170) return;
    if (const double limit = host_.volumeLimit(); limit >= 0) {
        c_.text(L"Volume limit", gfx::box(r.left, y - 36, 120, 28), pal_->text, 13, gfx::Left, true);
        const gfx::Rect f = gfx::box(r.right - 104, y - 36, 104, 28);
        c_.fill(f, pal_->control, 4);
        field({VolumeLimit}, f, preset::format(std::round(limit), 0), L"%", true, 13);
    }
    const std::wstring number = !playing_ ? L"no audio" : clipped_ ? L"clipped" : meterHold_ <= -99 ? L"silent" : fixed(meterHold_, 1) + L" dBFS";
    c_.text(L"Output", gfx::box(r.left, y, 90, 18), pal_->text, 13, gfx::Left, true);
    c_.text(number, gfx::box(r.right - 130, y, 130, 18), clipped_ ? pal_->danger : pal_->text2, 12, gfx::Right);
    const gfx::Rect bar = gfx::box(r.left, y + 23, r.right - r.left, 6);
    c_.fill(bar, pal_->control, 3);
    auto place = [&](float db) { return bar.left + (std::clamp(db, -60.0f, 0.0f) + 60) / 60 * (bar.right - bar.left); };
    if (playing_ && meter_ > -60) c_.fill({bar.left, bar.top, std::max(place(meter_), bar.left + 6), bar.bottom}, clipped_ ? pal_->danger : pal_->accent, 3);
    mark({ClipLamp}, gfx::box(r.left, y, r.right - r.left, 32));
    std::wstring state = !s_.power ? L"Off: the sound passes through untouched"
                         : shown_.bypass ? host_.flatText()
                                         : preset::format(rate_ / 1000, 1) + L" kHz, 64-bit processing, " +
                                               (host_.addedDelay() > 0 ? L"about " + preset::format(std::round(host_.addedDelay()), 0) + L" ms delay" : std::wstring(L"no added delay"));
    c_.text(state, gfx::box(r.left, y + 38, r.right - r.left, 18), pal_->text2, 12);
}

// ---------------------------------------------------------------------------
// Mouse and keyboard

EqView::Spot EqView::hit(gfx::Point p) const {
    for (auto it = areas_.rbegin(); it != areas_.rend(); ++it)
        if (gfx::contains(it->rect, p)) return it->spot;
    return {};
}

gfx::Rect EqView::areaOf(Spot s) const {
    for (const Area& a : areas_)
        if (a.spot == s) return a.rect;
    return {};
}

void EqView::press(Spot s, gfx::Point p, bool fromKeyboard) {
    if (s.row >= 0 && s.kind != BandRemove) selected_ = s.row;
    focus_ = s.kind == Graph || s.kind == Node ? Spot{} : s;
    const gfx::Rect r = areaOf(s);
    const POINT below = screenPoint(r.left, r.bottom + 4);
    switch (s.kind) {
    case Power:
        s_.power = !s_.power;
        changed();
        break;
    case Device: host_.deviceMenu(below); break;
    case Preset: presetMenu(below); break;
    case Save:
        if (!presetEdited()) break;
        if (host_.presetName() == preset::kFlat || host_.presetName().empty() || !presetKnown_) beginEdit({PresetNameField});
        else savePreset(host_.presetName());
        break;
    case More: host_.moreMenu(screenPoint(r.right, r.bottom + 4)); break;
    case Notice: host_.noticeClicked(); break;
    case SpectrumSwitch: {
        showSpectrum_ = !showSpectrum_;
        const DWORD on = showSpectrum_;
        if (host_.keepsChoices()) RegSetKeyValueW(HKEY_CURRENT_USER, kUserKey, L"Spectrum", REG_DWORD, &on, sizeof on);
        repaint();
        break;
    }
    case Graph:
        selected_ = -1;
        repaint();
        break;
    case Node:
        dragging_ = true;
        dragMoved_ = false;
        dragAt_ = p;
        dragFreq_ = std::log(s_.bands[s.row].freq);
        dragValue_ = handleDb(s_.bands[s.row]);
        SetCapture(hwnd_);
        repaint();
        break;
    case BandSwitch:
        remember();
        s_.bands[s.row].on = !s_.bands[s.row].on;
        changed();
        break;
    case CellType: typeMenu(s.row, below); break;
    case CellFreq: case CellGain: case CellQ: case CellBw: case VolumeLimit: beginEdit(s); break;
    case Preamp:
        if (!s_.autoGain) beginEdit(s);
        break;
    case BandRemove: removeBand(s.row); break;
    case AddBand: {
        remember();
        const int i = addBand(1000, 0);
        if (i < 0) break;
        changed();
        UpdateWindow(hwnd_);
        if (fromKeyboard) setFocus({CellType, i});
        else beginEdit({CellFreq, i});
        break;
    }
    case AutoGain:
        remember();
        // Leaving automatic mode keeps the level where it is.
        if (s_.autoGain) s_.preamp = shown_.gainDb;
        s_.autoGain = !s_.autoGain;
        changed();
        break;
    case WorstCase:
        remember();
        s_.worstCase = !s_.worstCase;
        changed();
        break;
    case ClipLamp:
        clipped_ = false;
        repaint();
        break;
    default: break;
    }
}

void EqView::drag(gfx::Point p) {
    if (selected_ < 0) return;
    if (!dragMoved_) {
        if (std::fabs(p.x - dragAt_.x) + std::fabs(p.y - dragAt_.y) < 2) return;
        dragMoved_ = true;
        remember();
        host_.editing(true);
    }
    const bool fine = down(VK_SHIFT);
    const double k = fine ? 0.1 : 1.0;
    dragFreq_ += k * (p.x - dragAt_.x) * std::log(kAxisHigh / kAxisLow) / (plot_.right - plot_.left);
    dragValue_ -= k * (p.y - dragAt_.y) * 2 * range_ / (plot_.bottom - plot_.top);
    dragFreq_ = std::clamp(dragFreq_, std::log(kAxisLow), std::log(kAxisHigh));
    dragValue_ = std::clamp(dragValue_, -range_, range_);
    dragAt_ = p;
    eq::Band& b = s_.bands[selected_];
    b.freq = roundDigits(std::exp(dragFreq_), fine ? 5 : 3);
    if (eq::hasGain(b.type)) b.gain = eq::quantize(dragValue_, fine ? 100 : 10);
    else if (b.type == eq::LowPass || b.type == eq::HighPass) b.q = eq::quantize(std::pow(10.0, dragValue_ / 20), fine ? 1000 : 100);
    changed();
}

void EqView::release() {
    if (!dragging_) return;
    dragging_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (dragMoved_) host_.editing(false);
    repaint();
}

void EqView::wheel(int delta, gfx::Point p) {
    if (edit_) {
        stepEdit(delta / 120.0);
        return;
    }
    const Spot s = hit(p);
    if (s.kind == Graph || s.kind == Node) {
        const int i = s.kind == Node ? s.row : selected_;
        if (i < 0) return;
        if (GetTickCount64() - lastWheel_ > 700) remember();
        lastWheel_ = GetTickCount64();
        eq::Band& b = s_.bands[i];
        const bool fine = down(VK_SHIFT);
        const double next = b.q * std::pow(fine ? 1.01 : 1.1, delta / 120.0), grid = fine || next < 0.1 ? 1000 : 100;
        b.q = eq::quantize(next, grid);
        changed();
    } else {
        scroll_ -= std::round(delta / 120.0f);
        repaint();
    }
}

std::vector<EqView::Spot> EqView::focusOrder() const {
    std::vector<Spot> v{{Power}};
    if (host_.hasDevices()) v.push_back({Device});
    v.push_back({Preset});
    if (presetEdited()) v.push_back({Save});
    if (host_.hasDevices()) v.push_back({More});
    v.push_back({SpectrumSwitch});
    for (int i = 0; i < static_cast<int>(s_.bandCount); ++i) {
        v.push_back({CellType, i});
        v.push_back({CellFreq, i});
        if (eq::hasGain(s_.bands[i].type)) v.push_back({CellGain, i});
        v.push_back({CellQ, i});
    }
    if (s_.bandCount < eq::kMaxBands) v.push_back({AddBand});
    if (!s_.autoGain) v.push_back({Preamp});
    v.push_back({AutoGain});
    if (s_.autoGain) v.push_back({WorstCase});
    if (host_.volumeLimit() >= 0) v.push_back({VolumeLimit});
    return v;
}

void EqView::showRow(int row) {
    if (row < scroll_) scroll_ = static_cast<float>(row);
    if (row >= scroll_ + visibleRows_) scroll_ = static_cast<float>(row - visibleRows_ + 1);
}

void EqView::setFocus(Spot s) {
    focus_ = s;
    keyboardFocus_ = true;
    if (s.row >= 0) {
        selected_ = s.row;
        showRow(s.row);
    }
    if (s.kind == AddBand) showRow(static_cast<int>(s_.bandCount));
    ::SetFocus(hwnd_);
    repaint();
    UpdateWindow(hwnd_);  // brings areas_ up to date for the edit box
    if (s.kind == CellFreq || s.kind == CellGain || s.kind == CellQ || s.kind == Preamp) beginEdit(s);
}

void EqView::moveFocus(int direction) {
    const auto order = focusOrder();
    auto it = std::find(order.begin(), order.end(), focus_);
    const int n = static_cast<int>(order.size());
    int i = it == order.end() ? (direction > 0 ? 0 : n - 1) : (static_cast<int>(it - order.begin()) + direction + n) % n;
    setFocus(order[i]);
}

bool EqView::key(WPARAM vk) {
    const bool ctrl = down(VK_CONTROL), shift = down(VK_SHIFT);
    if (ctrl && vk == 'Z') return undo(shift), true;
    if (ctrl && vk == 'Y') return undo(true), true;
    if (ctrl && vk == 'S') return press({Save}, {}, true), true;
    if (ctrl || down(VK_MENU)) return false;
    if (vk == VK_TAB) return moveFocus(shift ? -1 : 1), true;
    if (focus_.kind == CellType && focus_.row >= 0 && focus_.row < static_cast<int>(s_.bandCount)) {
        const uint32_t t = s_.bands[focus_.row].type;
        if (vk == VK_DOWN || vk == VK_UP) return setType(focus_.row, (t + (vk == VK_DOWN ? 1 : eq::TypeCount - 1)) % eq::TypeCount), true;
        if (vk >= 'A' && vk <= 'Z') {
            for (uint32_t i = 1; i <= eq::TypeCount; ++i) {
                const uint32_t n = (t + i) % eq::TypeCount;
                if (towupper(preset::typeName(n)[0]) == static_cast<wint_t>(vk)) return setType(focus_.row, n), true;
            }
        }
    }
    if ((vk == VK_RETURN || vk == VK_SPACE) && focus_.kind != None && keyboardFocus_) return press(focus_, {}, true), true;
    if (vk == VK_DELETE && selected_ >= 0) return removeBand(selected_), true;
    return false;
}

// ---------------------------------------------------------------------------
// Editing values in place

std::wstring EqView::valueText(Spot s) const {
    if (s.kind == Preamp) return preset::format(s_.preamp, 3);
    if (s.kind == VolumeLimit) return preset::format(std::round(host_.volumeLimit()), 0);
    if (s.kind == PresetNameField) return host_.presetName() == preset::kFlat ? L"" : host_.presetName();
    const eq::Band& b = s_.bands[s.row];
    switch (s.kind) {
    case CellFreq: return preset::format(b.freq, 3);
    case CellGain: return preset::format(b.gain, 3);
    case CellQ: return preset::format(b.q, 4);
    case CellBw: return preset::format(eq::bandwidthFromQ(b.q), 2);
    default: return {};
    }
}

double* EqView::valueOf(Spot s) {
    if (s.kind == Preamp) return &s_.preamp;
    if (s.kind == VolumeLimit) return &limit_;
    if (s.row < 0 || s.row >= static_cast<int>(s_.bandCount)) return nullptr;
    eq::Band& b = s_.bands[s.row];
    return s.kind == CellFreq ? &b.freq : s.kind == CellGain ? &b.gain : s.kind == CellQ || s.kind == CellBw ? &b.q : nullptr;
}

void EqView::beginEdit(Spot s) {
    if (edit_) endEdit(true);
    const bool name = s.kind == PresetNameField;
    const gfx::Rect r = areaOf(name ? Spot{Preset} : s);
    if (r.right <= r.left) return;
    editing_ = s;
    focus_ = name ? Spot{Preset} : s;
    if (s.row >= 0) selected_ = s.row;
    const float size = s.kind == Preamp ? 15.0f : 13.0f;
    if (editFont_) DeleteObject(editFont_);
    editFont_ = CreateFontW(-static_cast<int>(std::lround(size * scale_)), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HDC dc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(dc, editFont_);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(hwnd_, dc);
    const int left = static_cast<int>((r.left + (name ? 10 : 4)) * scale_), right = static_cast<int>((r.right - 8) * scale_);
    const int mid = static_cast<int>((r.top + r.bottom) / 2 * scale_);
    edit_ = CreateWindowExW(0, L"EDIT", (name ? valueText(s) : valueText(s)).c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | (name ? ES_LEFT : ES_RIGHT), left, mid - tm.tmHeight / 2,
                            right - left, tm.tmHeight, hwnd_, nullptr, module(), nullptr);
    if (!edit_) {
        editing_ = {};
        return;
    }
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
    SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SendMessageW(edit_, EM_LIMITTEXT, name ? 60 : 24, 0);
    if (name) SendMessageW(edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Name for this preset"));
    SetWindowSubclass(edit_, editProc, 1, reinterpret_cast<DWORD_PTR>(this));
    ::SetFocus(edit_);
    SendMessageW(edit_, EM_SETSEL, 0, -1);
    repaint();
}

bool EqView::endEdit(bool commit) {
    if (!edit_ || closingEdit_) return true;
    closingEdit_ = true;
    wchar_t buffer[80] = {};
    GetWindowTextW(edit_, buffer, 80);
    const Spot s = editing_;
    HWND old = edit_;
    edit_ = nullptr;
    editing_ = {};
    const bool hadFocus = GetFocus() == old;
    DestroyWindow(old);
    if (hadFocus) ::SetFocus(hwnd_);
    closingEdit_ = false;
    repaint();
    if (!commit) return true;
    if (s.kind == PresetNameField) {
        const std::wstring name = preset::cleanName(buffer);
        if (name.empty()) return false;
        if (preset::exists(name) && name != host_.presetName() &&
            MessageBoxW(hwnd_, (L"Replace the preset \"" + name + L"\"?").c_str(), L"PlainEQ", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return false;
        savePreset(name);
        return true;
    }
    if (valueText(s) == buffer) return true;
    double v;
    double* target = valueOf(s);
    if (!target || !preset::parseNumber(buffer, v) || (s.kind == CellBw && v <= 0)) {
        MessageBeep(MB_ICONWARNING);
        return false;
    }
    if (s.kind == VolumeLimit) {
        host_.setVolumeLimit(std::clamp(v, 0.0, 100.0));
        return true;
    }
    remember();
    *target = s.kind == CellBw ? eq::qFromBandwidth(v) : v;
    changed();
    return true;
}

// Arrow keys and the wheel while a value is open: Shift makes the step ten times larger, Ctrl ten times smaller.
void EqView::stepEdit(double direction) {
    double* v = valueOf(editing_);
    if (!edit_ || !v) return;
    wchar_t buffer[80] = {};
    GetWindowTextW(edit_, buffer, 80);
    double now;
    if (!preset::parseNumber(buffer, now)) return;
    const double k = direction * (down(VK_SHIFT) ? 10 : down(VK_CONTROL) ? 0.1 : 1);
    if (editing_.kind == VolumeLimit) {
        host_.setVolumeLimit(std::clamp(now + (k > 0 ? 1 : -1), 0.0, 100.0));
        SetWindowTextW(edit_, valueText(editing_).c_str());
        SendMessageW(edit_, EM_SETSEL, 0, -1);
        return;
    }
    if (GetTickCount64() - lastWheel_ > 700) remember();
    lastWheel_ = GetTickCount64();
    if (editing_.kind == CellBw) *v = eq::qFromBandwidth(std::max(0.01, now + 0.05 * k));
    else *v = now + k * (editing_.kind == CellFreq ? 1.0 : editing_.kind == CellQ ? 0.01 : 0.1);
    changed();
    SetWindowTextW(edit_, valueText(editing_).c_str());
    SendMessageW(edit_, EM_SETSEL, 0, -1);
}

LRESULT CALLBACK EqView::editProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    auto* self = reinterpret_cast<EqView*>(data);
    switch (m) {
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DefSubclassProc(h, m, w, l);
    case WM_KEYDOWN:
        if (w == VK_RETURN) return self->endEdit(true), 0;
        if (w == VK_ESCAPE) return self->endEdit(false), 0;
        if (w == VK_TAB) {
            const int d = down(VK_SHIFT) ? -1 : 1;
            self->endEdit(true);
            self->moveFocus(d);
            return 0;
        }
        if (w == VK_UP) return self->stepEdit(1), 0;
        if (w == VK_DOWN) return self->stepEdit(-1), 0;
        if (w == 'A' && down(VK_CONTROL)) return SendMessageW(h, EM_SETSEL, 0, -1), 0;
        break;
    case WM_CHAR:
        if (w == L'\r' || w == L'\t' || w == 27) return 0;  // no beep
        break;
    case WM_MOUSEWHEEL: return self->stepEdit(GET_WHEEL_DELTA_WPARAM(w) / 120.0), 0;
    case WM_KILLFOCUS: {
        const LRESULT r = DefSubclassProc(h, m, w, l);
        if (self->edit_ == h) self->endEdit(true);
        return r;
    }
    case WM_NCDESTROY: RemoveWindowSubclass(h, editProc, id); break;
    }
    return DefSubclassProc(h, m, w, l);
}

// ---------------------------------------------------------------------------
// Menus

void EqView::typeMenu(int row, POINT at) {
    HMENU menu = CreatePopupMenu();
    for (uint32_t t = 0; t < eq::TypeCount; ++t) AppendMenuW(menu, MF_STRING | (s_.bands[row].type == t ? MF_CHECKED : 0), t + 1, preset::typeName(t));
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, at.x, at.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (r > 0) setType(row, static_cast<uint32_t>(r - 1));
}

void EqView::bandMenu(int row, POINT at) {
    HMENU menu = CreatePopupMenu();
    for (uint32_t t = 0; t < eq::TypeCount; ++t) AppendMenuW(menu, MF_STRING | (s_.bands[row].type == t ? MF_CHECKED : 0), t + 1, preset::typeName(t));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 100, s_.bands[row].on ? L"Turn band off" : L"Turn band on");
    AppendMenuW(menu, MF_STRING, 101, L"Remove band\tDel");
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (r == 100) press({BandSwitch, row}, {});
    else if (r == 101) removeBand(row);
    else if (r > 0) setType(row, static_cast<uint32_t>(r - 1));
}

void EqView::presetMenu(POINT at) {
    const auto names = preset::list();
    const std::wstring current = host_.presetName();
    const bool own = current != preset::kFlat && preset::exists(current);
    HMENU menu = CreatePopupMenu();
    auto escape = [](std::wstring s) {
        for (size_t i = 0; (i = s.find(L'&', i)) != std::wstring::npos; i += 2) s.insert(i, 1, L'&');
        return s;
    };
    AppendMenuW(menu, MF_STRING | (current == preset::kFlat ? MF_CHECKED : 0), 1, preset::kFlat);
    for (size_t i = 0; i < names.size(); ++i) AppendMenuW(menu, MF_STRING | (names[i] == current ? MF_CHECKED : 0), 1000 + i, escape(names[i]).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (own && presetEdited() ? 0 : MF_GRAYED), 2, L"Save\tCtrl+S");
    AppendMenuW(menu, MF_STRING, 3, L"Save as\u2026");
    AppendMenuW(menu, MF_STRING | (own ? 0 : MF_GRAYED), 4, own ? (L"Delete \"" + escape(current) + L"\"").c_str() : L"Delete");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 5, L"Open presets folder");
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, at.x, at.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (r == 1) applyPreset(preset::kFlat);
    else if (r == 2) savePreset(current);
    else if (r == 3) beginEdit({PresetNameField});
    else if (r == 4) {
        preset::remove(current);  // to the recycle bin; the curve in use stays as it is
        reload();
    } else if (r == 5) {
        ShellExecuteW(hwnd_, L"open", preset::folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (r >= 1000) {
        applyPreset(names[r - 1000]);
    }
}
