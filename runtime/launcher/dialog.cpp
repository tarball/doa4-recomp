// What the launcher's three windows share (dialog.h).
#include "launcher/dialog.h"

#include <cstdlib>
#include <cwchar>
#include <vector>

#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <shobjidl.h>

namespace launcher::dialog
{
    Fonts MakeFonts(UINT dpi)
    {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi);
        LOGFONTW font = metrics.lfMessageFont;
        Fonts fonts;
        fonts.body = CreateFontIndirectW(&font);
        font.lfWeight = FW_SEMIBOLD;
        fonts.semibold = CreateFontIndirectW(&font);
        LOGFONTW display = font;
        wcscpy_s(display.lfFaceName, L"Bahnschrift");
        display.lfWeight = FW_SEMIBOLD;
        fonts.display = CreateFontIndirectW(&display);
        font.lfHeight = MulDiv(font.lfHeight, 4, 3); // 12 points to the message font's 9
        fonts.heading = CreateFontIndirectW(&font);
        return fonts;
    }

    void DeleteFonts(Fonts& fonts)
    {
        for (HFONT* font : { &fonts.body, &fonts.semibold, &fonts.heading, &fonts.display })
        {
            if (*font)
                DeleteObject(*font);
            *font = nullptr;
        }
    }

    void LoadIcons(HINSTANCE instance, HICON& largeIcon, HICON& smallIcon)
    {
        largeIcon = nullptr;
        smallIcon = nullptr;
        if (FAILED(LoadIconMetric(instance, MAKEINTRESOURCEW(1), LIM_LARGE, &largeIcon)))
            largeIcon = LoadIconW(nullptr, IDI_APPLICATION);
        if (FAILED(LoadIconMetric(instance, MAKEINTRESOURCEW(1), LIM_SMALL, &smallIcon)))
            smallIcon = largeIcon;
    }

    std::wstring CompactPath(HWND window, HFONT font, const std::wstring& path, int width)
    {
        std::wstring shown = path;
        if (shown.size() < MAX_PATH)
        {
            shown.resize(MAX_PATH);
            const HDC dc = GetDC(window);
            const HGDIOBJ old = SelectObject(dc, font);
            PathCompactPathW(dc, shown.data(), UINT(width));
            SelectObject(dc, old);
            ReleaseDC(window, dc);
            shown.resize(wcslen(shown.c_str()));
        }
        return shown;
    }

    std::wstring AskForDiscImage(HWND owner, const wchar_t* title, const std::wstring& folder)
    {
        // DEBUG_LAUNCHER_DISC_DIALOG=<disc image>[|<disc image>...] (development): the dialogs answered in turn without
        // being shown, an empty answer a cancel, and every one after the last cancelled: for testing the windows by their
        // messages alone, with no input sent to the system.
        static const std::vector<std::wstring> answers = [] {
            std::vector<std::wstring> list;
            if (const wchar_t* setting = _wgetenv(L"" GAME_PREFIX "_DEBUG_LAUNCHER_DISC_DIALOG"))
            {
                std::wstring rest = setting;
                for (size_t bar; (bar = rest.find(L'|')) != std::wstring::npos; rest.erase(0, bar + 1))
                    list.push_back(rest.substr(0, bar));
                list.push_back(rest);
            }
            return list;
        }();
        if (!answers.empty())
        {
            static size_t asked = 0;
            return asked < answers.size() ? answers[asked++] : std::wstring();
        }
        std::wstring chosen;
        IFileOpenDialog* dialog = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
            return chosen;
        const COMDLG_FILTERSPEC types[] = { { L"Disc images (*.iso)", L"*.iso" }, { L"All files", L"*.*" } };
        dialog->SetFileTypes(2, types);
        dialog->SetTitle(title);
        dialog->SetOkButtonLabel(L"Select");
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        IShellItem* item = nullptr;
        if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item))))
        {
            dialog->SetFolder(item);
            item->Release();
        }
        if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item)))
        {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
            {
                chosen = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dialog->Release();
        return chosen;
    }

    void NoteFocus(HWND window, HWND& focus)
    {
        if (const HWND focused = GetFocus(); focused && focused != window && IsChild(window, focused))
            focus = focused;
    }

    void RestoreFocus(HWND window, HWND focus)
    {
        if (!focus)
            return;
        if (!IsWindow(focus) || !IsChild(window, focus) || !IsWindowVisible(focus) || !IsWindowEnabled(focus))
            focus = GetNextDlgTabItem(window, nullptr, FALSE);
        if (focus)
            SetFocus(focus);
    }

    void RunModal(HWND owner, HWND window, HWND first, const bool& done, HWND& focus, const std::function<bool(const MSG&)>& take,
        const std::function<void()>& after)
    {
        EnableWindow(owner, FALSE);
        ShowWindow(window, SW_SHOW);
        if (first)
            SetFocus(first);
        MSG message{};
        bool quit = false;
        while (!done)
        {
            const BOOL got = GetMessageW(&message, nullptr, 0, 0);
            if (got <= 0)
            {
                quit = got == 0;
                break;
            }
            if (take && take(message))
                continue;
            if (!IsDialogMessageW(window, &message))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            NoteFocus(window, focus);
            if (after)
                after();
        }
        EnableWindow(owner, TRUE);
        DestroyWindow(window);
        if (quit)
            PostQuitMessage(int(message.wParam));
    }
}
