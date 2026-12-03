// The launcher's look (theme.h).
#include "launcher/theme.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <memory>
#include <string>

#include <dwmapi.h>
#include <uxtheme.h>

// GDI+'s headers use min and max unqualified, which NOMINMAX takes away.
namespace Gdiplus
{
    using std::max;
    using std::min;
}
#include <objidl.h>
#include <gdiplus.h>

namespace launcher::theme
{
    namespace
    {
        Palette Light()
        {
            Palette c{};
            c.background = RGB(0xEA, 0xF0, 0xF7);
            c.caption = RGB(0xDC, 0xE6, 0xF2);
            c.band = RGB(0xDC, 0xE5, 0xF0);
            c.card = RGB(0xF8, 0xFB, 0xFF);
            c.cardEdge = RGB(0xB6, 0xC6, 0xD9);
            c.line = RGB(0xBD, 0xCC, 0xDE);
            c.heading = RGB(0x14, 0x1D, 0x29);
            c.text = RGB(0x18, 0x22, 0x30);
            c.muted = RGB(0x4D, 0x5E, 0x74);
            c.faint = RGB(0x95, 0xA3, 0xB5);
            c.button = RGB(0xF4, 0xF8, 0xFC);
            c.buttonTop = RGB(0xFF, 0xFF, 0xFF);
            c.buttonBottom = RGB(0xE2, 0xEC, 0xF7);
            c.buttonHot = RGB(0xFA, 0xFC, 0xFF);
            c.buttonHotTop = RGB(0xFF, 0xFF, 0xFF);
            c.buttonHotBottom = RGB(0xEC, 0xF3, 0xFB);
            c.buttonPressed = RGB(0xD8, 0xE4, 0xF2);
            c.buttonPressedTop = RGB(0xD5, 0xE1, 0xEF);
            c.buttonPressedBottom = RGB(0xE6, 0xEE, 0xF8);
            c.buttonText = c.text;
            c.primary = RGB(0x1F, 0x6A, 0xD0);
            c.primaryTop = RGB(0x32, 0x84, 0xEE);
            c.primaryBottom = RGB(0x15, 0x4F, 0xA3);
            c.primaryHot = RGB(0x2B, 0x7C, 0xE6);
            c.primaryHotTop = RGB(0x45, 0x96, 0xFF);
            c.primaryHotBottom = RGB(0x1C, 0x5E, 0xC0);
            c.primaryPressed = RGB(0x14, 0x4B, 0x9A);
            c.primaryPressedTop = RGB(0x12, 0x45, 0x8E);
            c.primaryPressedBottom = RGB(0x1E, 0x62, 0xC2);
            c.primaryEdge = RGB(0x14, 0x48, 0x94);
            c.primaryText = RGB(0xFF, 0xFF, 0xFF);
            c.edge = RGB(0xA4, 0xB6, 0xCC);
            c.edgeHot = RGB(0x7B, 0x95, 0xB5);
            c.track = RGB(0xD7, 0xE2, 0xEF);
            c.trackEdge = RGB(0xB8, 0xC8, 0xDC);
            c.segment = RGB(0xFF, 0xFF, 0xFF);
            c.segmentTop = RGB(0xFF, 0xFF, 0xFF);
            c.segmentBottom = RGB(0xE5, 0xEE, 0xF8);
            c.segmentEdge = RGB(0x96, 0xAD, 0xC7);
            c.segmentHot = RGB(0xE6, 0xEE, 0xF8);
            c.segmentText = c.heading;
            c.field = RGB(0xFF, 0xFF, 0xFF);
            c.fieldEdge = RGB(0xA4, 0xB6, 0xCC);
            c.fieldFocus = RGB(0x1F, 0x6A, 0xD0);
            c.focus = RGB(0x1F, 0x6A, 0xD0);
            c.selection = RGB(0xD4, 0xE2, 0xF3);
            c.selectionText = c.heading;
            c.hover = RGB(0xE5, 0xEE, 0xF8);
            return c;
        }

        Palette Dark()
        {
            // Petrol Chrome (sampled from the DOA4 title screen logo): deep oceanic petrol-steel + platinum chrome.
            Palette c{};
            c.dark = true;
            c.background = RGB(0x04, 0x0A, 0x0E);
            c.caption = RGB(0x08, 0x12, 0x18);
            c.band = RGB(0x13, 0x25, 0x30);
            c.card = RGB(0x08, 0x12, 0x19);
            c.cardEdge = RGB(0x21, 0x3D, 0x4D);
            c.line = RGB(0x21, 0x3D, 0x4D);
            c.heading = RGB(0xFF, 0xFF, 0xFF);
            c.text = RGB(0xF2, 0xF8, 0xFB);
            c.muted = RGB(0xB4, 0xC8, 0xD6);
            c.faint = RGB(0x70, 0x8A, 0x9B);
            c.button = RGB(0x17, 0x2A, 0x36);
            c.buttonTop = RGB(0x1F, 0x35, 0x42);
            c.buttonBottom = RGB(0x0F, 0x1D, 0x26);
            c.buttonHot = RGB(0x23, 0x3D, 0x4D);
            c.buttonHotTop = RGB(0x2B, 0x49, 0x5B);
            c.buttonHotBottom = RGB(0x16, 0x29, 0x36);
            c.buttonPressed = RGB(0x0E, 0x1C, 0x25);
            c.buttonPressedTop = RGB(0x0C, 0x19, 0x21);
            c.buttonPressedBottom = RGB(0x18, 0x2D, 0x3B);
            c.buttonText = c.text;
            c.primary = RGB(0x1C, 0x5F, 0x7D);
            c.primaryTop = RGB(0x28, 0x7A, 0x9E);
            c.primaryBottom = RGB(0x0F, 0x42, 0x5C);
            c.primaryHot = RGB(0x30, 0x8C, 0xB3);
            c.primaryHotTop = RGB(0x38, 0x97, 0xBF);
            c.primaryHotBottom = RGB(0x16, 0x56, 0x76);
            c.primaryPressed = RGB(0x0E, 0x3F, 0x58);
            c.primaryPressedTop = RGB(0x0C, 0x3A, 0x52);
            c.primaryPressedBottom = RGB(0x1A, 0x58, 0x76);
            c.primaryEdge = RGB(0x94, 0xD4, 0xEE);
            c.primaryText = RGB(0xFF, 0xFF, 0xFF);
            c.edge = RGB(0x38, 0x5A, 0x6E);
            c.edgeHot = RGB(0x69, 0x9C, 0xB8);
            c.track = RGB(0x05, 0x0C, 0x11);
            c.trackEdge = RGB(0x1E, 0x37, 0x47);
            c.segment = RGB(0x27, 0x45, 0x56);
            c.segmentTop = RGB(0x39, 0x60, 0x75);
            c.segmentBottom = RGB(0x16, 0x2B, 0x38);
            c.segmentEdge = RGB(0x7B, 0xA9, 0xC2);
            c.segmentHot = RGB(0x12, 0x22, 0x2D);
            c.segmentText = RGB(0xFF, 0xFF, 0xFF);
            c.field = RGB(0x05, 0x0C, 0x11);
            c.fieldEdge = RGB(0x26, 0x43, 0x54);
            c.fieldFocus = RGB(0x30, 0x8C, 0xB3);
            c.focus = RGB(0x9C, 0xD2, 0xEA);
            c.selection = RGB(0x16, 0x35, 0x47);
            c.selectionText = RGB(0xFF, 0xFF, 0xFF);
            c.hover = RGB(0x0E, 0x1F, 0x2B);
            return c;
        }

