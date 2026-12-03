// The Keyboard tab's drawing of the controller (pad.h). Drawn in a space 200 by 200 units, a unit a DIP, scaled to the
// window's DPI; GDI+ for the curves and their antialiasing. Two views stacked: top/shoulder view (LT/LB left, RT/RB
// right) above the front view (Xbox 360 silhouette).
#include "launcher/pad.h"

#include "launcher/theme.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include <windows.h>

// GDI+'s headers use min and max unqualified, which NOMINMAX takes away (as theme.cpp has it).
namespace Gdiplus
{
    using std::max;
    using std::min;
}
#include <objidl.h>
#include <gdiplus.h>

namespace launcher::pad
{
    namespace
    {
        using keyboard::Control;

        constexpr float kWidth = 200, kHeight = 200;

        // Where the inputs are, in units.
        struct Circle
        {
            float x, y, r;
        };
        struct Pill
        {
            float x, y, rx, ry;
        };
        // Front view controls (y = 67..198).
        constexpr Circle kLeftStick{ 47, 102, 16.5f }, kRightStick{ 126, 134, 16.5f }, kDpad{ 74, 134, 15.0f }, kGuide{ 100, 99, 8.8f };
        constexpr Pill kBack{ 79.5f, 100.5f, 5.2f, 3.3f }, kStart{ 120.5f, 100.5f, 5.2f, 3.3f };
        constexpr float kFaceX = 153, kFaceY = 102, kFaceStep = 12.0f, kFaceR = 6.6f;
        constexpr Circle kFace[4] = { { kFaceX, kFaceY + kFaceStep, kFaceR }, { kFaceX + kFaceStep, kFaceY, kFaceR }, { kFaceX - kFaceStep, kFaceY, kFaceR },
            { kFaceX, kFaceY - kFaceStep, kFaceR } }; // A, B, X, Y
        constexpr float kCapR = 11.0f, kArm = 4.3f; // a stick's cap; half the D-pad cross's arm's width

        // The colors a part is drawn in.
        struct Paint
        {
            COLORREF body, edge, well, cap, bumper, trigger, silver, silverDark, glyph, faint, lit, unlit;
        };

        Paint PaintOf(const theme::Palette& c)
        {
            if (c.highContrast)
                return { c.background, c.text, c.background, c.background, c.background, c.background, c.background, c.background, c.text,
                    c.faint, c.selection, c.background };
            if (c.dark)
                return { RGB(0x16, 0x2A, 0x36), RGB(0x3D, 0x62, 0x76), RGB(0x0B, 0x17, 0x20), RGB(0x31, 0x52, 0x65), RGB(0x26, 0x42, 0x52),
                    RGB(0x13, 0x24, 0x30), RGB(0xC6, 0xDC, 0xE8), RGB(0x6E, 0x90, 0xA3), RGB(0x11, 0x20, 0x2B), RGB(0x3F, 0x5A, 0x6B),
                    RGB(0x6F, 0xD6, 0x4F), RGB(0x11, 0x20, 0x2B) };
            return { RGB(0xE8, 0xEF, 0xF7), RGB(0x9E, 0xB2, 0xC8), RGB(0xD2, 0xDE, 0xEC), RGB(0xFF, 0xFF, 0xFF), RGB(0xDC, 0xE6, 0xF2),
                RGB(0xC8, 0xD6, 0xE6), RGB(0xF6, 0xFA, 0xFF), RGB(0xAE, 0xBF, 0xD4), RGB(0x4D, 0x5E, 0x74), RGB(0xB8, 0xC7, 0xD9),
                RGB(0x4C, 0xB8, 0x2E), RGB(0xCC, 0xD8, 0xE6) };
        }

        // The face buttons' gems: A green, B red, X blue, Y yellow, brighter on dark.
        COLORREF Gem(int face, bool dark)
        {
            constexpr COLORREF light[4] = { RGB(0x3E, 0x9E, 0x34), RGB(0xC9, 0x2E, 0x2E), RGB(0x2B, 0x6C, 0xD4), RGB(0xE0, 0xA8, 0x00) };
            constexpr COLORREF darkened[4] = { RGB(0x52, 0xB8, 0x45), RGB(0xE0, 0x45, 0x45), RGB(0x4A, 0x88, 0xEE), RGB(0xF0, 0xBC, 0x1A) };
            return (dark ? darkened : light)[face];
        }

        Gdiplus::Color Gp(COLORREF color, BYTE alpha = 255)
        {
            return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
        }

        COLORREF Mix(COLORREF a, COLORREF b, float t)
        {
            const auto mix = [t](int x, int y) { return BYTE(std::lround(x + (y - x) * t)); };
            return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
        }

        void AddRoundedRect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& r, float radius)
        {
            const float rad = std::min(radius, std::min(r.Width, r.Height) * 0.5f);
            const float d = 2 * rad;
            path.AddArc(r.X, r.Y, d, d, 180, 90);
            path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
            path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
            path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
            path.CloseFigure();
        }

