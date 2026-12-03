#pragma once

// The launcher's look (window.cpp, options.cpp, achievements.cpp): DOA4-styled metallic Petrol Chrome (dark: petrol
// steel and platinum chrome) or Glacial Steel (light: frost white and blue steel) following Windows' setting for apps
// (Settings > Personalization > Colors), and again when it changes. Its windows keep Windows' own controls, which they draw themselves (their NM_CUSTOMDRAW) with GDI+
// metallic gradients, brushed-silver bands, subtle background watermarks, and inner cards. In a high contrast theme the
// colors are the system's, flat and undecorated. DEBUG_LAUNCHER_THEME=light, dark or contrast chooses one instead.
#include <windows.h>
#include <commctrl.h>

namespace launcher::theme
{
    struct Palette
    {
        COLORREF background; // a window's outer backdrop
        COLORREF caption;    // Windows 11 title bar color
        COLORREF band;       // the band of buttons at its bottom (fallback/key color)
        COLORREF card;       // inner card surface over the watermark
        COLORREF cardEdge;   // inner card border
        COLORREF line;       // lines between parts
        COLORREF heading, text, muted, faint; // a heading, text, labels and notes, what's disabled
        COLORREF button, buttonTop, buttonBottom;
        COLORREF buttonHot, buttonHotTop, buttonHotBottom;
        COLORREF buttonPressed, buttonPressedTop, buttonPressedBottom;
        COLORREF buttonText;
        COLORREF primary, primaryTop, primaryBottom;
        COLORREF primaryHot, primaryHotTop, primaryHotBottom;
        COLORREF primaryPressed, primaryPressedTop, primaryPressedBottom;
        COLORREF primaryEdge, primaryText; // a window's main button
        COLORREF edge, edgeHot; // buttons' borders, or CLR_INVALID for none
        COLORREF track, trackEdge;
        COLORREF segment, segmentTop, segmentBottom, segmentEdge;
        COLORREF segmentHot, segmentText; // a switch's track, its chosen and hovered parts, the chosen's text
        COLORREF field, fieldEdge, fieldFocus;            // a text box's field, its border, and its border with the focus
        COLORREF focus;                                   // the keyboard focus's ring
        COLORREF selection, selectionText, hover;         // a list's chosen row and its text, and the row under the mouse
        bool dark;         // light text on dark: the title bar and the list's scroll bars dark too
        bool highContrast; // a high contrast theme's

        bool operator==(const Palette&) const = default;
    };

    // The colors now: light, dark, or a high contrast theme's.
    const Palette& Colors();
    // After WM_SETTINGCHANGE (Windows' setting for apps, a high contrast theme), WM_SYSCOLORCHANGE or WM_THEMECHANGED:
    // takes the colors again. True if they changed; each window compares them with those it's drawn in, and if they
    // differ styles its frame and draws again.
    bool Refresh();
    // A solid brush of `color`, kept until the colors change (for WM_CTLCOLOR*).
    HBRUSH Brush(COLORREF color);
    // Fills `rect` with `color`.
    void Fill(HDC dc, const RECT& rect, COLORREF color);
    // A rounded rectangle, antialiased (GDI+): filled with `fill` unless it's CLR_INVALID, and with a border `border`
    // pixels wide inside it if `border` > 0.
    void Rounded(HDC dc, const RECT& rect, int radius, COLORREF fill, COLORREF edge = CLR_INVALID, int border = 0);
    // A small triangle pointing up or down, centered in `rect` (a header's sort order).
    void Arrow(HDC dc, const RECT& rect, bool up, COLORREF color);

