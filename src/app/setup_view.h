// "How should PlainEQ work?" - shown on first start and from the menu.
#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "../ui/gfx.h"
#include "devices.h"

class SetupView {
public:
    struct Choice {
        bool route = true;           // without installing (app/route.h), otherwise inside Windows' audio engine
        bool cable = false;          // route, with VB-CABLE as the spare output
        std::wstring listen, spare;  // for route
        bool autostart = true;
    };
    // done(chosen): the page can be closed; null if nothing was chosen.
    SetupView(bool firstTime, bool update, Choice now, std::function<void(const Choice*)> done) : first_(firstTime), update_(update), choice_(std::move(now)), inUse_(firstTime || !choice_.route ? L"" : choice_.listen), done_(std::move(done)) {}
    ~SetupView();
    SetupView(const SetupView&) = delete;
    SetupView& operator=(const SetupView&) = delete;
    bool create(HWND parent, RECT position, float scale);
    HWND hwnd() const { return hwnd_; }
    void setScale(float s) { scale_ = s; InvalidateRect(hwnd_, nullptr, FALSE); }
    void devicesChanged();
    bool busy() const { return process_ != nullptr; }

private:
    struct Row { Device device; bool checked; bool attached; };
    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void load(bool keepChecks);
    void pickOutputs();
    void paint(HDC dc = nullptr);
    void click(int id);
    void chooseFrom(bool spare, int id);
    void chooseFolder();
    bool pluginChanges() const;
    POINT below(int id) const;  // on the screen, for a menu
    void apply();
    void poll();
    void finish(bool chosen);
    const Device* find(const std::wstring& guid) const;
    const Device* cable() const;  // null if VB-CABLE is not installed
    float way(int id, float x, float y, float width, const std::wstring& title, const std::wstring& tag, const std::wstring& about, bool on, bool enabled, bool brief);
    void checkbox(int id, gfx::Rect r, const std::wstring& title, const std::wstring& note, bool on);
    void picker(int id, gfx::Rect r, const std::wstring& title, const std::wstring& note, const std::wstring& value);
    float button(int id, float right, float y, const std::wstring& text, bool primary);

    bool first_, update_;
    Choice choice_;
    std::wstring inUse_;  // the output listened on while the detour is active; Windows reports the spare one
    std::function<void(const Choice*)> done_;
    HWND hwnd_ = nullptr;
    float scale_ = 1;
    gfx::Canvas c_;
    const gfx::Palette* pal_ = nullptr;
    std::vector<Row> rows_;
    bool plugin_ = false, changed_ = false;
    std::wstring folder_;  // for the plugin
    std::vector<std::pair<int, gfx::Rect>> areas_;
    int hover_ = -1, focus_ = -1;
    bool keyboard_ = false;
    std::wstring message_;
    HANDLE process_ = nullptr;
};