        // Top/shoulder view: the Xbox 360 top housing silhouette (y = 14..48), with rounded shoulders and subtle center dip.
        void AddTopShell(Gdiplus::GraphicsPath& path)
        {
            const Gdiplus::PointF points[] = {
                { 100, 15 },
                { 130, 15 }, { 164, 17 }, { 182, 23 },
                { 191, 26 }, { 193, 39 }, { 183, 44 },
                { 165, 48 }, { 132, 48 }, { 100, 47 },
                { 68, 48 }, { 35, 48 }, { 17, 44 },
                { 7, 39 }, { 9, 26 }, { 18, 23 },
                { 36, 17 }, { 70, 15 }, { 100, 15 },
            };
            path.AddBeziers(points, int(std::size(points)));
            path.CloseFigure();
        }

        // Top/shoulder view: the battery-pack hump peeking behind the center top edge.
        void AddBatteryHump(Gdiplus::GraphicsPath& path)
        {
            const Gdiplus::PointF points[] = {
                { 72, 16 },
                { 74, 8 }, { 80, 5 }, { 100, 5 },
                { 120, 5 }, { 126, 8 }, { 128, 16 },
                { 112, 16 }, { 88, 16 }, { 72, 16 },
            };
            path.AddBeziers(points, int(std::size(points)));
            path.CloseFigure();
        }

        // Top/shoulder view: broad curved shoulder bumper (LB left, RB right) sitting along the front of the top housing.
        void AddBumper(Gdiplus::GraphicsPath& path, bool right)
        {
            Gdiplus::PointF points[] = {
                { 18, 34 }, { 22, 28 }, { 38, 27 }, { 68, 27 },
                { 74, 27 }, { 75, 41 }, { 68, 42 },
                { 40, 42 }, { 22, 42 }, { 18, 39 },
                { 16, 37 }, { 16, 35 }, { 18, 34 },
            };
            if (right)
            {
                for (Gdiplus::PointF& p : points)
                    p.X = kWidth - p.X;
            }
            path.AddBeziers(points, int(std::size(points)));
            path.CloseFigure();
        }

        // Top/shoulder view: tapered trigger paddle (LT left, RT right) rising cleanly behind the bumper.
        void AddTrigger(Gdiplus::GraphicsPath& path, bool right)
        {
            Gdiplus::PointF points[] = {
                { 26, 22 }, { 27, 10 }, { 31, 4 }, { 45, 3 },
                { 59, 3 }, { 64, 7 }, { 65, 22 },
                { 52, 23 }, { 38, 23 }, { 26, 22 },
            };
            if (right)
            {
                for (Gdiplus::PointF& p : points)
                    p.X = kWidth - p.X;
            }
            path.AddBeziers(points, int(std::size(points)));
            path.CloseFigure();
        }

        // Front view: authentic Xbox 360 silhouette — shallow center saddle dip between rounded shoulder humps,
        // slender outward-sweeping grips, and a deep smooth bottom arch.
        void AddBody(Gdiplus::GraphicsPath& path)
        {
            const Gdiplus::PointF points[] = {
                { 100, 76 },
                { 118, 76 }, { 136, 67 }, { 154, 67 },
                { 170, 67 }, { 180, 77 }, { 186, 94 },
                { 193, 114 }, { 196, 142 }, { 192, 168 },
                { 189, 184 }, { 177, 198 }, { 164, 196 },
                { 154, 194 }, { 145, 178 }, { 135, 166 },
                { 126, 157 }, { 114, 155 }, { 100, 155 },
                { 86, 155 }, { 74, 157 }, { 65, 166 },
                { 55, 178 }, { 46, 194 }, { 36, 196 },
                { 23, 198 }, { 11, 184 }, { 8, 168 },
                { 4, 142 }, { 7, 114 }, { 14, 94 },
                { 20, 77 }, { 30, 67 }, { 46, 67 },
                { 64, 67 }, { 82, 76 }, { 100, 76 },
            };
            path.AddBeziers(points, int(std::size(points)));
            path.CloseFigure();
        }

        void AddCircle(Gdiplus::GraphicsPath& path, const Circle& c, float grow = 0)
        {
            path.AddEllipse(c.x - c.r - grow, c.y - c.r - grow, 2 * (c.r + grow), 2 * (c.r + grow));
        }

        // A horizontal stadium/pill shape (Back, Start).
        void AddPill(Gdiplus::GraphicsPath& path, const Pill& p, float grow = 0)
        {
            const float ry = p.ry + grow;
            const float straight = std::max(0.0f, p.rx - p.ry);
            path.AddArc(p.x - straight - ry, p.y - ry, 2 * ry, 2 * ry, 90, 180);
            path.AddArc(p.x + straight - ry, p.y - ry, 2 * ry, 2 * ry, 270, 180);
            path.CloseFigure();
        }

        // A quarter of a stick's well, around its cap: up, down, left, right.
        void AddQuarter(Gdiplus::GraphicsPath& path, const Circle& well, int direction)
        {
            const float start[4] = { 225, 45, 135, 315 }; // GDI+'s angles, clockwise from +x
            const float inner = kCapR + 0.8f, outer = well.r;
            path.AddArc(well.x - outer, well.y - outer, 2 * outer, 2 * outer, start[direction], 90);
            path.AddArc(well.x - inner, well.y - inner, 2 * inner, 2 * inner, start[direction] + 90, -90);
            path.CloseFigure();
        }

