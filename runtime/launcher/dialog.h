#pragma once

// What the launcher's three windows (window.cpp, options.cpp, achievements.cpp) share: their fonts, a path cut to fit,
// the file dialog that asks for a disc image, and the loop of a window shown as a dialog over another.
#include <functional>
#include <string>

#include <windows.h>

namespace launcher::dialog
{
    // The system's message font at a scale (Segoe UI 9 points, at most), the same semibold (group headings), 12 points
    // semibold (a window's heading), and a crisp geometric display font (tabs).
    struct Fonts
    {
        HFONT body = nullptr, semibold = nullptr, heading = nullptr, display = nullptr;
    };
    Fonts MakeFonts(UINT dpi);
    void DeleteFonts(Fonts& fonts);

    // Loads the launcher's multi-resolution icon (resource ID 1) at standard large and small sizes for WNDCLASSEXW.
    void LoadIcons(HINSTANCE instance, HICON& largeIcon, HICON& smallIcon);

    // `path` with its middle left out (...) where it's wider than `width` pixels in `font`: the file's name stays.
    std::wstring CompactPath(HWND window, HFONT font, const std::wstring& path, int width);

    // Asks for a disc image (*.iso) over `owner`, with `title`, starting in `folder` (if it's there). Its path, or empty
    // if none was chosen.
    std::wstring AskForDiscImage(HWND owner, const wchar_t* title, const std::wstring& folder);

    // The keyboard's focus kept as a dialog keeps it. Windows gives a window that's activated (after Alt+Tab, or a dialog
    // or a message box over it closing) the focus itself, and none of its controls, so that Space and the arrows do
    // nothing until Tab. Each window notes the control with the focus after each message of its loop (NoteFocus, which
    // RunModal does), and gives it back when it gets the focus itself (WM_SETFOCUS: RestoreFocus), to the first control in
    // the tab order if that one's hidden or disabled now. Before any control had it, the window keeps it.
    void NoteFocus(HWND window, HWND& focus);
    void RestoreFocus(HWND window, HWND focus);

    // Runs `window` as a dialog over `owner`: `owner` disabled while it's open, `window` shown with the keyboard's focus
    // on `first`, its messages through the dialog keys until `done` is set (its WM_CLOSE) or WM_QUIT comes, then `owner`
    // enabled (so that it's the one activated) and `window` destroyed. A WM_QUIT is posted again, for `owner`'s loop.
    // `focus` is noted after each message (NoteFocus). `take` sees each message before the dialog keys (true: it took
    // it), and `after` runs after each.
    void RunModal(HWND owner, HWND window, HWND first, const bool& done, HWND& focus,
        const std::function<bool(const MSG&)>& take = nullptr, const std::function<void()>& after = nullptr);
}
