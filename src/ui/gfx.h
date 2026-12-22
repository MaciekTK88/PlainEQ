// Small Direct2D helper shared by all PlainEQ windows. Coordinates are in 96-dpi units.
#pragma once

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <map>
#include <string>
#include <tuple>

namespace gfx {

using Microsoft::WRL::ComPtr;
using Color = D2D1_COLOR_F;
using Rect = D2D1_RECT_F;
using Point = D2D1_POINT_2F;

inline Color rgb(uint32_t hex, float a = 1.0f) { return D2D1::ColorF(hex, a); }
inline Color fade(Color c, float a) { c.a *= a; return c; }
inline Rect box(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
inline Rect inset(Rect r, float d) { return {r.left + d, r.top + d, r.right - d, r.bottom - d}; }
inline bool contains(const Rect& r, Point p) { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; }

struct Palette {
    Color back, surface, control, hover, line, lineStrong, text, text2, text3, accent, onAccent, danger;
    Color bands[8];
};

inline const Palette& palette(bool dark) {
    static const Palette d{rgb(0x16181C), rgb(0x1D2025), rgb(0x272B32), rgb(0x323741), rgb(0x282C33), rgb(0x454C58),
                           rgb(0xECEEF1), rgb(0xA3AAB5), rgb(0x767E8B), rgb(0x45BFAE), rgb(0x08211D), rgb(0xF26161),
                           {rgb(0xF27F94), rgb(0xEFA160), rgb(0xE0C552), rgb(0x90CB6E), rgb(0x50C5B2), rgb(0x5DAFEF), rgb(0x9298F5), rgb(0xCB8BE8)}};
    static const Palette l{rgb(0xF3F4F6), rgb(0xFFFFFF), rgb(0xE8EAEE), rgb(0xDCDFE5), rgb(0xE4E6EB), rgb(0xB9BFC9),
                           rgb(0x1B1E23), rgb(0x565D6A), rgb(0x7D8593), rgb(0x0C8577), rgb(0xFFFFFF), rgb(0xC9302F),
                           {rgb(0xCF3F5C), rgb(0xC26A1A), rgb(0x9A7D00), rgb(0x4C8F28), rgb(0x0E8C79), rgb(0x1F78C4), rgb(0x565DD6), rgb(0x9A49BE)}};
    return dark ? d : l;
}

inline bool systemUsesDark() {
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

enum Align { Left, Center, Right };

class Canvas {
public:
    // False if Direct2D is unavailable or the window has no area.
    // With a dc the window is drawn into that instead of onto the screen.
    bool begin(HWND hwnd, float scale, HDC dc = nullptr) {
        if (!factory_) {
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(write_.GetAddressOf())))) return false;
        }
        RECT c;
        GetClientRect(hwnd, &c);
        const D2D1_SIZE_U size{static_cast<UINT32>(c.right), static_cast<UINT32>(c.bottom)};
        if (!size.width || !size.height) return false;
        if (dc) {
            ComPtr<ID2D1DCRenderTarget> print;
            const auto how = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (FAILED(factory_->CreateDCRenderTarget(&how, &print)) || FAILED(print->BindDC(dc, &c))) return false;
            target_ = print;
            window_.Reset();
            target_->CreateSolidColorBrush(rgb(0), brush_.ReleaseAndGetAddressOf());
        } else if (!window_) {
            if (FAILED(factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(hwnd, size), &window_))) return false;
            target_ = window_;
            target_->CreateSolidColorBrush(rgb(0), brush_.ReleaseAndGetAddressOf());
        } else if (window_->GetPixelSize().width != size.width || window_->GetPixelSize().height != size.height) {
            window_->Resize(size);
        }
        target_->SetDpi(96.0f * scale, 96.0f * scale);
        target_->BeginDraw();
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        return true;
    }
    void end() {
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET || !window_) {
            window_.Reset();
            target_.Reset();
            brush_.Reset();
        }
    }

    ID2D1Factory* factory() { return factory_.Get(); }
    void clear(Color c) { target_->Clear(c); }
    void fill(Rect r, Color c, float radius = 0) {
        brush_->SetColor(c);
        if (radius > 0) target_->FillRoundedRectangle({r, radius, radius}, brush_.Get());
        else target_->FillRectangle(r, brush_.Get());
    }
    void frame(Rect r, Color c, float radius = 0, float width = 1) {
        brush_->SetColor(c);
        r = inset(r, width / 2);
        target_->DrawRoundedRectangle({r, radius, radius}, brush_.Get(), width);
    }
    void line(float x0, float y0, float x1, float y1, Color c, float width = 1, ID2D1StrokeStyle* style = nullptr) {
        brush_->SetColor(c);
        target_->DrawLine({x0, y0}, {x1, y1}, brush_.Get(), width, style);
    }
    void circle(Point p, float r, Color c) {
        brush_->SetColor(c);
        target_->FillEllipse({p, r, r}, brush_.Get());
    }
    void ring(Point p, float r, Color c, float width) {
        brush_->SetColor(c);
        target_->DrawEllipse({p, r, r}, brush_.Get(), width);
    }
    void path(ID2D1Geometry* g, Color c, float width) {
        brush_->SetColor(c);
        target_->DrawGeometry(g, brush_.Get(), width, round());
    }
    void area(ID2D1Geometry* g, Color c) {
        brush_->SetColor(c);
        target_->FillGeometry(g, brush_.Get());
    }
    void clip(Rect r) { target_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE); }
    void unclip() { target_->PopAxisAlignedClip(); }

    void text(const std::wstring& s, Rect r, Color c, float size = 13, Align align = Left, bool bold = false, bool wrap = false) {
        brush_->SetColor(c);
        target_->DrawText(s.c_str(), static_cast<UINT32>(s.size()), format(size, align, bold, wrap), r, brush_.Get(),
                          wrap ? D2D1_DRAW_TEXT_OPTIONS_NONE : D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    float textWidth(const std::wstring& s, float size, bool bold = false) { return measure(s, size, bold, 10000, false).widthIncludingTrailingWhitespace; }
    float textHeight(const std::wstring& s, float size, float width, bool bold = false) { return measure(s, size, bold, width, true).height; }

    void chevron(Point p, Color c) {
        line(p.x - 4, p.y - 2, p.x, p.y + 2, c, 1.5f, round());
        line(p.x, p.y + 2, p.x + 4, p.y - 2, c, 1.5f, round());
    }
    ID2D1StrokeStyle* round() {
        if (!round_) factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round_);
        return round_.Get();
    }
    ID2D1StrokeStyle* dashed() {
        const float dashes[] = {4, 4};
        if (!dashed_) factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10, D2D1_DASH_STYLE_CUSTOM), dashes, 2, &dashed_);
        return dashed_.Get();
    }