        // An arm of the D-pad's cross: up, down, left, right (outer tip softly rounded).
        void AddArm(Gdiplus::GraphicsPath& path, int direction)
        {
            const float reach = kDpad.r - 2.6f, tip = 1.6f;
            const float d = 2 * tip;
            switch (direction)
            {
            case 0: // up
                path.AddArc(kDpad.x - kArm, kDpad.y - reach, d, d, 180, 90);
                path.AddArc(kDpad.x + kArm - d, kDpad.y - reach, d, d, 270, 90);
                path.AddLine(kDpad.x + kArm, kDpad.y - kArm, kDpad.x - kArm, kDpad.y - kArm);
                break;
            case 1: // down
                path.AddLine(kDpad.x - kArm, kDpad.y + kArm, kDpad.x + kArm, kDpad.y + kArm);
                path.AddArc(kDpad.x + kArm - d, kDpad.y + reach - d, d, d, 0, 90);
                path.AddArc(kDpad.x - kArm, kDpad.y + reach - d, d, d, 90, 90);
                break;
            case 2: // left
                path.AddLine(kDpad.x - kArm, kDpad.y - kArm, kDpad.x - kArm, kDpad.y + kArm);
                path.AddArc(kDpad.x - reach, kDpad.y + kArm - d, d, d, 90, 90);
                path.AddArc(kDpad.x - reach, kDpad.y - kArm, d, d, 180, 90);
                break;
            default: // right
                path.AddArc(kDpad.x + reach - d, kDpad.y - kArm, d, d, 270, 90);
                path.AddArc(kDpad.x + reach - d, kDpad.y + kArm - d, d, d, 0, 90);
                path.AddLine(kDpad.x + kArm, kDpad.y + kArm, kDpad.x + kArm, kDpad.y - kArm);
                break;
            }
            path.CloseFigure();
        }

        // The unified D-pad cross outline with rounded outer tips.
        void AddCross(Gdiplus::GraphicsPath& path)
        {
            const float r = kDpad.r - 2.6f, a = kArm, tip = 1.6f, d = 2 * tip;
            path.AddArc(kDpad.x - a, kDpad.y - r, d, d, 180, 90);
            path.AddArc(kDpad.x + a - d, kDpad.y - r, d, d, 270, 90);
            path.AddLine(kDpad.x + a, kDpad.y - a, kDpad.x + r - tip, kDpad.y - a);
            path.AddArc(kDpad.x + r - d, kDpad.y - a, d, d, 270, 90);
            path.AddArc(kDpad.x + r - d, kDpad.y + a - d, d, d, 0, 90);
            path.AddLine(kDpad.x + a, kDpad.y + a, kDpad.x + a, kDpad.y + r - tip);
            path.AddArc(kDpad.x + a - d, kDpad.y + r - d, d, d, 0, 90);
            path.AddArc(kDpad.x - a, kDpad.y + r - d, d, d, 90, 90);
            path.AddLine(kDpad.x - a, kDpad.y + a, kDpad.x - r + tip, kDpad.y + a);
            path.AddArc(kDpad.x - r, kDpad.y + a - d, d, d, 90, 90);
            path.AddArc(kDpad.x - r, kDpad.y - a, d, d, 180, 90);
            path.AddLine(kDpad.x - a, kDpad.y - a, kDpad.x - a, kDpad.y - r + tip);
            path.CloseFigure();
        }

        // The shape of an input, in units, to fill or outline (the D-pad's and the sticks' directions their parts).
        void AddInput(Gdiplus::GraphicsPath& path, Control control)
        {
            switch (control)
            {
            case keyboard::kA:
            case keyboard::kB:
            case keyboard::kX:
            case keyboard::kY:
                AddCircle(path, kFace[control - keyboard::kA]);
                break;
            case keyboard::kLB:
            case keyboard::kRB:
                AddBumper(path, control == keyboard::kRB);
                break;
            case keyboard::kLT:
            case keyboard::kRT:
                AddTrigger(path, control == keyboard::kRT);
                break;
            case keyboard::kBack:
                AddPill(path, kBack);
                break;
            case keyboard::kStart:
                AddPill(path, kStart);
                break;
            case keyboard::kDpadUp:
            case keyboard::kDpadDown:
            case keyboard::kDpadLeft:
            case keyboard::kDpadRight:
                AddArm(path, control - keyboard::kDpadUp);
                break;
            case keyboard::kLeftStickClick:
                AddCircle(path, { kLeftStick.x, kLeftStick.y, kCapR });
                break;
            case keyboard::kRightStickClick:
                AddCircle(path, { kRightStick.x, kRightStick.y, kCapR });
                break;
            default:
                if (control >= keyboard::kLeftStickUp && control <= keyboard::kLeftStickRight)
                    AddQuarter(path, kLeftStick, control - keyboard::kLeftStickUp);
                else if (control >= keyboard::kRightStickUp && control <= keyboard::kRightStickRight)
                    AddQuarter(path, kRightStick, control - keyboard::kRightStickUp);
                break;
            }
        }