        // A high contrast theme's: its colors for windows, buttons and what's chosen.
        Palette System()
        {
            Palette c{};
            c.highContrast = true;
            c.background = c.caption = c.band = c.card = c.track = c.field = c.segmentHot = c.hover = GetSysColor(COLOR_WINDOW);
            c.line = c.cardEdge = c.trackEdge = c.heading = c.text = c.muted = c.fieldEdge = c.focus = GetSysColor(COLOR_WINDOWTEXT);
            c.faint = GetSysColor(COLOR_GRAYTEXT);
            c.button = c.buttonTop = c.buttonBottom = c.buttonHot = c.buttonHotTop = c.buttonHotBottom = c.buttonPressed = c.buttonPressedTop =
                c.buttonPressedBottom = c.primary = c.primaryTop = c.primaryBottom = c.primaryHot = c.primaryHotTop = c.primaryHotBottom =
                    c.primaryPressed = c.primaryPressedTop = c.primaryPressedBottom = GetSysColor(COLOR_BTNFACE);
            c.buttonText = c.primaryText = c.edge = c.primaryEdge = GetSysColor(COLOR_BTNTEXT);
            c.edgeHot = c.segment = c.segmentTop = c.segmentBottom = c.segmentEdge = c.fieldFocus = c.selection = GetSysColor(COLOR_HIGHLIGHT);
            c.segmentText = c.selectionText = GetSysColor(COLOR_HIGHLIGHTTEXT);
            return c;
        }

        bool HighContrast()
        {
            HIGHCONTRASTW contrast{};
            contrast.cbSize = sizeof(contrast);
            return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
        }

        // Windows' setting for apps: light, unless it says dark (or isn't there).
        bool AppsUseLightTheme()
        {
            DWORD light = 1, size = sizeof(light);
            RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                RRF_RT_REG_DWORD, nullptr, &light, &size);
            return light != 0;
        }

        Palette Current()
        {
            if (const char* forced = std::getenv(GAME_PREFIX "_DEBUG_LAUNCHER_THEME"))
            {
                if (strcmp(forced, "light") == 0)
                    return Light();
                if (strcmp(forced, "dark") == 0)
                    return Dark();
                if (strcmp(forced, "contrast") == 0)
                    return System();
            }
            return HighContrast() ? System() : AppsUseLightTheme() ? Light() : Dark();
        }

        Palette g_colors = Current();
        std::map<COLORREF, HBRUSH> g_brushes;

        // Whether Windows has its dark styles for the common controls (DarkMode_Explorer): Windows 10 1809 and later.
        bool DarkStyles()
        {
            static const DWORD build = [] {
                using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
                OSVERSIONINFOW version{};
                version.dwOSVersionInfoSize = sizeof(version);
                const auto get = reinterpret_cast<GetVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
                return get && get(&version) == 0 ? version.dwBuildNumber : DWORD(0);
            }();
            return build >= 17763;
        }

        // GDI+, started once, for antialiased shapes and metallic gradients.
        bool StartGdiplus()
        {
            static const bool started = [] {
                Gdiplus::GdiplusStartupInput input;
                ULONG_PTR token = 0;
                return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
            }();
            return started;
        }

        Gdiplus::Color Color(COLORREF color, BYTE alpha = 255)
        {
            return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
        }

        void AddRounded(Gdiplus::GraphicsPath& path, float x, float y, float width, float height, float radius)
        {
            radius = std::min({ radius, width / 2, height / 2 });
            if (radius <= 0)
            {
                path.AddRectangle(Gdiplus::RectF(x, y, width, height));
                return;
            }
            const float d = radius * 2;
            path.AddArc(x, y, d, d, 180, 90);
            path.AddArc(x + width - d, y, d, d, 270, 90);
            path.AddArc(x + width - d, y + height - d, d, d, 0, 90);
            path.AddArc(x, y + height - d, d, d, 90, 90);
            path.CloseFigure();
        }

        int Scaled(int value, UINT dpi)
        {
            return MulDiv(value, int(dpi), 96);
        }

        // Paints a rounded rectangle with a vertical gradient, optional top inner specular highlight, and border.
        void RoundedGradient(HDC dc, const RECT& rect, int radius, COLORREF top, COLORREF bottom, COLORREF edge, int border,
            BYTE topGlossAlpha = 0)
        {
            if (!StartGdiplus() || top == bottom)
            {
                Rounded(dc, rect, radius, top, edge, border);
                return;
            }
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            const float x = float(rect.left), y = float(rect.top), width = float(rect.right - rect.left),
                        height = float(rect.bottom - rect.top);
            if (width <= 0 || height <= 0)
                return;

            Gdiplus::GraphicsPath path;
            AddRounded(path, x, y, width, height, float(radius));
            Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(x, y), Gdiplus::PointF(x, y + height), Color(top), Color(bottom));
            graphics.FillPath(&brush, &path);

            if (topGlossAlpha > 0 && height > 4)
            {
                const float inset = std::max(1.0f, float(border));
                Gdiplus::Pen gloss(Gdiplus::Color(topGlossAlpha, 255, 255, 255), 1.0f);
                graphics.DrawLine(&gloss, x + inset + float(radius) * 0.4f, y + inset + 0.5f,
                    x + width - inset - float(radius) * 0.4f, y + inset + 0.5f);
            }

