// The equalizer window content: curve, band table, preamp and presets.
// Used as it is by the desktop app and by the VST3 plugin.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

#include "../core/eq.h"
#include "../core/spectrum.h"
#include "gfx.h"

struct Level {
    bool playing = false;
    float peak = 0;  // highest sample since the last call, linear
};

// What the view needs from its surroundings.
struct ViewHost {
    virtual ~ViewHost() = default;
    virtual eq::Settings load() = 0;
    virtual void store(const eq::Settings& s) = 0;
    virtual uint32_t revision() = 0;  // changes with every store(), whoever made it
    virtual void editing(bool /*active*/) {}
    virtual double sampleRate() = 0;
    virtual Level level() = 0;
    virtual const eq::SoundTap* sound() { return nullptr; }  // for the spectrum; valid until the next message
    virtual bool keepsChoices() { return true; }             // how the window looks is remembered
    virtual std::wstring presetName() = 0;
    virtual void setPresetName(const std::wstring& name) = 0;
    virtual bool dark() { return gfx::systemUsesDark(); }
    // Desktop app only
    virtual bool hasDevices() { return false; }
    virtual std::wstring deviceName() { return {}; }
    virtual void deviceMenu(POINT) {}
    virtual void moreMenu(POINT) {}
    virtual std::wstring notice() { return {}; }
    virtual std::wstring noticeButton() { return {}; }
    virtual void noticeClicked() {}
    virtual double addedDelay() { return 0; }  // milliseconds
    virtual std::wstring flatText() { return L"Flat: every bit passes through unchanged"; }
    virtual double volumeLimit() { return -1; }  // percent; negative: not shown
    virtual void setVolumeLimit(double) {}
};

class EqView {
public:
    static constexpr int kMinWidth = 900, kMinHeight = 560, kWidth = 1020, kHeight = 740;

    explicit EqView(ViewHost& host) : host_(host) {}
    ~EqView();
    EqView(const EqView&) = delete;
    EqView& operator=(const EqView&) = delete;

    bool create(HWND parent, RECT position, float scale);
    HWND hwnd() const { return hwnd_; }
    void setScale(float scale);
    void reload();          // settings, device or theme may have changed
    void applyPreset(const std::wstring& name);

private:
    enum Kind {
        None, Power, Device, Preset, Save, More, Notice, Graph, Node, BandSwitch, CellType, CellFreq, CellGain, CellQ, CellBw,
        BandRemove, AddBand, Preamp, AutoGain, WorstCase, VolumeLimit, PresetNameField, ClipLamp, SpectrumSwitch
    };
    struct Spot {
        Kind kind = None;
        int row = -1;
        bool operator==(const Spot&) const = default;
    };
    struct Area { Spot spot; gfx::Rect rect; };

    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK editProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT handle(UINT, WPARAM, LPARAM);

    void paint(HDC dc = nullptr);
    void paintHeader(float w);
    void paintGraph(gfx::Rect r);
    void paintTable(gfx::Rect r);
    void paintSide(gfx::Rect r);
    void dropdown(Spot spot, gfx::Rect r, const std::wstring& text, const std::wstring& note, bool enabled = true);
    void field(Spot spot, gfx::Rect r, const std::wstring& value, const std::wstring& unit, bool enabled, float size = 13);
    void toggle(Spot spot, gfx::Rect r, const std::wstring& label, bool on, bool enabled);
    void focusRing(Spot spot, gfx::Rect r, float radius);
    gfx::Rect mark(Spot spot, gfx::Rect r) { areas_.push_back({spot, r}); return r; }

    Spot hit(gfx::Point p) const;
    gfx::Rect areaOf(Spot s) const;
    void press(Spot s, gfx::Point p, bool fromKeyboard = false);
    void drag(gfx::Point p);
    void release();
    void wheel(int delta, gfx::Point p);
    bool key(WPARAM vk);
    void moveFocus(int direction);
    std::vector<Spot> focusOrder() const;
    void setFocus(Spot s);
    void showRow(int row);

    void typeMenu(int row, POINT at);
    void bandMenu(int row, POINT at);
    void presetMenu(POINT at);
    void savePreset(const std::wstring& name);
    bool presetEdited() const;

    void beginEdit(Spot s);
    bool endEdit(bool commit);
    void stepEdit(double direction);
    std::wstring valueText(Spot s) const;
    double* valueOf(Spot s);

    void remember();
    void undo(bool redo);
    void changed();                 // s_ was modified here: publish and repaint
    void recompute();
    int addBand(double freq, double gain);
    void removeBand(int row);
    void setType(int row, uint32_t type);
    void repaint() { InvalidateRect(hwnd_, nullptr, FALSE); }
    POINT screenPoint(float x, float y) const;
    void tick();

    float xOf(double freq) const;
    float yOf(double db) const;
    double freqAt(float x) const;
    double dbAt(float y) const;
    double handleDb(const eq::Band& b) const;
    gfx::Color bandColor(int row) const { return pal_->bands[row % 8]; }

    ViewHost& host_;
    HWND hwnd_ = nullptr, edit_ = nullptr;
    HFONT editFont_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    float scale_ = 1;
    gfx::Canvas c_;
    const gfx::Palette* pal_ = &gfx::palette(true);
    std::vector<Area> areas_;

    eq::Settings s_;
    eq::Program shown_;             // built as if power were on, for drawing and the preamp display
    std::vector<eq::Biquad> each_;  // one per band
    eq::Settings presetContent_;
    bool presetKnown_ = false;
    uint32_t revision_ = 0;
    double rate_ = 0;
    std::vector<eq::Settings> undo_, redo_;

    Spot hover_, focus_, editing_;
    bool keyboardFocus_ = false, closingEdit_ = false;
    int selected_ = -1;
    float scroll_ = 0;
    int visibleRows_ = 0;

    bool dragging_ = false, dragMoved_ = false;
    gfx::Point dragAt_{};
    double dragFreq_ = 0, dragValue_ = 0, limit_ = 0;

    gfx::Rect plot_{};
    double range_ = 12;
    float meter_ = -100;            // dB, with fall-back
    float meterHold_ = -100;
    bool playing_ = false, clipped_ = false;
    int notPlaying_ = 0;
    uint64_t lastWheel_ = 0;
    eq::Spectrum spectrum_;
    bool showSpectrum_ = true;
    uint64_t lastTick_ = 0;
};