        // A mark around an input, just outside its shape, which shows whatever its color: a ring around a button or a
        // stick's cap, a pill around Back/Start, an arc outside a stick's quarter, a rounded box around a D-pad arm, a
        // bumper's or a trigger's own outline.
        void AddMark(Gdiplus::GraphicsPath& path, Control control)
        {
            constexpr float gap = 2.3f;
            switch (control)
            {
            case keyboard::kA:
            case keyboard::kB:
            case keyboard::kX:
            case keyboard::kY:
                AddCircle(path, kFace[control - keyboard::kA], gap);
                return;
            case keyboard::kBack:
                AddPill(path, kBack, gap - 0.3f);
                return;
            case keyboard::kStart:
                AddPill(path, kStart, gap - 0.3f);
                return;
            case keyboard::kLeftStickClick:
                AddCircle(path, { kLeftStick.x, kLeftStick.y, kCapR }, gap - 0.8f);
                return;
            case keyboard::kRightStickClick:
                AddCircle(path, { kRightStick.x, kRightStick.y, kCapR }, gap - 0.8f);
                return;
            case keyboard::kDpadUp:
            case keyboard::kDpadDown:
            case keyboard::kDpadLeft:
            case keyboard::kDpadRight:
            {
                Gdiplus::GraphicsPath arm;
                AddArm(arm, control - keyboard::kDpadUp);
                Gdiplus::RectF box;
                arm.GetBounds(&box);
                box.Inflate(1.5f, 1.5f);
                AddRoundedRect(path, box, 2.2f);
                return;
            }
            default:
                break;
            }
            for (const auto& [well, first] : { std::pair{ kLeftStick, keyboard::kLeftStickUp }, std::pair{ kRightStick, keyboard::kRightStickUp } })
            {
                if (control >= first && control < first + 4)
                {
                    const float start[4] = { 225, 45, 135, 315 }, r = well.r + gap;
                    path.AddArc(well.x - r, well.y - r, 2 * r, 2 * r, start[control - first] + 4, 82);
                    return;
                }
            }
            AddInput(path, control); // a bumper or a trigger
        }

        void FillPath(Gdiplus::Graphics& g, const Gdiplus::GraphicsPath& path, COLORREF color, BYTE alpha = 255)
        {
            Gdiplus::SolidBrush brush(Gp(color, alpha));
            g.FillPath(&brush, &path);
        }

        void DrawPath(Gdiplus::Graphics& g, const Gdiplus::GraphicsPath& path, COLORREF color, float width, BYTE alpha = 255)
        {
            Gdiplus::Pen pen(Gp(color, alpha), width);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            g.DrawPath(&pen, &path);
        }