            if (border > 0 && edge != CLR_INVALID)
            {
                const float half = float(border) / 2;
                Gdiplus::GraphicsPath borderPath;
                AddRounded(borderPath, x + half, y + half, width - border, height - border, std::max(0.0f, float(radius) - half));
                Gdiplus::Pen pen(Color(edge), float(border));
                graphics.DrawPath(&pen, &borderPath);
            }
        }

        // Draws a brushed-metal horizontal backdrop aligned to `bandRect` (clipped to `paintRect`), so buttons sitting in
        // a brushed band blend seamlessly around their rounded corners.
        void PaintBrushedBackdrop(HDC dc, const RECT& paintRect, const RECT& bandRect)
        {
            const Palette& c = Colors();
            Fill(dc, paintRect, c.band);
            if (c.highContrast || !StartGdiplus())
                return;
            Gdiplus::Graphics graphics(dc);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            graphics.SetClip(Gdiplus::Rect(paintRect.left, paintRect.top, paintRect.right - paintRect.left, paintRect.bottom - paintRect.top));
            const float x = float(bandRect.left), y = float(bandRect.top), w = std::max(1.0f, float(bandRect.right - bandRect.left)),
                        h = std::max(1.0f, float(bandRect.bottom - bandRect.top));

            Gdiplus::LinearGradientBrush grad(Gdiplus::PointF(x, y), Gdiplus::PointF(x + w, y),
                c.dark ? Gdiplus::Color(255, 0x19, 0x1D, 0x25) : Gdiplus::Color(255, 0xDC, 0xE4, 0xEE),
                c.dark ? Gdiplus::Color(255, 0x14, 0x17, 0x1E) : Gdiplus::Color(255, 0xCF, 0xD9, 0xE6));
            grad.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
            if (c.dark)
            {
                const Gdiplus::Color stops[5] = {
                    Gdiplus::Color(255, 0x10, 0x1F, 0x29),
                    Gdiplus::Color(255, 0x27, 0x43, 0x54),
                    Gdiplus::Color(255, 0x13, 0x25, 0x30),
                    Gdiplus::Color(255, 0x21, 0x3A, 0x4A),
                    Gdiplus::Color(255, 0x0C, 0x18, 0x20),
                };
                const Gdiplus::REAL pos[5] = { 0.0f, 0.22f, 0.54f, 0.84f, 1.0f };
                grad.SetInterpolationColors(stops, pos, 5);
            }
            else
            {
                const Gdiplus::Color stops[5] = {
                    Gdiplus::Color(255, 0xDC, 0xE4, 0xEE),
                    Gdiplus::Color(255, 0xF5, 0xF8, 0xFC),
                    Gdiplus::Color(255, 0xD6, 0xE0, 0xEC),
                    Gdiplus::Color(255, 0xEE, 0xF3, 0xF9),
                    Gdiplus::Color(255, 0xCF, 0xD9, 0xE6),
                };
                const Gdiplus::REAL pos[5] = { 0.0f, 0.24f, 0.55f, 0.84f, 1.0f };
                grad.SetInterpolationColors(stops, pos, 5);
            }
            graphics.FillRectangle(&grad, x, y, w, h);

            // Subtle horizontal brushed-metal grain lines.
            Gdiplus::Pen grain(c.dark ? Gdiplus::Color(10, 255, 255, 255) : Gdiplus::Color(10, 0, 20, 45), 1.0f);
            for (int row = paintRect.top - (paintRect.top & 1); row < paintRect.bottom; row += 2)
                graphics.DrawLine(&grain, float(paintRect.left), float(row), float(paintRect.right), float(row));
        }

        // Uppercase copy of a wide string (ASCII range, for DOA4 display headers/tabs).
        std::wstring Upper(const wchar_t* text)
        {
            std::wstring out = text ? text : L"";
            for (wchar_t& ch : out)
            {
                if (ch >= L'a' && ch <= L'z')
                    ch = wchar_t(ch - L'a' + L'A');
            }
            return out;
        }
    }

    const Palette& Colors()
    {
        return g_colors;
    }

    bool Refresh()
    {
        const Palette colors = Current();
        if (colors == g_colors)
            return false;
        g_colors = colors;
        for (const auto& [color, brush] : g_brushes)
            DeleteObject(brush);
        g_brushes.clear();
        return true;
    }

    HBRUSH Brush(COLORREF color)
    {
        HBRUSH& brush = g_brushes[color];
        if (!brush)
            brush = CreateSolidBrush(color);
        return brush;
    }

    void Fill(HDC dc, const RECT& rect, COLORREF color)
    {
        const COLORREF old = SetBkColor(dc, color);
        ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rect, nullptr, 0, nullptr);
        SetBkColor(dc, old);
    }

    void Rounded(HDC dc, const RECT& rect, int radius, COLORREF fill, COLORREF edge, int border)
    {
        if (!StartGdiplus())
        {
            if (fill != CLR_INVALID)
                Fill(dc, rect, fill);
            return;
        }
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf); // a rectangle's edges on the pixels' edges
        const float x = float(rect.left), y = float(rect.top), width = float(rect.right - rect.left), height = float(rect.bottom - rect.top);
        if (fill != CLR_INVALID)
        {
            Gdiplus::GraphicsPath path;
            AddRounded(path, x, y, width, height, float(radius));
            Gdiplus::SolidBrush brush(Color(fill));
            graphics.FillPath(&brush, &path);
        }
        if (border > 0 && edge != CLR_INVALID)
        {
            // The pen centered on a path half its width inside the rectangle.
            const float half = float(border) / 2;
            Gdiplus::GraphicsPath path;
            AddRounded(path, x + half, y + half, width - border, height - border, std::max(0.0f, float(radius) - half));
            Gdiplus::Pen pen(Color(edge), float(border));
            graphics.DrawPath(&pen, &path);
        }
    }

    void Arrow(HDC dc, const RECT& rect, bool up, COLORREF color)
    {
        if (!StartGdiplus())
            return;
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        const float left = float(rect.left), right = float(rect.right), top = float(rect.top), bottom = float(rect.bottom);
        const float middle = (left + right) / 2;
        const Gdiplus::PointF points[3] = {
            { left, up ? bottom : top },
            { right, up ? bottom : top },
            { middle, up ? top : bottom },
        };
        Gdiplus::SolidBrush brush(Color(color));
        graphics.FillPolygon(&brush, points, 3);
    }

    void DrawBrushedBand(HDC dc, const RECT& rect, UINT dpi)
    {
        const Palette& c = Colors();
        if (c.highContrast || !StartGdiplus())
        {
            Fill(dc, rect, c.band);
            RECT topLine = rect;
            topLine.bottom = rect.top + std::max(1, Scaled(1, dpi));
            Fill(dc, topLine, c.line);
            return;
        }
        PaintBrushedBackdrop(dc, rect, rect);
        Gdiplus::Graphics graphics(dc);
        const float x1 = float(rect.left), x2 = float(rect.right), top = float(rect.top), bottom = float(rect.bottom);
        Gdiplus::Pen topRim(c.dark ? Gdiplus::Color(95, 215, 226, 240) : Gdiplus::Color(220, 255, 255, 255), 1.0f);
        Gdiplus::Pen botRim(c.dark ? Gdiplus::Color(48, 215, 226, 240) : Gdiplus::Color(115, 130, 150, 175), 1.0f);
        graphics.DrawLine(&topRim, x1, top, x2, top);
        graphics.DrawLine(&botRim, x1, bottom - 1.0f, x2, bottom - 1.0f);
    }

    void DrawHeaderBar(HDC dc, const RECT& rect, const wchar_t* title, const wchar_t* tag, UINT dpi, HeaderIcon icon)
    {
        const Palette& c = Colors();
        DrawBrushedBand(dc, rect, dpi);
        const int pad = Scaled(20, dpi);
        const float cy = float(rect.top + rect.bottom) * 0.5f;
        if (c.highContrast || !StartGdiplus())
        {
            RECT textRect{ rect.left + pad, rect.top, rect.right - pad, rect.bottom };
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, c.heading);
            DrawTextW(dc, title, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            return;
        }

        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

        const float scale = float(dpi) / 96.0f;
        const float iconSize = 14.0f * scale;
        const float icx = float(rect.left + pad) + iconSize * 0.5f;
        Gdiplus::SolidBrush accent(c.dark ? Gdiplus::Color(255, 0x30, 0x8C, 0xB3) : Gdiplus::Color(255, 0x1F, 0x6A, 0xD0));
        Gdiplus::Pen accentRim(c.dark ? Gdiplus::Color(130, 0xB0, 0xE2, 0xF5) : Gdiplus::Color(95, 0x12, 0x3E, 0x7D), 1.0f);

        if (icon == HeaderIcon::kGear)
        {
            // Crisp 8-tooth vector gear icon centered at (icx, cy).
            constexpr int kTeeth = 8;
            constexpr float kPi = 3.14159265f;
            const float rOuter = 6.8f * scale;
            const float rRoot = 4.9f * scale;
            const float rHole = 2.3f * scale;
            Gdiplus::GraphicsPath gear;
            Gdiplus::PointF pts[kTeeth * 4];
            for (int i = 0; i < kTeeth; i++)
            {
                const float base = float(i) * (2.0f * kPi / kTeeth);
                const float step = 2.0f * kPi / kTeeth;
                const float a0 = base - step * 0.24f;
                const float a1 = base - step * 0.14f;
                const float a2 = base + step * 0.14f;
                const float a3 = base + step * 0.24f;
                pts[i * 4 + 0] = { icx + std::cos(a0) * rRoot, cy + std::sin(a0) * rRoot };
                pts[i * 4 + 1] = { icx + std::cos(a1) * rOuter, cy + std::sin(a1) * rOuter };
                pts[i * 4 + 2] = { icx + std::cos(a2) * rOuter, cy + std::sin(a2) * rOuter };
                pts[i * 4 + 3] = { icx + std::cos(a3) * rRoot, cy + std::sin(a3) * rRoot };
            }
            gear.AddPolygon(pts, kTeeth * 4);
            gear.AddEllipse(icx - rHole, cy - rHole, rHole * 2.0f, rHole * 2.0f);
            gear.SetFillMode(Gdiplus::FillModeAlternate);
            graphics.FillPath(&accent, &gear);
            graphics.DrawPath(&accentRim, &gear);
        }
        else if (icon == HeaderIcon::kTrophy)
        {
            // Crisp 5-point achievement star centered at (icx, cy).
            constexpr int kPts = 10;
            constexpr float kPi = 3.14159265f;
            const float rOut = 6.8f * scale, rIn = 3.0f * scale;
            Gdiplus::PointF pts[kPts];
            for (int i = 0; i < kPts; i++)
            {
                const float a = -kPi * 0.5f + float(i) * (kPi / 5.0f);
                const float r = (i & 1) ? rIn : rOut;
                pts[i] = { icx + std::cos(a) * r, cy + std::sin(a) * r };
            }
            graphics.FillPolygon(&accent, pts, kPts);
            graphics.DrawPolygon(&accentRim, pts, kPts);
        }
        else
        {
            const float sq = 8.0f * scale;
            graphics.FillRectangle(&accent, icx - sq * 0.5f, cy - sq * 0.5f, sq, sq);
        }

        const std::wstring upperTitle = Upper(title);
        Gdiplus::FontFamily family(L"Bahnschrift");
        const Gdiplus::FontFamily* useFamily = family.IsAvailable() ? &family : Gdiplus::FontFamily::GenericSansSerif();
        const float fontSize = float(Scaled(13, dpi));
        Gdiplus::Font titleFont(useFamily, fontSize, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::StringFormat fmt;
        fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

        // Optical cap-height centering for Bahnschrift all-caps text (measured against header icon center).
        const float titleOptY = fontSize * 0.145f;
        const float tx = float(rect.left + pad) + iconSize + float(Scaled(9, dpi));
        Gdiplus::RectF titleBox(tx, float(rect.top) + titleOptY, float(rect.right - rect.left) * 0.65f, float(rect.bottom - rect.top));
        if (c.dark)
        {
            Gdiplus::RectF shadowBox = titleBox;
            shadowBox.X += 1.0f;
            shadowBox.Y += 1.5f;
            Gdiplus::SolidBrush shadow(Gdiplus::Color(180, 0, 0, 0));
            graphics.DrawString(upperTitle.c_str(), -1, &titleFont, shadowBox, &fmt, &shadow);
        }
        Gdiplus::LinearGradientBrush chrome(Gdiplus::PointF(tx, float(rect.top + Scaled(6, dpi))),
            Gdiplus::PointF(tx, float(rect.bottom - Scaled(6, dpi))),
            c.dark ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 0x20, 0x30, 0x45),
            c.dark ? Gdiplus::Color(255, 0xB8, 0xC9, 0xDE) : Gdiplus::Color(255, 0x3B, 0x52, 0x6E));
        chrome.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
        graphics.DrawString(upperTitle.c_str(), -1, &titleFont, titleBox, &fmt, &chrome);

        if (tag && *tag)
        {
            const std::wstring upperTag = Upper(tag);
            const float tagSize = float(Scaled(11, dpi));
            Gdiplus::Font tagFont(useFamily, tagSize, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::StringFormat rightFmt;
            rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
            rightFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            const float tagOptY = tagSize * 0.21f;
            Gdiplus::RectF tagBox(float(rect.left + pad), float(rect.top) + tagOptY, float(rect.right - rect.left - pad * 2),
                float(rect.bottom - rect.top));
            Gdiplus::SolidBrush tagBrush(c.dark ? Gdiplus::Color(225, 0xDC, 0xE8, 0xF7) : Gdiplus::Color(210, 0x2E, 0x42, 0x5C));
            graphics.DrawString(upperTag.c_str(), -1, &tagFont, tagBox, &rightFmt, &tagBrush);
        }
    }

    bool AnimationsEnabled()
    {
        if (Colors().highContrast)
            return false;
        BOOL enabled = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
        return enabled != FALSE;
    }

    void DrawHeroBanner(HDC dc, const RECT& rect, const wchar_t* title, const wchar_t* subtitle, const wchar_t* badgeText,
        COLORREF badgeColor, UINT dpi, float animTime)
    {
        const Palette& c = Colors();
        const int pad = Scaled(20, dpi);
        if (c.highContrast || !StartGdiplus())
        {
            Fill(dc, rect, c.band);
            RECT bot = rect;
            bot.top = rect.bottom - std::max(1, Scaled(1, dpi));
            Fill(dc, bot, c.line);
            RECT tr{ rect.left + pad, rect.top, rect.right - pad, rect.bottom };
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, c.heading);
            DrawTextW(dc, title, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            return;
        }

        // Solid GDI fill first so WM_ERASEBKGND=1 never leaves an un-erased 1px edge at y=0 under the title bar.
        Fill(dc, rect, c.dark ? RGB(0x05, 0x0E, 0x14) : RGB(0xE8, 0xF0, 0xFA));

        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        graphics.SetClip(Gdiplus::Rect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top));

        const float x = float(rect.left), y = float(rect.top), w = float(rect.right - rect.left), h = float(rect.bottom - rect.top);

        if (c.dark)
        {
            Gdiplus::SolidBrush base(Gdiplus::Color(255, 0x05, 0x0E, 0x14));
            graphics.FillRectangle(&base, x, y, w, h);

            // Petrol Chrome atmospheric glow rising from bottom-right (sampled from DOA4 title logo).
            Gdiplus::GraphicsPath glowPath;
            glowPath.AddEllipse(x + w * 0.28f, y - h * 0.1f, w * 0.95f, h * 2.3f);
            Gdiplus::PathGradientBrush glow(&glowPath);
            glow.SetCenterPoint(Gdiplus::PointF(x + w * 0.78f, y + h * 1.05f));
            glow.SetCenterColor(Gdiplus::Color(158, 0x18, 0x5C, 0x7C));
            Gdiplus::Color surround[1] = { Gdiplus::Color(0, 0x05, 0x0E, 0x14) };
            int count = 1;
            glow.SetSurroundColors(surround, &count);
            graphics.FillRectangle(&glow, x, y, w, h);
        }
        else
        {
            // Light mode: crisp frost-white transitioning into US box-art blue-steel on the right.
            Gdiplus::LinearGradientBrush bg(Gdiplus::PointF(x, y), Gdiplus::PointF(x + w, y + h),
                Gdiplus::Color(255, 0xF0, 0xF6, 0xFC), Gdiplus::Color(255, 0xB8, 0xD3, 0xF0));
            bg.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
            const Gdiplus::Color stops[3] = {
                Gdiplus::Color(255, 0xF0, 0xF6, 0xFC),
                Gdiplus::Color(255, 0xDF, 0xEC, 0xF9),
                Gdiplus::Color(255, 0xB8, 0xD3, 0xF0),
            };
            const Gdiplus::REAL pos[3] = { 0.0f, 0.50f, 1.0f };
            bg.SetInterpolationColors(stops, pos, 3);
            graphics.FillRectangle(&bg, x, y, w, h);
        }

        // Subtle diagonal chrome sheen across left side.
        const Gdiplus::PointF sheen[4] = {
            { x, y },
            { x + w * 0.48f, y },
            { x + w * 0.36f, y + h },
            { x, y + h },
        };
        Gdiplus::SolidBrush sheenBrush(c.dark ? Gdiplus::Color(11, 255, 255, 255) : Gdiplus::Color(125, 255, 255, 255));
        graphics.FillPolygon(&sheenBrush, sheen, 4);

#if GAME_LAUNCHER_ART
        // Realistic 3D-tumbling sakura petals across 3 depth layers and 4 organic asymmetric silhouettes (Kyoto title
        // screen nod): DOA4's art (CMakeLists.txt).
        struct Petal
        {
            int variant; // 0: broad cupped, 1: 3/4 curved crescent, 2: slender twisted, 3: tiny rounded
            int tint;    // 0: classic sakura blush, 1: pale blossom pink-white, 2: deeper rose base
            float phase;
            float yStart, yDrift;
            float length, width, baseAngle, spinSpeed;
            float flipFreq, flipPhase; // 3D tumble foreshortening
            float speed, swayAmp, swayFreq;
            float alpha;
        };
        const Petal petals[10] = {
            // Distant background layer (smaller, slower, softer)
            { 3, 0, 0.08f, 0.18f, 0.18f, 6.5f, 4.4f, 42.0f, 18.0f, 1.10f, 0.4f, 0.032f, 3.0f, 1.10f, 0.30f },
            { 1, 1, 0.48f, 0.64f, -0.06f, 7.2f, 4.8f, 175.0f, -15.0f, 0.90f, 2.1f, 0.028f, 2.6f, 0.90f, 0.27f },
            { 2, 2, 0.81f, 0.30f, 0.22f, 6.0f, 3.8f, -64.0f, 24.0f, 1.40f, 1.2f, 0.035f, 3.2f, 1.30f, 0.28f },
            // Midground layer
            { 0, 1, 0.19f, 0.50f, 0.14f, 11.2f, 7.8f, 118.0f, -26.0f, 1.35f, 0.9f, 0.049f, 4.8f, 1.25f, 0.48f },
            { 1, 0, 0.39f, 0.14f, 0.34f, 10.4f, 6.4f, -32.0f, 31.0f, 1.65f, 2.7f, 0.044f, 4.2f, 1.50f, 0.44f },
            { 2, 2, 0.63f, 0.68f, -0.14f, 9.8f, 6.0f, 230.0f, -20.0f, 1.20f, 1.8f, 0.053f, 5.2f, 1.05f, 0.46f },
            { 0, 0, 0.91f, 0.26f, 0.28f, 10.8f, 7.2f, 14.0f, 22.0f, 1.15f, 0.2f, 0.046f, 4.5f, 1.35f, 0.45f },
            // Foreground layer (larger, slightly faster, with subtle inner cup crease)
            { 0, 0, 0.28f, 0.20f, 0.32f, 14.5f, 9.8f, 64.0f, 28.0f, 1.45f, 1.5f, 0.064f, 6.0f, 1.30f, 0.64f },
            { 1, 1, 0.72f, 0.52f, 0.18f, 13.4f, 8.4f, -108.0f, -24.0f, 1.25f, 3.0f, 0.059f, 5.4f, 1.15f, 0.58f },
            { 2, 2, 0.03f, 0.60f, 0.10f, 12.2f, 7.4f, 196.0f, 19.0f, 1.55f, 0.6f, 0.068f, 4.6f, 1.42f, 0.56f },
        };
        struct PetalTint
        {
            BYTE br, bg, bb, tr, tg, tb;
        };
        const PetalTint darkTints[3] = {
            { 240, 126, 166, 255, 224, 238 },
            { 248, 152, 186, 255, 240, 246 },
            { 222, 102, 146, 252, 206, 224 },
        };
        const PetalTint lightTints[3] = {
            { 218, 92, 138, 255, 214, 230 },
            { 232, 118, 160, 255, 232, 242 },
            { 198, 78, 122, 248, 194, 214 },
        };
        const float scale = float(dpi) / 96.0f;
        // The motion repeats every kHeroLoopSeconds, the period over which the window's clock wraps (keeping a float's
        // precision however long the window stays open): each rate rounded to whole cycles a loop (none changes by more
        // than a quarter of a percent), so that the wrap doesn't show.
        constexpr float kLoop = float(kHeroLoopSeconds), kTurn = 6.2831853f;
        const auto cycles = [](float perSecond) { return std::round(perSecond * kLoop) / kLoop; };
        const auto radians = [&](float radiansPerSecond) { return cycles(radiansPerSecond / kTurn) * kTurn; };
        const auto degrees = [&](float degreesPerSecond) { return cycles(degreesPerSecond / 360.0f) * 360.0f; };
        for (const Petal& p : petals)
        {
            const float u = std::fmod(p.phase + animTime * cycles(p.speed), 1.0f);
            const float fadeIn = std::clamp(u / 0.16f, 0.0f, 1.0f);
            const float fadeOut = std::clamp((1.0f - u) / 0.18f, 0.0f, 1.0f);
            const float fade = fadeIn * fadeOut;
            if (fade <= 0.01f)
                continue;

            const float px = x + w * (0.42f + u * 0.64f) + std::sin(animTime * radians(0.8f) + p.phase * 11.0f) * 4.5f * scale;
            const float py = y + h * (p.yStart + u * p.yDrift)
                + std::sin(animTime * radians(p.swayFreq) + p.phase * 6.28318f) * p.swayAmp * scale
                + std::cos(animTime * radians(p.swayFreq * 0.45f) + p.phase * 4.1f) * (p.swayAmp * 0.35f) * scale;
            const float angle = p.baseAngle + animTime * degrees(p.spinSpeed)
                + std::sin(animTime * radians(p.swayFreq * 0.8f) + p.phase * 7.0f) * 18.0f;

            // 3D tumble foreshortening: narrows smoothly when edge-on and catches a touch more light.
            const float flipCos = std::cos(animTime * radians(p.flipFreq) + p.flipPhase);
            const float foreshorten = 0.24f + 0.76f * std::abs(flipCos);
            const float edgeCatch = 1.0f + (1.0f - std::abs(flipCos)) * 0.35f;

            const float hw = p.width * scale * 0.5f * foreshorten;
            const float hh = p.length * scale * 0.5f;

            Gdiplus::GraphicsPath petal;
            if (p.variant == 0)
            {
                // Broad asymmetric cupped blossom petal with soft off-center notch.
                petal.AddBezier(0.0f, hh, -hw * 0.92f, hh * 0.46f, -hw * 1.16f, -hh * 0.38f, -hw * 0.46f, -hh * 0.96f);
                petal.AddBezier(-hw * 0.46f, -hh * 0.96f, -hw * 0.22f, -hh * 1.04f, -hw * 0.12f, -hh * 0.88f, -hw * 0.04f, -hh * 0.68f);
                petal.AddBezier(-hw * 0.04f, -hh * 0.68f, hw * 0.10f, -hh * 0.96f, hw * 0.28f, -hh * 0.98f, hw * 0.50f, -hh * 0.88f);
                petal.AddBezier(hw * 0.50f, -hh * 0.88f, hw * 1.06f, -hh * 0.34f, hw * 0.82f, hh * 0.42f, 0.0f, hh);
            }
            else if (p.variant == 1)
            {
                // Curved 3/4-profile wind-cupped petal.
                petal.AddBezier(-hw * 0.12f, hh, -hw * 1.05f, hh * 0.25f, -hw * 0.95f, -hh * 0.58f, -hw * 0.22f, -hh);
                petal.AddLine(-hw * 0.22f, -hh, hw * 0.06f, -hh * 0.72f);
                petal.AddLine(hw * 0.06f, -hh * 0.72f, hw * 0.34f, -hh * 0.90f);
                petal.AddBezier(hw * 0.34f, -hh * 0.90f, hw * 0.92f, -hh * 0.28f, hw * 0.58f, hh * 0.52f, -hw * 0.12f, hh);
            }
            else if (p.variant == 2)
            {
                // Slender twisted petal catching breeze edge-on.
                petal.AddBezier(hw * 0.08f, hh, -hw * 0.78f, hh * 0.35f, -hw * 0.88f, -hh * 0.45f, -hw * 0.34f, -hh * 0.98f);
                petal.AddBezier(-hw * 0.34f, -hh * 0.98f, -hw * 0.12f, -hh * 0.82f, hw * 0.06f, -hh * 0.82f, hw * 0.28f, -hh * 0.92f);
                petal.AddBezier(hw * 0.28f, -hh * 0.92f, hw * 0.86f, -hh * 0.40f, hw * 0.70f, hh * 0.38f, hw * 0.08f, hh);
            }
            else
            {
                // Tiny rounded distant petal.
                petal.AddBezier(0.0f, hh * 0.92f, -hw * 1.05f, hh * 0.28f, -hw * 0.98f, -hh * 0.65f, -hw * 0.32f, -hh * 0.95f);
                petal.AddLine(-hw * 0.32f, -hh * 0.95f, 0.0f, -hh * 0.72f);
                petal.AddLine(0.0f, -hh * 0.72f, hw * 0.36f, -hh * 0.92f);
                petal.AddBezier(hw * 0.36f, -hh * 0.92f, hw * 1.02f, -hh * 0.58f, hw * 0.96f, hh * 0.30f, 0.0f, hh * 0.92f);
            }
            petal.CloseFigure();

            Gdiplus::GraphicsState saved = graphics.Save();
            graphics.TranslateTransform(px, py);
            graphics.RotateTransform(angle);

            const PetalTint& tint = (c.dark ? darkTints : lightTints)[p.tint];
            const float alphaF = std::min(0.92f, p.alpha * fade * edgeCatch * (c.dark ? 1.0f : 1.12f));
            const BYTE aBase = BYTE(std::clamp(int(std::lround(alphaF * 255.0f)), 0, 255));
            const BYTE aMid = BYTE(std::clamp(int(std::lround(alphaF * 0.88f * 255.0f)), 0, 255));
            const BYTE aTip = BYTE(std::clamp(int(std::lround(alphaF * 0.72f * 255.0f)), 0, 255));
            Gdiplus::LinearGradientBrush pBrush(Gdiplus::PointF(-hw * 0.2f, hh), Gdiplus::PointF(hw * 0.3f, -hh),
                Gdiplus::Color(aBase, tint.br, tint.bg, tint.bb), Gdiplus::Color(aTip, tint.tr, tint.tg, tint.tb));
            const Gdiplus::Color stops[3] = {
                Gdiplus::Color(aBase, tint.br, tint.bg, tint.bb),
                Gdiplus::Color(aMid, BYTE((tint.br + tint.tr) / 2), BYTE((tint.bg + tint.tg) / 2), BYTE((tint.bb + tint.tb) / 2)),
                Gdiplus::Color(aTip, tint.tr, tint.tg, tint.tb),
            };
            const Gdiplus::REAL pos[3] = { 0.0f, 0.58f, 1.0f };
            pBrush.SetInterpolationColors(stops, pos, 3);
            pBrush.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
            graphics.FillPath(&pBrush, &petal);

            // Delicate inner blossom cup crease highlight on larger foreground petals.
            if (p.length >= 10.0f && foreshorten > 0.45f)
            {
                const BYTE aCrease = BYTE(std::clamp(int(std::lround(alphaF * (c.dark ? 0.32f : 0.48f) * 255.0f)), 0, 255));
                Gdiplus::Pen crease(c.dark ? Gdiplus::Color(aCrease, 255, 235, 244) : Gdiplus::Color(aCrease, 255, 255, 255),
                    std::max(0.75f, 0.75f * scale));
                graphics.DrawBezier(&crease, 0.0f, hh * 0.72f, -hw * 0.14f, hh * 0.15f, -hw * 0.10f, -hh * 0.22f, -hw * 0.04f,
                    -hh * 0.56f);
            }
            graphics.Restore(saved);
        }
#else
        (void)animTime; // only DOA4's petals move
#endif

        // Italicized chrome wordmark ("DEAD OR ALIVE" + slightly larger "4" if ending in " 4").
        std::wstring mainWord = Upper(title);
        std::wstring suffixNum;
        if (mainWord.size() > 2 && mainWord[mainWord.size() - 2] == L' ' && mainWord.back() >= L'0' && mainWord.back() <= L'9')
        {
            suffixNum = mainWord.substr(mainWord.size() - 1);
            mainWord.resize(mainWord.size() - 2);
        }

        Gdiplus::FontFamily family(L"Bahnschrift");
        const Gdiplus::FontFamily* useFamily = family.IsAvailable() ? &family : Gdiplus::FontFamily::GenericSansSerif();
        const float mainPx = float(Scaled(21, dpi));
        const float numPx = float(Scaled(27, dpi));
        Gdiplus::Font mainFont(useFamily, mainPx, Gdiplus::FontStyleBoldItalic, Gdiplus::UnitPixel);
        Gdiplus::Font numFont(useFamily, numPx, Gdiplus::FontStyleBoldItalic, Gdiplus::UnitPixel);
        Gdiplus::Font subFont(useFamily, float(Scaled(9, dpi)), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

        const float tx = x + float(pad);
        const float ty = y + float(Scaled(15, dpi));

        const auto makeChrome = [&](float topY, float botY) {
            auto brush = std::make_unique<Gdiplus::LinearGradientBrush>(Gdiplus::PointF(tx, topY), Gdiplus::PointF(tx, botY),
                c.dark ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 0x24, 0x36, 0x4D),
                c.dark ? Gdiplus::Color(255, 0xE6, 0xEE, 0xF8) : Gdiplus::Color(255, 0x32, 0x47, 0x62));
            if (c.dark)
            {
                const Gdiplus::Color stops[4] = {
                    Gdiplus::Color(255, 0xF6, 0xFC, 0xFF),
                    Gdiplus::Color(255, 0xC6, 0xD8, 0xE4),
                    Gdiplus::Color(255, 0x44, 0x70, 0x88),
                    Gdiplus::Color(255, 0xEA, 0xF4, 0xFA),
                };
                const Gdiplus::REAL pos[4] = { 0.0f, 0.44f, 0.56f, 1.0f };
                brush->SetInterpolationColors(stops, pos, 4);
            }
            else
            {
                const Gdiplus::Color stops[4] = {
                    Gdiplus::Color(255, 0x4B, 0x5F, 0x78),
                    Gdiplus::Color(255, 0x1A, 0x2A, 0x3E),
                    Gdiplus::Color(255, 0x5B, 0x76, 0x94),
                    Gdiplus::Color(255, 0x1E, 0x2F, 0x44),
                };
                const Gdiplus::REAL pos[4] = { 0.0f, 0.46f, 0.60f, 1.0f };
                brush->SetInterpolationColors(stops, pos, 4);
            }
            return brush;
        };

        Gdiplus::RectF mainBounds{};
        graphics.MeasureString(mainWord.c_str(), -1, &mainFont, Gdiplus::PointF(tx, ty), &mainBounds);
        {
            Gdiplus::SolidBrush shadow(c.dark ? Gdiplus::Color(210, 0, 0, 0) : Gdiplus::Color(180, 255, 255, 255));
            graphics.DrawString(mainWord.c_str(), -1, &mainFont, Gdiplus::PointF(tx + 1.0f, ty + 1.5f), &shadow);
            auto chrome = makeChrome(ty, ty + mainPx);
            graphics.DrawString(mainWord.c_str(), -1, &mainFont, Gdiplus::PointF(tx, ty), chrome.get());
        }
        if (!suffixNum.empty())
        {
            const float nx = tx + mainBounds.Width - float(Scaled(2, dpi));
            const float ny = ty - float(Scaled(4, dpi));
            Gdiplus::SolidBrush shadow(c.dark ? Gdiplus::Color(210, 0, 0, 0) : Gdiplus::Color(180, 255, 255, 255));
            graphics.DrawString(suffixNum.c_str(), -1, &numFont, Gdiplus::PointF(nx + 1.0f, ny + 1.5f), &shadow);
            auto chrome = makeChrome(ny, ny + numPx);
            graphics.DrawString(suffixNum.c_str(), -1, &numFont, Gdiplus::PointF(nx, ny), chrome.get());
        }

        if (subtitle && *subtitle)
        {
            const std::wstring upperSub = Upper(subtitle);
            Gdiplus::SolidBrush subBrush(c.dark ? Gdiplus::Color(230, 0xE6, 0xEF, 0xFA) : Gdiplus::Color(225, 0x38, 0x4C, 0x66));
            graphics.DrawString(upperSub.c_str(), -1, &subFont, Gdiplus::PointF(tx + float(Scaled(1, dpi)), y + float(Scaled(44, dpi))),
                &subBrush);
        }

        // Right-aligned status pill badge.
        if (badgeText && *badgeText)
        {
            const std::wstring upperBadge = Upper(badgeText);
            Gdiplus::Font badgeFont(useFamily, float(Scaled(10, dpi)), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::RectF bBounds{};
            graphics.MeasureString(upperBadge.c_str(), -1, &badgeFont, Gdiplus::PointF(0, 0), &bBounds);
            const float dot = float(Scaled(6, dpi));
            const float ph = float(Scaled(22, dpi));
            const float pw = bBounds.Width + dot + float(Scaled(22, dpi));
            const float px = x + w - float(pad) - pw;
            const float py = y + (h - ph) * 0.5f;

            Gdiplus::GraphicsPath pill;
            AddRounded(pill, px, py, pw, ph, ph * 0.5f);
            Gdiplus::SolidBrush pillBg(c.dark ? Gdiplus::Color(115, 0x09, 0x10, 0x1D) : Gdiplus::Color(135, 255, 255, 255));
            graphics.FillPath(&pillBg, &pill);
            Gdiplus::Pen pillRim(c.dark ? Gdiplus::Color(90, 0xD7, 0xE6, 0xF8) : Gdiplus::Color(115, 0x6E, 0x8A, 0xAF), 1.0f);
            graphics.DrawPath(&pillRim, &pill);

            Gdiplus::SolidBrush dotBrush(Color(badgeColor));
            graphics.FillEllipse(&dotBrush, px + float(Scaled(9, dpi)), py + (ph - dot) * 0.5f, dot, dot);

            Gdiplus::StringFormat bFmt;
            bFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            // Optical cap-height centering so uppercase "READY" aligns dead-center with the indicator dot.
            const float badgeOptY = float(Scaled(10, dpi)) * 0.19f;
            Gdiplus::RectF bRect(px + float(Scaled(9, dpi)) + dot + float(Scaled(4, dpi)), py + badgeOptY, bBounds.Width + 6.0f, ph);
            graphics.DrawString(upperBadge.c_str(), -1, &badgeFont, bRect, &bFmt, &dotBrush);
        }

        // Bottom metallic rim line separating hero from content.
        Gdiplus::Pen botRim(c.dark ? Gdiplus::Color(90, 0xDC, 0xE8, 0xF8) : Gdiplus::Color(120, 0x82, 0x9B, 0xB9), 1.0f);
        graphics.DrawLine(&botRim, x, y + h - 1.0f, x + w, y + h - 1.0f);
    }

    void DrawWatermark(HDC dc, const RECT& rect, UINT dpi)
    {
        const Palette& c = Colors();
        Fill(dc, rect, c.background);
#if !GAME_LAUNCHER_ART
        // DOA4's motifs below are its art (CMakeLists.txt): another game's background stays plain.
        (void)dpi;
#else
        if (c.highContrast || !StartGdiplus())
            return;

        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetClip(Gdiplus::Rect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top));
        const float x = float(rect.left), y = float(rect.top), w = float(rect.right - rect.left), h = float(rect.bottom - rect.top);
        const float s = float(dpi) / 96.0f;

        if (c.dark)
        {
            // Petrol Chrome: oceanic teal-steel glow + sweeping translucent silver-cerulean wave ribbons.
            Gdiplus::GraphicsPath glowPath;
            glowPath.AddEllipse(x - w * 0.25f, y + h * 0.1f, w * 1.0f, h * 1.4f);
            Gdiplus::PathGradientBrush glow(&glowPath);
            glow.SetCenterPoint(Gdiplus::PointF(x + w * 0.22f, y + h * 0.85f));
            glow.SetCenterColor(Gdiplus::Color(58, 0x18, 0x5C, 0x7C));
            Gdiplus::Color surround[1] = { Gdiplus::Color(0, 0x04, 0x0A, 0x0E) };
            int count = 1;
            glow.SetSurroundColors(surround, &count);
            graphics.FillRectangle(&glow, x, y, w, h);

            Gdiplus::Pen waveIce(Gdiplus::Color(52, 0x58, 0x9A, 0xB8), 1.4f * s);
            Gdiplus::Pen waveBright(Gdiplus::Color(48, 0xC6, 0xE2, 0xF0), 1.5f * s);
            for (int i = 0; i < 3; i++)
            {
                const float dy = float(i) * 14.0f * s;
                graphics.DrawBezier(&waveIce, x - 20 * s, y + h * 0.25f + dy, x + w * 0.30f, y + h * 0.06f + dy, x + w * 0.64f,
                    y + h * 0.56f + dy, x + w + 20 * s, y + h * 0.32f + dy);
            }
            graphics.DrawBezier(&waveBright, x - 20 * s, y + h * 0.74f, x + w * 0.34f, y + h * 0.52f, x + w * 0.66f, y + h * 0.92f,
                x + w + 20 * s, y + h * 0.64f);
        }
        else
        {
            // Soft US Box Art ice-blue & white sweeping ribbon arcs.
            Gdiplus::Pen waveWhite(Gdiplus::Color(150, 255, 255, 255), 2.2f * s);
            Gdiplus::Pen waveIce(Gdiplus::Color(80, 0x8F, 0xB0, 0xD6), 1.4f * s);
            for (int i = 0; i < 3; i++)
            {
                const float dy = float(i) * 14.0f * s;
                graphics.DrawBezier(&waveIce, x - 20 * s, y + h * 0.26f + dy, x + w * 0.32f, y + h * 0.06f + dy, x + w * 0.64f,
                    y + h * 0.56f + dy, x + w + 20 * s, y + h * 0.32f + dy);
                graphics.DrawBezier(&waveWhite, x - 20 * s, y + h * 0.68f + dy * 0.7f, x + w * 0.36f, y + h * 0.48f + dy * 0.7f,
                    x + w * 0.68f, y + h * 0.88f + dy * 0.7f, x + w + 20 * s, y + h * 0.62f + dy * 0.7f);
            }
        }
#endif
    }

    void DrawCard(HDC dc, const RECT& rect, UINT dpi)
    {
        const Palette& c = Colors();
        if (c.highContrast)
            return;
        const int radius = Scaled(6, dpi), border = std::max(1, Scaled(1, dpi));
        Rounded(dc, rect, radius, c.card, c.cardEdge, border);
        if (StartGdiplus() && rect.right - rect.left > radius * 2)
        {
            Gdiplus::Graphics graphics(dc);
            Gdiplus::Pen topGlow(c.dark ? Gdiplus::Color(28, 255, 255, 255) : Gdiplus::Color(200, 255, 255, 255), 1.0f);
            graphics.DrawLine(&topGlow, float(rect.left + radius), float(rect.top + border), float(rect.right - radius),
                float(rect.top + border));
        }
    }

    void DrawDivider(HDC dc, const RECT& rect)
    {
        const Palette& c = Colors();
        if (c.highContrast || !StartGdiplus())
        {
            Fill(dc, rect, c.line);
            return;
        }
        Gdiplus::Graphics graphics(dc);
        const float x = float(rect.left), y = float(rect.top), w = std::max(1.0f, float(rect.right - rect.left)),
                    h = std::max(1.0f, float(rect.bottom - rect.top));
        Gdiplus::LinearGradientBrush grad(Gdiplus::PointF(x, y), Gdiplus::PointF(x + w, y), Gdiplus::Color(0, 180, 195, 215),
            Gdiplus::Color(0, 180, 195, 215));
        if (c.dark)
        {
            const Gdiplus::Color stops[3] = {
                Gdiplus::Color(0, 0xA8, 0xB8, 0xCE),
                Gdiplus::Color(150, 0xDC, 0xE6, 0xF5),
                Gdiplus::Color(0, 0xA8, 0xB8, 0xCE),
            };
            const Gdiplus::REAL pos[3] = { 0.0f, 0.5f, 1.0f };
            grad.SetInterpolationColors(stops, pos, 3);
        }
        else
        {
            const Gdiplus::Color stops[3] = {
                Gdiplus::Color(0, 0x6E, 0x86, 0xA3),
                Gdiplus::Color(135, 0x64, 0x7E, 0x9C),
                Gdiplus::Color(0, 0x6E, 0x86, 0xA3),
            };
            const Gdiplus::REAL pos[3] = { 0.0f, 0.5f, 1.0f };
            grad.SetInterpolationColors(stops, pos, 3);
        }
        graphics.FillRectangle(&grad, x, y, w, h);
    }

    void StyleFrame(HWND window)
    {
        const Palette& c = Colors();
        const BOOL dark = c.dark;
        if (FAILED(DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))))
            DwmSetWindowAttribute(window, 19, &dark, sizeof(dark)); // its number before Windows 10 20H1
        const COLORREF caption = c.highContrast ? DWMWA_COLOR_DEFAULT : c.caption;
        DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption)); // Windows 11's
    }

    void StyleList(HWND list)
    {
        const Palette& c = Colors();
        const bool dark = c.dark && DarkStyles();
        SetWindowTheme(list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        if (const HWND tips = HWND(SendMessageW(list, LVM_GETTOOLTIPS, 0, 0)))
            SetWindowTheme(tips, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        const COLORREF bk = c.highContrast ? c.background : c.card;
        SendMessageW(list, LVM_SETBKCOLOR, 0, LPARAM(bk));
        SendMessageW(list, LVM_SETTEXTBKCOLOR, 0, LPARAM(bk));
        SendMessageW(list, LVM_SETTEXTCOLOR, 0, LPARAM(c.text));
    }

    void StyleScrollBars(HWND window)
    {
        SetWindowTheme(window, Colors().dark && DarkStyles() ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }

    LRESULT DrawButton(const NMCUSTOMDRAW& draw, Kind kind, COLORREF backdrop, UINT dpi)
    {
        if (draw.dwDrawStage != CDDS_PREPAINT)
            return CDRF_DODEFAULT;
        const Palette& c = Colors();
        const HWND control = draw.hdr.hwndFrom;
        const HDC dc = draw.hdc;
        const RECT rect = draw.rc;
        const bool enabled = IsWindowEnabled(control) && !(draw.uItemState & CDIS_DISABLED);
        const bool hot = enabled && (draw.uItemState & CDIS_HOT);
        const bool pressed = enabled && (draw.uItemState & CDIS_SELECTED);
        const LRESULT cues = SendMessageW(control, WM_QUERYUISTATE, 0, 0);
        const bool focused = (draw.uItemState & CDIS_FOCUS) && !(cues & UISF_HIDEFOCUS);

        // If this control sits in the brushed-silver bottom band, align the brushed metallic backdrop to its parent's
        // width so rounded corners blend cleanly instead of showing solid-color corner pixels.
        const auto paintBackdrop = [&]() {
            if (!c.highContrast && backdrop == c.band)
            {
                if (const HWND parent = GetParent(control))
                {
                    RECT parentClient{};
                    GetClientRect(parent, &parentClient);
                    POINT origin{ 0, 0 };
                    MapWindowPoints(control, parent, &origin, 1);
                    RECT bandRect{ -origin.x, rect.top, parentClient.right - origin.x, rect.bottom };
                    PaintBrushedBackdrop(dc, rect, bandRect);
                    return;
                }
            }
            Fill(dc, rect, backdrop);
        };

        if (kind == Kind::kCheck)
        {
            const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            const int box = Scaled(16, dpi), radius = Scaled(3, dpi), line = std::max(1, Scaled(1, dpi));
            const RECT square{ rect.left + Scaled(2, dpi), rect.top + (rect.bottom - rect.top - box) / 2, rect.left + Scaled(2, dpi) + box,
                rect.top + (rect.bottom - rect.top - box) / 2 + box };
            paintBackdrop();
            if (checked)
            {
                const COLORREF top = !enabled ? c.faint : pressed ? c.primaryPressedTop : hot ? c.primaryHotTop : c.primaryTop;
                const COLORREF bot = !enabled ? c.faint : pressed ? c.primaryPressedBottom : hot ? c.primaryHotBottom : c.primaryBottom;
                RoundedGradient(dc, square, radius, top, bot, c.highContrast ? c.edge : (enabled ? c.primaryEdge : CLR_INVALID), line,
                    c.highContrast ? 0 : 65);
                if (StartGdiplus())
                {
                    Gdiplus::Graphics graphics(dc);
                    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    const float x = float(square.left), y = float(square.top), size = float(box);
                    const Gdiplus::PointF points[3] = { { x + size * 0.24f, y + size * 0.52f }, { x + size * 0.42f, y + size * 0.70f },
                        { x + size * 0.76f, y + size * 0.32f } };
                    Gdiplus::Pen pen(Color(c.primaryText), std::max(1.5f, float(Scaled(2, dpi))));
                    pen.SetLineJoin(Gdiplus::LineJoinRound);
                    pen.SetStartCap(Gdiplus::LineCapRound);
                    pen.SetEndCap(Gdiplus::LineCapRound);
                    graphics.DrawLines(&pen, points, 3);
                }
            }
            else
                Rounded(dc, square, radius, pressed ? c.buttonPressed : c.field, hot ? c.fieldFocus : c.fieldEdge, line);
            if (focused)
            {
                RECT ring = square;
                InflateRect(&ring, Scaled(3, dpi), Scaled(3, dpi));
                Rounded(dc, ring, radius + Scaled(3, dpi), CLR_INVALID, c.focus, std::max(2, Scaled(2, dpi)));
            }
            wchar_t label[128] = L"";
            GetWindowTextW(control, label, 128);
            const HGDIOBJ old = SelectObject(dc, HFONT(SendMessageW(control, WM_GETFONT, 0, 0)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, enabled ? c.text : c.faint);
            RECT inside = rect;
            inside.left = square.right + Scaled(8, dpi);
            DrawTextW(dc, label, -1, &inside, DT_LEFT | DT_VCENTER | DT_SINGLELINE | ((cues & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0));
            SelectObject(dc, old);
            return CDRF_SKIPDEFAULT;
        }

        if (kind == Kind::kTab)
        {
            const bool chosen = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            const int bar = Scaled(3, dpi);
            Fill(dc, rect, backdrop);
            wchar_t raw[128] = L"";
            GetWindowTextW(control, raw, 128);
            const std::wstring label = c.highContrast ? std::wstring(raw) : Upper(raw);
            const HGDIOBJ old = SelectObject(dc, HFONT(SendMessageW(control, WM_GETFONT, 0, 0)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, !enabled ? c.faint : chosen ? c.heading : hot ? c.text : c.muted);
            RECT inside = rect;
            inside.bottom -= bar + Scaled(2, dpi);
            DrawTextW(dc, label.c_str(), -1, &inside, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (chosen)
            {
                SIZE size{};
                GetTextExtentPoint32W(dc, label.c_str(), int(label.size()), &size);
                const int barW = std::min<int>(rect.right - rect.left, size.cx + Scaled(8, dpi));
                const int left = (rect.left + rect.right - barW) / 2;
                Rounded(dc, RECT{ left, rect.bottom - bar, left + barW, rect.bottom }, bar / 2,
                    c.highContrast ? c.selection : c.primaryHot);
            }
            SelectObject(dc, old);
            if (focused)
                Rounded(dc, inside, Scaled(3, dpi), CLR_INVALID, c.focus, std::max(2, Scaled(2, dpi)));
            return CDRF_SKIPDEFAULT;
        }

        COLORREF top = c.buttonTop, bot = c.buttonBottom, text = c.buttonText, edge = hot ? c.edgeHot : c.edge;
        BYTE gloss = c.highContrast ? 0 : (c.dark ? 40 : 170);
        int radius = Scaled(3, dpi);
        switch (kind)
        {
        case Kind::kButton:
            top = pressed ? c.buttonPressedTop : hot ? c.buttonHotTop : c.buttonTop;
            bot = pressed ? c.buttonPressedBottom : hot ? c.buttonHotBottom : c.buttonBottom;
            break;
        case Kind::kPrimary:
            if (!enabled)
            {
                top = c.buttonTop;
                bot = c.buttonBottom;
            }
            else
            {
                top = pressed ? c.primaryPressedTop : hot ? c.primaryHotTop : c.primaryTop;
                bot = pressed ? c.primaryPressedBottom : hot ? c.primaryHotBottom : c.primaryBottom;
                edge = c.highContrast ? c.edge : c.primaryEdge;
                gloss = c.highContrast ? 0 : 90;
            }
            text = c.primaryText;
            break;
        case Kind::kSegment:
            radius = Scaled(2, dpi);
            if (SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED)
            {
                top = c.segmentTop;
                bot = c.segmentBottom;
                text = c.segmentText;
                edge = c.segmentEdge;
                gloss = c.highContrast ? 0 : (c.dark ? 65 : 190);
            }
            else
            {
                top = bot = (hot || pressed) ? c.segmentHot : c.track;
                text = hot ? c.text : c.muted;
                edge = hot && c.highContrast ? c.edgeHot : CLR_INVALID;
                gloss = 0;
            }
            break;
        case Kind::kCheck:
        case Kind::kTab:
            break;
        }
        if (!enabled)
        {
            text = c.faint;
            gloss = 0;
        }

        const int line = std::max(1, Scaled(1, dpi));
        paintBackdrop();
        RoundedGradient(dc, rect, radius, top, bot, edge, edge != CLR_INVALID ? line : 0, gloss);
        if (focused)
            Rounded(dc, rect, radius, CLR_INVALID, c.focus, std::max(2, Scaled(2, dpi)));

        wchar_t label[128] = L"";
        GetWindowTextW(control, label, 128);
        const HGDIOBJ old = SelectObject(dc, HFONT(SendMessageW(control, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, text);
        RECT inside = rect;
        DrawTextW(dc, label, -1, &inside, DT_CENTER | DT_VCENTER | DT_SINGLELINE | ((cues & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0));
        SelectObject(dc, old);
        return CDRF_SKIPDEFAULT;
    }

    void DrawTrack(HDC dc, const RECT& rect, UINT dpi)
    {
        const Palette& c = Colors();
        Rounded(dc, rect, Scaled(4, dpi), c.track, c.highContrast ? c.edge : c.trackEdge, std::max(1, Scaled(1, dpi)));
    }

    void DrawField(HDC dc, const RECT& rect, bool focused, UINT dpi)
    {
        const Palette& c = Colors();
        Rounded(dc, rect, Scaled(3, dpi), c.field, focused ? c.fieldFocus : c.fieldEdge, std::max(1, Scaled(1, dpi)));
    }

    int HeroHeight(UINT dpi)
    {
        return Scaled(74, dpi);
    }

    int HeaderBarHeight(UINT dpi)
    {
        return Scaled(40, dpi);
    }

    int ControlHeight(UINT dpi)
    {
        return Scaled(30, dpi);
    }

    int CheckWidth(int textWidth, UINT dpi)
    {
        return Scaled(2 + 16 + 8 + 4, dpi) + textWidth;
    }

    int TrackPadding(UINT dpi)
    {
        return Scaled(3, dpi);
    }

    int FieldPadding(UINT dpi)
    {
        return Scaled(8, dpi);
    }
}