private:
    IDWriteTextFormat* format(float size, Align align, bool bold, bool wrap) {
        auto& f = formats_[{size, align, bold, wrap}];
        if (!f) {
            write_->CreateTextFormat(L"Segoe UI", nullptr, bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &f);
            f->SetTextAlignment(align == Left ? DWRITE_TEXT_ALIGNMENT_LEADING : align == Right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER);
            f->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            if (!wrap) {
                ComPtr<IDWriteInlineObject> dots;
                write_->CreateEllipsisTrimmingSign(f.Get(), &dots);
                const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                f->SetTrimming(&trim, dots.Get());
            }
        }
        return f.Get();
    }
    DWRITE_TEXT_METRICS measure(const std::wstring& s, float size, bool bold, float width, bool wrap) {
        DWRITE_TEXT_METRICS m{};
        ComPtr<IDWriteTextLayout> layout;
        if (write_ && SUCCEEDED(write_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format(size, Left, bold, wrap), width, 10000, &layout))) layout->GetMetrics(&m);
        return m;
    }

    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> write_;
    ComPtr<ID2D1HwndRenderTarget> window_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> round_, dashed_;
    std::map<std::tuple<float, Align, bool, bool>, ComPtr<IDWriteTextFormat>> formats_;
};

}  // namespace gfx