    // DOA4 atmospheric and metallic surfaces (fall back to flat system colors in high contrast):
    // Brushed-silver/gunmetal horizontal band with subtle horizontal grain and 1px metallic top/bottom rims.
    void DrawBrushedBand(HDC dc, const RECT& rect, UINT dpi);
    enum class HeaderIcon
    {
        kSquare,
        kGear,
        kTrophy,
    };
    // Brushed-silver header strip with a themed icon, chrome-styled title, and optional right-aligned tag.
    void DrawHeaderBar(HDC dc, const RECT& rect, const wchar_t* title, const wchar_t* tag, UINT dpi,
        HeaderIcon icon = HeaderIcon::kSquare);
    // How long the hero banner's petals take to repeat their motion: the clock DrawHeroBanner is given wraps over it.
    constexpr int kHeroLoopSeconds = 3600;
    // Atmospheric hero banner for the main launcher window: a petrol-steel backdrop with a teal glow (dark: Petrol
    // Chrome) or frost white into blue steel (light: Glacial Steel), drifting sakura petals (DOA4's art:
    // GAME_LAUNCHER_ART; `animTime` seconds into their loop, 0 to kHeroLoopSeconds), italicized chrome wordmark,
    // subtitle, and a translucent status pill.
    void DrawHeroBanner(HDC dc, const RECT& rect, const wchar_t* title, const wchar_t* subtitle, const wchar_t* badgeText,
        COLORREF badgeColor, UINT dpi, float animTime = 0.0f);
    // Whether subtle UI animations (e.g. drifting hero petals) should run: false in high contrast or when Windows'
    // "Animation effects" setting is off.
    bool AnimationsEnabled();
    // Subtle background watermark behind the content area (a teal glow and silver-cerulean wave ribbons in dark mode,
    // ice-blue and white ribbon arcs in light: DOA4's art, GAME_LAUNCHER_ART; without it, the plain background).
    void DrawWatermark(HDC dc, const RECT& rect, UINT dpi);
    // Inner card container over the watermark so child controls sit on a crisp, uniform high-contrast surface.
    void DrawCard(HDC dc, const RECT& rect, UINT dpi);
    // Horizontal silver hairline divider that fades softly at its ends.
    void DrawDivider(HDC dc, const RECT& rect);

    // A window's title bar light or dark as the colors are, and on Windows 11 in the window's caption color; the
    // system's in a high contrast theme.
    void StyleFrame(HWND window);
    // A list view in the colors, with Windows' dark styles for its scroll bars, selection and tooltips where it has them
    // (Windows 10 1809 and later), else Explorer's.
    void StyleList(HWND list);
    // A window's own scroll bars (WS_VSCROLL) as a list view's: dark where Windows has its dark styles, else Explorer's.
    void StyleScrollBars(HWND window);

    enum class Kind
    {
        kButton,  // a push button
        kPrimary, // the window's main push button
        kSegment, // a radio button: a part of a switch
        kCheck,   // a check box: its box at the left, its text after it
        kTab,     // a radio button: a tab, its text, the chosen one's with a bar under it
    };
    // Draws a push button, a radio button or a check box for its NM_CUSTOMDRAW over `backdrop`, the color behind it. The
    // result for the notification.
    LRESULT DrawButton(const NMCUSTOMDRAW& draw, Kind kind, COLORREF backdrop, UINT dpi);
    // A switch's track, behind its radio buttons, which sit in it TrackPadding from its edges.
    void DrawTrack(HDC dc, const RECT& rect, UINT dpi);
    // A text box's field, around its edit control, which sits in it FieldPadding from its sides.
    void DrawField(HDC dc, const RECT& rect, bool focused, UINT dpi);

    // The room around things, in pixels at `dpi`: header/hero heights, a control's height, a track's padding around its
    // parts, the room inside a field around its edit control.
    int HeroHeight(UINT dpi);
    int HeaderBarHeight(UINT dpi);
    int ControlHeight(UINT dpi);
    int TrackPadding(UINT dpi);
    int FieldPadding(UINT dpi);
    // A check box's width for its text's: its box, the room after it, the text.
    int CheckWidth(int textWidth, UINT dpi);
}