        // A crisp triangle pointing left or right inside a pill (Back, Start).
        void DrawArrow(Gdiplus::Graphics& g, const Pill& p, bool right, COLORREF color)
        {
            const float w = p.ry * 0.62f, h = p.ry * 0.56f, x = p.x + (right ? 0.5f : -0.5f);
            const Gdiplus::PointF points[3] = { { x + (right ? w : -w), p.y }, { x - (right ? w * 0.85f : -w * 0.85f), p.y - h },
                { x - (right ? w * 0.85f : -w * 0.85f), p.y + h } };
            Gdiplus::SolidBrush brush(Gp(color));
            g.FillPolygon(&brush, points, 3);
        }
    }

    namespace
    {
        // GDI+, started once.
        bool Started()
        {
            static const bool started = [] {
                Gdiplus::GdiplusStartupInput input;
                ULONG_PTR token = 0;
                return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
            }();
            return started;
        }
    }

    SIZE Size(UINT dpi)
    {
        return SIZE{ MulDiv(int(kWidth), int(dpi), 96), MulDiv(int(kHeight), int(dpi), 96) };
    }

    void Draw(HDC dc, POINT origin, const Look& look)
    {
        if (!Started())
            return;
        const theme::Palette& c = theme::Colors();
        const Paint paint = PaintOf(c);
        const float k = float(look.dpi) / 96.0f, line = std::max(1.0f, k);
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.TranslateTransform(float(origin.x), float(origin.y));
        g.ScaleTransform(k, k);
        const float hairline = line / k; // a pixel or so, in units

        const auto shapeOf = [](Control control) {
            auto path = std::make_unique<Gdiplus::GraphicsPath>();
            AddInput(*path, control);
            return path;
        };
        // An input's fill: dimmed where the game doesn't offer it, filled red while it's being given a key.
        const auto fillOf = [&](Control control, COLORREF normal) {
            if (!keyboard::Offered(control))
                return Mix(normal, look.backdrop, 0.55f);
            if (control == look.choosing)
                return c.highContrast ? c.selection : c.primary;
            if (control == look.hot)
                return c.highContrast ? normal : Mix(normal, c.dark ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x9A, 0xA0, 0xA8), c.dark ? 0.12f : 0.18f);
            return normal;
        };

        Gdiplus::FontFamily family(L"Segoe UI");
        const auto drawShoulderLabel = [&](const Gdiplus::GraphicsPath& shape, const wchar_t* label, Control control, float dy = 0.0f) {
            Gdiplus::RectF box;
            shape.GetBounds(&box);
            box.Y += dy;
            Gdiplus::GraphicsPath text;
            Gdiplus::StringFormat format;
            format.SetAlignment(Gdiplus::StringAlignmentCenter);
            format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            text.AddString(label, -1, &family, Gdiplus::FontStyleBold, 7.6f, box, &format);
            const bool offered = keyboard::Offered(control);
            COLORREF color = c.highContrast ? (control == look.choosing ? c.selectionText : c.text)
                : control == look.choosing  ? c.primaryText
                : offered                   ? (c.dark ? RGB(0xD2, 0xD6, 0xDC) : RGB(0x46, 0x4B, 0x54))
                                            : paint.faint;
            FillPath(g, text, color, offered ? 235 : 150);
        };

        // --- Top / shoulder view (y = 3..48): battery hump, triggers (LT/RT), top shell, bumpers (LB/RB) ---
        if (!c.highContrast)
        {
            Gdiplus::GraphicsPath battery;
            AddBatteryHump(battery);
            FillPath(g, battery, Mix(paint.well, paint.body, 0.35f));
            DrawPath(g, battery, paint.edge, hairline);
        }
        for (const auto& [trigger, label] : { std::pair{ keyboard::kLT, L"LT" }, std::pair{ keyboard::kRT, L"RT" } })
        {
            const auto path = shapeOf(trigger);
            const COLORREF fill = fillOf(trigger, paint.trigger);
            if (fill != paint.trigger || c.highContrast)
                FillPath(g, *path, fill);
            else
            {
                Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(0, 3), Gdiplus::PointF(0, 23),
                    Gp(Mix(paint.trigger, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.09f : 0.16f)), Gp(Mix(paint.trigger, RGB(0, 0, 0), 0.12f)));
                g.FillPath(&brush, path.get());
            }
            DrawPath(g, *path, keyboard::Offered(trigger) ? paint.edge : paint.faint, hairline);
            drawShoulderLabel(*path, label, trigger, -1.5f);
        }

        {
            Gdiplus::GraphicsPath topShell;
            AddTopShell(topShell);
            if (c.highContrast)
                FillPath(g, topShell, paint.body);
            else
            {
                Gdiplus::LinearGradientBrush shell(Gdiplus::PointF(0, 15), Gdiplus::PointF(0, 48),
                    Gp(Mix(paint.body, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.06f : 0.35f)), Gp(Mix(paint.body, RGB(0, 0, 0), c.dark ? 0.10f : 0.06f)));
                g.FillPath(&shell, &topShell);
                // Central charge/cable port recess and tiny wireless sync button.
                Gdiplus::GraphicsPath chargePort;
                AddRoundedRect(chargePort, Gdiplus::RectF(89.0f, 18.0f, 22.0f, 5.2f), 2.0f);
                FillPath(g, chargePort, paint.well);
                DrawPath(g, chargePort, paint.edge, hairline * 0.85f);
                Gdiplus::GraphicsPath syncBtn;
                AddCircle(syncBtn, { 117.5f, 20.6f, 2.0f });
                FillPath(g, syncBtn, paint.cap);
                DrawPath(g, syncBtn, paint.edge, hairline * 0.8f);
            }
            DrawPath(g, topShell, paint.edge, hairline * 1.15f);
        }

        for (const auto& [bumper, label] : { std::pair{ keyboard::kLB, L"LB" }, std::pair{ keyboard::kRB, L"RB" } })
        {
            const auto path = shapeOf(bumper);
            const COLORREF fill = fillOf(bumper, paint.bumper);
            if (fill != paint.bumper || c.highContrast)
                FillPath(g, *path, fill);
            else
            {
                Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(0, 27), Gdiplus::PointF(0, 43),
                    Gp(Mix(paint.bumper, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.10f : 0.25f)), Gp(Mix(paint.bumper, RGB(0, 0, 0), 0.10f)));
                g.FillPath(&brush, path.get());
            }
            DrawPath(g, *path, keyboard::Offered(bumper) ? paint.edge : paint.faint, hairline);
            drawShoulderLabel(*path, label, bumper);
        }

        // --- Front view (y = 67..198): Xbox 360 body, sticks, D-pad, Guide, Back/Start, face buttons ---
        Gdiplus::GraphicsPath body;
        AddBody(body);
        if (c.highContrast)
            FillPath(g, body, paint.body);
        else
        {
            Gdiplus::LinearGradientBrush shell(Gdiplus::PointF(0, 67), Gdiplus::PointF(0, 198),
                Gp(Mix(paint.body, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.06f : 0.35f)), Gp(Mix(paint.body, RGB(0, 0, 0), c.dark ? 0.10f : 0.06f)));
            g.FillPath(&shell, &body);
            // Subtle Xbox 360 inner grip contour seams and bottom headset port notch.
            const COLORREF seam = Mix(paint.edge, paint.body, 0.55f);
            for (const bool right : { false, true })
            {
                Gdiplus::PointF curve[] = { { 18, 118 }, { 22, 142 }, { 32, 166 }, { 43, 182 } };
                if (right)
                {
                    for (Gdiplus::PointF& p : curve)
                        p.X = kWidth - p.X;
                }
                Gdiplus::GraphicsPath contour;
                contour.AddBeziers(curve, 4);
                DrawPath(g, contour, seam, hairline * 0.9f, 150);
            }
            Gdiplus::GraphicsPath port;
            AddRoundedRect(port, Gdiplus::RectF(92.5f, 152.0f, 15.0f, 3.2f), 1.4f);
            FillPath(g, port, Mix(paint.well, paint.body, 0.35f));
        }
        DrawPath(g, body, paint.edge, hairline * 1.2f);

        // The sticks: each a recessed well, its quarters the directions, the concave cap with 4 rim dots its click.
        for (const auto& [well, first] : { std::pair{ kLeftStick, keyboard::kLeftStickUp }, std::pair{ kRightStick, keyboard::kRightStickUp } })
        {
            Gdiplus::GraphicsPath hole;
            AddCircle(hole, well);
            FillPath(g, hole, paint.well);
            DrawPath(g, hole, paint.edge, hairline);
            for (int direction = 0; direction < 4; direction++)
            {
                const Control control = Control(first + direction);
                const COLORREF fill = fillOf(control, paint.well);
                if (fill != paint.well)
                    FillPath(g, *shapeOf(control), fill);
            }
            const Control click = Control(first + 4);
            const COLORREF capFill = fillOf(click, paint.cap);
            Gdiplus::GraphicsPath cap;
            AddCircle(cap, { well.x, well.y, kCapR });
            if (capFill != paint.cap || c.highContrast)
                FillPath(g, cap, capFill);
            else
            {
                Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(well.x, well.y - kCapR), Gdiplus::PointF(well.x, well.y + kCapR),
                    Gp(Mix(paint.cap, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.08f : 0.0f)), Gp(Mix(paint.cap, RGB(0, 0, 0), c.dark ? 0.14f : 0.09f)));
                g.FillPath(&brush, &cap);
            }
            DrawPath(g, cap, keyboard::Offered(click) ? paint.edge : paint.faint, hairline);
            Gdiplus::GraphicsPath dimple;
            AddCircle(dimple, { well.x, well.y, kCapR * 0.64f });
            if (!c.highContrast && capFill == paint.cap)
                FillPath(g, dimple, Mix(paint.cap, RGB(0, 0, 0), c.dark ? 0.12f : 0.05f));
            DrawPath(g, dimple, Mix(paint.edge, capFill, 0.45f), hairline);
            // The Xbox 360 thumbstick's 4 small tactile dots along the outer rim (N, S, E, W).
            const float dotR = kCapR * 0.81f;
            const COLORREF dotColor = c.highContrast ? paint.edge : Mix(paint.edge, capFill, 0.35f);
            const Gdiplus::PointF dots[4] = { { well.x, well.y - dotR }, { well.x, well.y + dotR }, { well.x - dotR, well.y }, { well.x + dotR, well.y } };
            for (const Gdiplus::PointF& d : dots)
            {
                Gdiplus::GraphicsPath dot;
                AddCircle(dot, { d.X, d.Y, 0.9f });
                FillPath(g, dot, dotColor);
            }
        }

        // The D-pad: cupped circular dish with subtle diagonal valleys, and a rounded-arm cross on it.
        Gdiplus::GraphicsPath disc;
        AddCircle(disc, kDpad);
        if (c.highContrast)
            FillPath(g, disc, paint.well);
        else
        {
            Gdiplus::LinearGradientBrush dish(Gdiplus::PointF(kDpad.x, kDpad.y - kDpad.r), Gdiplus::PointF(kDpad.x, kDpad.y + kDpad.r),
                Gp(Mix(paint.well, RGB(0, 0, 0), c.dark ? 0.15f : 0.06f)), Gp(Mix(paint.well, RGB(0xFF, 0xFF, 0xFF), c.dark ? 0.05f : 0.25f)));
            g.FillPath(&dish, &disc);
            // Subtle 45-degree diagonal lines hinting at the 360's 8-way rocking disc.
            const float r0 = kArm * 1.45f, r1 = kDpad.r - 2.2f, inv = 0.70710678f;
            Gdiplus::Pen diag(Gp(Mix(paint.edge, paint.well, 0.5f), 140), hairline * 0.85f);
            for (const float sx : { -1.0f, 1.0f })
            {
                for (const float sy : { -1.0f, 1.0f })
                    g.DrawLine(&diag, kDpad.x + sx * r0 * inv, kDpad.y + sy * r0 * inv, kDpad.x + sx * r1 * inv, kDpad.y + sy * r1 * inv);
            }
        }
        DrawPath(g, disc, paint.edge, hairline);
        Gdiplus::GraphicsPath cross;
        AddCross(cross);
        FillPath(g, cross, paint.cap);
        for (int direction = 0; direction < 4; direction++)
        {
            const Control control = Control(keyboard::kDpadUp + direction);
            const COLORREF fill = fillOf(control, paint.cap);
            if (fill != paint.cap)
                FillPath(g, *shapeOf(control), fill);
        }
        DrawPath(g, cross, paint.edge, hairline);
        if (!c.highContrast)
        {
            Gdiplus::GraphicsPath centerDimple;
            AddCircle(centerDimple, { kDpad.x, kDpad.y, 2.5f });
            DrawPath(g, centerDimple, Mix(paint.edge, paint.cap, 0.55f), hairline * 0.85f);
        }

        // The Guide: recessed bezel, snug 4-quadrant Ring of Light with player 1's lit green, and a metallic chrome dome.
        {
            Gdiplus::GraphicsPath bezel;
            AddCircle(bezel, { kGuide.x, kGuide.y, kGuide.r + 3.4f });
            FillPath(g, bezel, paint.well);
            DrawPath(g, bezel, paint.edge, hairline);
            const float ring = kGuide.r + 1.6f;
            if (!c.highContrast)
            {
                // Soft glow under player 1's lit quadrant.
                Gdiplus::Pen glow(Gp(paint.lit, 70), 3.6f);
                glow.SetStartCap(Gdiplus::LineCapRound);
                glow.SetEndCap(Gdiplus::LineCapRound);
                g.DrawArc(&glow, kGuide.x - ring, kGuide.y - ring, 2 * ring, 2 * ring, 192.0f, 66.0f);
            }
            for (int quarter = 0; quarter < 4; quarter++)
            {
                Gdiplus::Pen pen(Gp(quarter == 0 ? paint.lit : paint.unlit), 2.0f);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                g.DrawArc(&pen, kGuide.x - ring, kGuide.y - ring, 2 * ring, 2 * ring, 180.0f + 90.0f * quarter + 12.0f, 66.0f);
            }
            Gdiplus::GraphicsPath button;
            AddCircle(button, { kGuide.x, kGuide.y, kGuide.r - 0.5f });
            if (c.highContrast)
                FillPath(g, button, paint.silver);
            else
            {
                Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(kGuide.x, kGuide.y - kGuide.r), Gdiplus::PointF(kGuide.x, kGuide.y + kGuide.r),
                    Gp(Mix(paint.silver, RGB(0xFF, 0xFF, 0xFF), 0.35f)), Gp(paint.silverDark));
                g.FillPath(&brush, &button);
                // Subtle dome specular highlight.
                Gdiplus::GraphicsPath gloss;
                gloss.AddEllipse(kGuide.x - 4.4f, kGuide.y - 6.2f, 8.8f, 4.2f);
                FillPath(g, gloss, RGB(0xFF, 0xFF, 0xFF), c.dark ? 70 : 120);
            }
            DrawPath(g, button, paint.edge, hairline);
            Gdiplus::GraphicsPath inner;
            AddCircle(inner, { kGuide.x, kGuide.y, kGuide.r * 0.62f });
            DrawPath(g, inner, Mix(paint.silverDark, paint.silver, 0.35f), hairline);
        }

        // Back and Start: horizontal silver pill buttons flanking the Guide, marked with crisp arrows.
        for (const auto& [where, control] : { std::pair{ kBack, keyboard::kBack }, std::pair{ kStart, keyboard::kStart } })
        {
            Gdiplus::GraphicsPath button;
            AddPill(button, where);
            const COLORREF fill = fillOf(control, paint.silver);
            if (fill != paint.silver || c.highContrast)
                FillPath(g, button, fill);
            else
            {
                Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(where.x, where.y - where.ry), Gdiplus::PointF(where.x, where.y + where.ry),
                    Gp(Mix(paint.silver, RGB(0xFF, 0xFF, 0xFF), 0.25f)), Gp(paint.silverDark));
                g.FillPath(&brush, &button);
            }
            DrawPath(g, button, keyboard::Offered(control) ? paint.edge : paint.faint, hairline);
            DrawArrow(g, where, control == keyboard::kStart,
                control == look.choosing && !c.highContrast ? c.primaryText : keyboard::Offered(control) ? paint.glyph : paint.faint);
        }

        // The face buttons: recessed collars + glossy acrylic gems in their colors, each with its letter.
        for (int face = 0; face < 4; face++)
        {
            const Control control = Control(keyboard::kA + face);
            const Circle& where = kFace[face];
            if (!c.highContrast)
            {
                Gdiplus::GraphicsPath collar;
                AddCircle(collar, where, 1.0f);
                FillPath(g, collar, paint.well);
            }
            Gdiplus::GraphicsPath gem;
            AddCircle(gem, where);
            const bool offered = keyboard::Offered(control);
            COLORREF color = c.highContrast ? c.background : Gem(face, c.dark);
            if (!offered)
                color = Mix(color, look.backdrop, 0.6f);
            if (control == look.choosing)
                color = c.highContrast ? c.selection : c.primary;
            else if (control == look.hot && !c.highContrast)
                color = Mix(color, RGB(0xFF, 0xFF, 0xFF), 0.18f);
            if (c.highContrast)
                FillPath(g, gem, color);
            else
            {
                // A glossy dome: lighter at its top left, deeper toward the rim.
                Gdiplus::PathGradientBrush brush(&gem);
                brush.SetCenterPoint(Gdiplus::PointF(where.x - where.r * 0.30f, where.y - where.r * 0.38f));
                brush.SetCenterColor(Gp(Mix(color, RGB(0xFF, 0xFF, 0xFF), 0.38f)));
                Gdiplus::Color around = Gp(Mix(color, RGB(0, 0, 0), 0.18f));
                int count = 1;
                brush.SetSurroundColors(&around, &count);
                g.FillPath(&brush, &gem);
                if (control != look.choosing)
                {
                    Gdiplus::GraphicsPath specular;
                    specular.AddEllipse(where.x - where.r * 0.52f, where.y - where.r * 0.78f, where.r * 1.04f, where.r * 0.52f);
                    FillPath(g, specular, RGB(0xFF, 0xFF, 0xFF), offered ? 85 : 40);
                }
            }
            DrawPath(g, gem, c.highContrast ? c.text : Mix(color, RGB(0, 0, 0), 0.35f), hairline);
            const wchar_t letter[2] = { L"ABXY"[face], 0 };
            Gdiplus::GraphicsPath text;
            Gdiplus::StringFormat format;
            format.SetAlignment(Gdiplus::StringAlignmentCenter);
            format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            text.AddString(letter, 1, &family, Gdiplus::FontStyleBold, 8.8f, Gdiplus::RectF(where.x - where.r, where.y - where.r + 0.4f, 2 * where.r, 2 * where.r), &format);
            FillPath(g, text, c.highContrast ? (control == look.choosing ? c.selectionText : c.text) : RGB(0xFF, 0xFF, 0xFF), offered ? 255 : 170);
        }

        // The input being given a key (filled above) and the focused row's, marked around: the first in the main button's
        // color (the highlight in a high contrast theme), the other in the focus ring's.
        const std::pair<Control, COLORREF> marks[2] = { { look.focus == look.choosing ? keyboard::kControls : look.focus, c.focus },
            { look.choosing, c.highContrast ? c.selection : c.primary } };
        for (const auto& [control, color] : marks)
        {
            if (control == keyboard::kControls)
                continue;
            Gdiplus::GraphicsPath mark;
            AddMark(mark, control);
            Gdiplus::Pen pen(Gp(color), std::max(1.6f, 2.0f * line / k));
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            g.DrawPath(&pen, &mark);
        }
    }

    Control At(POINT point, UINT dpi)
    {
        const float k = float(dpi) / 96.0f, x = float(point.x) / k, y = float(point.y) / k;
        const auto offered = [](Control control) { return keyboard::Offered(control) ? control : keyboard::kControls; };
        const auto within = [&](const Circle& c, float grow) { return std::hypot(x - c.x, y - c.y) <= c.r + grow; };
        const auto withinPill = [&](const Pill& p, float grow) {
            const float straight = std::max(0.0f, p.rx - p.ry);
            const float dx = std::max(0.0f, std::abs(x - p.x) - straight);
            const float dy = y - p.y;
            return std::hypot(dx, dy) <= p.ry + grow;
        };
        // The direction of the quarter around a center: up, down, left, right.
        const auto quarter = [&](const Circle& c) {
            const float dx = x - c.x, dy = y - c.y;
            return std::abs(dy) >= std::abs(dx) ? (dy < 0 ? 0 : 1) : (dx < 0 ? 2 : 3);
        };
        for (int face = 0; face < 4; face++)
        {
            if (within(kFace[face], 2.5f))
                return offered(Control(keyboard::kA + face));
        }
        if (withinPill(kBack, 2.5f))
            return offered(keyboard::kBack);
        if (withinPill(kStart, 2.5f))
            return offered(keyboard::kStart);
        for (const auto& [well, first] : { std::pair{ kLeftStick, keyboard::kLeftStickUp }, std::pair{ kRightStick, keyboard::kRightStickUp } })
        {
            if (!within(well, 2.5f))
                continue;
            if (std::hypot(x - well.x, y - well.y) <= (well.r + 2.5f) / 3)
                return offered(Control(first + 4));
            return offered(Control(first + quarter(well)));
        }
        if (within(kDpad, 2.5f))
        {
            if (std::hypot(x - kDpad.x, y - kDpad.y) < 2.5f)
                return keyboard::kControls;
            return offered(Control(keyboard::kDpadUp + quarter(kDpad)));
        }
        // The bumpers and the triggers, their shapes a little larger: a wide pen's outline, or inside.
        if (!Started())
            return keyboard::kControls;
        for (const Control control : { keyboard::kLB, keyboard::kRB, keyboard::kLT, keyboard::kRT })
        {
            Gdiplus::GraphicsPath path;
            AddInput(path, control);
            Gdiplus::Pen pen(Gdiplus::Color(255, 0, 0, 0), 5.0f);
            if (path.IsVisible(x, y) || path.IsOutlineVisible(x, y, &pen))
                return offered(control);
        }
        return keyboard::kControls;
    }
}
