// The launcher's window (window.h). Windows' own controls in the launcher's flat look, light or dark (theme.h), in a
// window laid out at its monitor's scale (per-monitor DPI aware, from the manifest): an area with what's going on and
// the choices, each pair of choices a switch, and a darker band with the buttons: the Options button on its left, and
// the Achievements button beside it once the disc image is ready. The checks run on a thread of their own (Prepare),
// which reports to the window by messages.
#include "launcher/window.h"

#include "launcher/dialog.h"
#include "launcher/theme.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>
#include <commctrl.h>

namespace launcher
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"" GAME_PREFIX "Launcher";
        constexpr wchar_t kTitle[] = L"" GAME_TITLE " Launcher";
        constexpr UINT kReportMessage = WM_APP + 1, kDoneMessage = WM_APP + 2;
        constexpr UINT_PTR kShowTimer = 1, kAnimTimer = 2;
        constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, kExStyle = WS_EX_CONTROLPARENT;

        const wchar_t kNote[] = L"Both players must choose the same mode. Rollback is best over the internet; Lockstep waits for both players "
                                L"every frame.\n\nFor internet play, forward the host's UDP port to the host's PC.";

        enum Id : int
        {
            kHeading = 100,
            kBody,
            kDiscLabel,
            kDiscPath,
            kDiscChange,
            kLocal,
            kNetplay,
            kModeNote,
            kRoleLabel,
            kHost,
            kJoin,
            kHostPortLabel,
            kHostPort,
            kAddressLabel,
            kAddress,
            kJoinPortLabel,
            kJoinPort,
            kFightsLabel,
            kRollback,
            kLockstep,
            kNoteText,
            kOptions,
            kAchievements,
            kPrimary = IDOK,
            kSecondary = IDCANCEL,
        };

        enum class Screen
        {
            kChecking,
            kNeedDisc,
            kReady,
            kFailed,
        };

        // A file as it is now: its size and when it was last written (both 0 where it isn't there).
        struct Stamp
        {
            uint64_t size = 0, written = 0;
            bool operator==(const Stamp&) const = default;
        };
        Stamp StampOf(const std::wstring& path)
        {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
                return {};
            return { uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow,
                uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime };
        }

        // What the worker's check of DOAX2's costumes' disc images found where it failed (CheckSwimsuitDiscs, with the
        // costumes on and a DOAX2 disc image chosen): the two disc images it checked, as they were, its result and
        // problem, and the data folder's disc_checks.txt as the check left it. Play shows that problem without checking
        // them again while they're the same and nothing has been kept since (a check that passed later, such as the
        // Options window's, changes the file): review r8b, L1, since a failure isn't kept in disc_checks.txt, so Play's
        // check read the whole DOAX2 disc image again on this window's thread.
        struct SwimsuitFailure
        {
            launcher::Checked result = launcher::Checked::kPassed; // kPassed: none kept
            std::wstring problem;
            std::wstring doax2, doa4; // full paths
            Stamp doax2Stamp, doa4Stamp, checks;
        };

        // The data folder's disc_checks.txt, where the checks that passed are kept.
        std::wstring DiscChecks(const Folder& folder)
        {
            return Join(folder.data, L"disc_checks.txt");
        }

        struct State
        {
            HWND window = nullptr;
            UINT dpi = 96;
            dialog::Fonts fonts; // its body and heading
            theme::Palette colors{}; // those the window is drawn in
            int heroBottom = 0;      // where the top hero banner ends
            ULONGLONG animStart = 0; // start tick for drifting hero sakura petals
            bool animating = false;  // whether kAnimTimer is running
            RECT card{};             // inner card container over the watermark
            int dividerY = 0;        // optional silver divider inside the card (0 = none)
            int bandTop = 0;         // where the button band begins
            std::vector<RECT> tracks;                  // the switches' tracks (Layout)
            std::vector<std::pair<int, RECT>> fields;  // the text boxes' fields, by their edit controls' IDs (Layout)

            Folder folder;
            Choices choices;
            std::wstring discPath; // the disc image in use, once it checks out
            Disc disc;             // it as the game is served it (its path, narrow path and composed files): the Options window's
            spa::Data spa;         // its achievements (the window's: ShowAchievements)
            Screen screen = Screen::kChecking;
            std::wstring message; // what's wrong, for the need-disc and failed screens
            std::wstring status;  // the checks' latest
            bool closing = false; // closed while the checks ran: the window goes when they're done
            std::atomic<bool> stop{ false }; // and the costume archives' check stops (CheckCostumes)
            HWND focus = nullptr; // the control the keyboard's focus was on last (dialog::NoteFocus)
            SwimsuitFailure swimsuitFailure; // the worker's last, for Play

            std::thread worker;
            std::mutex lock; // the worker's results, below
            std::wstring report;
            bool reportPosted = false;
            Readiness result = Readiness::kFailed;
            std::wstring resultMessage;
            Disc resultDisc; // its path, narrow path and composed files
            spa::Data resultSpa;
            SwimsuitFailure resultSwimsuits;
        };

        State* g_state = nullptr;

        HWND Control(int id)
        {
            return GetDlgItem(g_state->window, id);
        }

        int Scale(int value)
        {
            return MulDiv(value, int(g_state->dpi), 96);
        }

        bool Visible(int id)
        {
            return (GetWindowLongW(Control(id), GWL_STYLE) & WS_VISIBLE) != 0;
        }

        void Show(int id, bool visible)
        {
            ShowWindow(Control(id), visible ? SW_SHOWNA : SW_HIDE);
        }

        void SetText(int id, const std::wstring& text)
        {
            SetWindowTextW(Control(id), text.c_str());
        }

        std::wstring Text(int id)
        {
            const HWND control = Control(id);
            std::wstring text(size_t(GetWindowTextLengthW(control)) + 1, L'\0');
            text.resize(size_t(GetWindowTextW(control, text.data(), int(text.size()))));
            return text;
        }

        bool Checked(int id)
        {
            return SendMessageW(Control(id), BM_GETCHECK, 0, 0) == BST_CHECKED;
        }

        void Check(int id, bool checked)
        {
            SendMessageW(Control(id), BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
        }

        // The height of `text` wrapped at `width` in `font`, or a line's.
        int TextHeight(HFONT font, const std::wstring& text, int width)
        {
            const HDC dc = GetDC(g_state->window);
            const HGDIOBJ old = SelectObject(dc, font);
            RECT rect{ 0, 0, width, 0 };
            DrawTextW(dc, text.empty() ? L"Ag" : text.c_str(), -1, &rect, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            SelectObject(dc, old);
            ReleaseDC(g_state->window, dc);
            return rect.bottom - rect.top;
        }

        int TextWidth(const std::wstring& text)
        {
            const HDC dc = GetDC(g_state->window);
            const HGDIOBJ old = SelectObject(dc, g_state->fonts.body);
            RECT rect{ 0, 0, 0, 0 };
            DrawTextW(dc, text.c_str(), -1, &rect, DT_CALCRECT | DT_SINGLELINE);
            SelectObject(dc, old);
            ReleaseDC(g_state->window, dc);
            return rect.right - rect.left;
        }

        int ButtonWidth(int id)
        {
            return std::max(Scale(96), TextWidth(Text(id)) + Scale(32));
        }

        void CreateFonts()
        {
            State& s = *g_state;
            dialog::Fonts fonts = dialog::MakeFonts(s.dpi);
            for (HWND child = GetWindow(s.window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
                SendMessageW(child, WM_SETFONT, WPARAM(GetDlgCtrlID(child) == kHeading ? fonts.heading : fonts.body), TRUE);
            dialog::DeleteFonts(s.fonts);
            s.fonts = fonts;
        }

        void CreateControls(HINSTANCE instance)
        {
            const auto add = [&](int id, const wchar_t* type, const wchar_t* text, DWORD style) {
                CreateWindowExW(0, type, text, WS_CHILD | style, 0, 0, 10, 10, g_state->window, HMENU(INT_PTR(id)), instance, nullptr);
            };
            // In the tab order. A radio button group (a switch) runs from a WS_GROUP control to the next: the labels
            // between them are WS_GROUP too.
            const DWORD label = SS_LEFT | SS_NOPREFIX | WS_GROUP, radio = BS_AUTORADIOBUTTON | WS_TABSTOP, edit = ES_AUTOHSCROLL | WS_TABSTOP;
            add(kHeading, WC_STATICW, L"", WS_VISIBLE | label);
            add(kBody, WC_STATICW, L"", WS_VISIBLE | label);
            add(kDiscLabel, WC_STATICW, L"Disc image", label);
            add(kDiscPath, WC_STATICW, L"", SS_LEFTNOWORDWRAP | SS_NOPREFIX | WS_GROUP); // its text compacted to fit (Layout)
            add(kDiscChange, WC_BUTTONW, L"&Change...", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP);
            add(kLocal, WC_BUTTONW, L"Pl&ay", radio | WS_GROUP);
            add(kNetplay, WC_BUTTONW, L"&Netplay", radio);
            add(kModeNote, WC_STATICW, L"", label);
            add(kRoleLabel, WC_STATICW, L"Session", label);
            add(kHost, WC_BUTTONW, L"&Host", radio | WS_GROUP);
            add(kJoin, WC_BUTTONW, L"&Join", radio);
            add(kHostPortLabel, WC_STATICW, L"Port", label);
            add(kHostPort, WC_EDITW, L"", edit | ES_NUMBER | WS_GROUP);
            add(kAddressLabel, WC_STATICW, L"Address", label);
            add(kAddress, WC_EDITW, L"", edit | WS_GROUP);
            add(kJoinPortLabel, WC_STATICW, L"Port", label);
            add(kJoinPort, WC_EDITW, L"", edit | ES_NUMBER | WS_GROUP);
            add(kFightsLabel, WC_STATICW, L"Netcode", label);
            add(kRollback, WC_BUTTONW, L"&Rollback", radio | WS_GROUP);
            add(kLockstep, WC_BUTTONW, L"Lock&step", radio); // (&Launch has L)
            add(kNoteText, WC_STATICW, kNote, label);
            add(kOptions, WC_BUTTONW, L"&Options", WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP);
            add(kAchievements, WC_BUTTONW, L"Achi&evements", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP);
            add(kPrimary, WC_BUTTONW, L"&Launch", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP);
            add(kSecondary, WC_BUTTONW, L"Close", WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP);
            SendMessageW(Control(kHostPort), EM_SETLIMITTEXT, 5, 0);
            SendMessageW(Control(kJoinPort), EM_SETLIMITTEXT, 5, 0);
            SendMessageW(Control(kAddress), EM_SETLIMITTEXT, 253, 0);
            SendMessageW(Control(kAddress), EM_SETCUEBANNER, TRUE, LPARAM(L"203.0.113.7"));
        }

        void ShowChoices()
        {
            const Choices& c = g_state->choices;
            Check(kLocal, !c.netplay);
            Check(kNetplay, c.netplay);
            Check(kHost, c.host);
            Check(kJoin, !c.host);
            SetText(kHostPort, std::to_wstring(c.hostPort));
            SetText(kAddress, c.address);
            SetText(kJoinPort, std::to_wstring(c.joinPort));
            Check(kLockstep, !c.rollback);
            Check(kRollback, c.rollback);
        }

        void ReadChoices()
        {
            Choices& c = g_state->choices;
            const auto port = [](int id) {
                const long number = wcstol(Text(id).c_str(), nullptr, 10);
                return number >= 1 && number <= 65535 ? uint16_t(number) : uint16_t(0);
            };
            c.netplay = Checked(kNetplay);
            c.host = !Checked(kJoin);
            c.hostPort = port(kHostPort);
            c.address = Text(kAddress);
            c.joinPort = port(kJoinPort);
            c.rollback = Checked(kRollback);
        }

        void SaveTheChoices()
        {
            // The controls' choices, while they're there: a window ended from outside while a dialog over it was open
            // (taskkill closes every window) is gone when that dialog returns, and its WM_CLOSE read them already.
            if (IsWindow(g_state->window))
                ReadChoices();
            Choices saved = g_state->choices;
            // A port left empty or wrong keeps its default.
            if (!saved.hostPort)
                saved.hostPort = Choices().hostPort;
            if (!saved.joinPort)
                saved.joinPort = Choices().joinPort;
            // A data folder that can't be written is the checks' to report (they remember the disc image there).
            SaveChoices(g_state->folder, saved);
        }

        // Places every visible control at the window's scale, top to bottom, and sizes the window to them.
        void Layout()
        {
            State& s = *g_state;
            const int width = Scale(560), outer = Scale(16), cardPad = Scale(14), margin = outer + cardPad;
            const int inner = width - 2 * margin, right = margin + inner;
            const int line = TextHeight(s.fonts.body, L"", inner), row = theme::ControlHeight(s.dpi), lineY = (row - line) / 2;
            // A control moves without its old pixels, which can hold what was around it before: all are drawn again below.
            const auto place = [](int id, int x, int y, int cx, int cy) {
                SetWindowPos(Control(id), nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            };
            // A label on a row of controls, its line in the row's middle.
            const auto label = [&](int id, int x, int y, int cx) {
                place(id, x, y + lineY, cx, line);
            };
            // A switch: its radio buttons, as wide as each other, in a track. Its width.
            s.tracks.clear();
            const auto toggle = [&](int first, int second, int x, int y) {
                const int padding = theme::TrackPadding(s.dpi), part = std::max(TextWidth(Text(first)), TextWidth(Text(second))) + Scale(32);
                place(first, x + padding, y + padding, part, row - 2 * padding);
                place(second, x + padding + part, y + padding, part, row - 2 * padding);
                s.tracks.push_back(RECT{ x, y, x + 2 * (part + padding), y + row });
                return 2 * (part + padding);
            };
            // A text box: its edit control, a line high, in a field.
            s.fields.clear();
            const auto field = [&](int id, int x, int y, int cx) {
                const int padding = theme::FieldPadding(s.dpi);
                place(id, x + padding, y + lineY, cx - 2 * padding, line);
                s.fields.push_back({ id, RECT{ x, y, x + cx, y + row } });
            };

            s.heroBottom = theme::HeroHeight(s.dpi);
            s.dividerY = 0;
            const int cardTop = s.heroBottom + Scale(14);
            int y = cardTop + cardPad;
            if (const std::wstring heading = Text(kHeading); Visible(kHeading) && !heading.empty())
            {
                const int headingHeight = TextHeight(s.fonts.heading, heading, inner);
                place(kHeading, margin, y, inner, headingHeight);
                y += headingHeight + Scale(6);
            }
            else
                place(kHeading, margin, y, inner, 0);

            if (const std::wstring body = Text(kBody); !body.empty())
            {
                const int height = TextHeight(s.fonts.body, body, inner);
                place(kBody, margin, y, inner, height);
                y += height + Scale(14);
            }
            else
            {
                // Without text it takes no room: where an earlier screen's text had it, it would paint its background over
                // the disc image's row (siblings don't clip each other), as it did when the ready screen followed another.
                place(kBody, margin, y, inner, 0);
            }
            if (Visible(kDiscPath))
            {
                const int labelWidth = TextWidth(Text(kDiscLabel)) + Scale(14), buttonWidth = ButtonWidth(kDiscChange);
                const int pathWidth = inner - labelWidth - buttonWidth - Scale(12);
                // The path with its middle left out (...) where it's too long: the file's name stays.
                SetText(kDiscPath, dialog::CompactPath(s.window, s.fonts.body, s.discPath, pathWidth));
                label(kDiscLabel, margin, y, labelWidth);
                label(kDiscPath, margin + labelWidth, y, pathWidth);
                place(kDiscChange, right - buttonWidth, y, buttonWidth, row);
                y += row;
                if (Visible(kLocal))
                {
                    s.dividerY = y + Scale(11);
                    y += Scale(22);
                }
                else
                    y += Scale(6);
            }
            if (Visible(kLocal))
            {
                const int modeWidth = toggle(kLocal, kNetplay, margin, y) + Scale(14);
                label(kModeNote, margin + modeWidth, y, inner - modeWidth);
                y += row + (Visible(kHost) ? Scale(14) : Scale(2));
                if (Visible(kHost))
                {
                    // The netplay choices: their labels in a column, the controls right of it.
                    const int column = margin + Scale(16) +
                        std::max({ TextWidth(Text(kRoleLabel)), TextWidth(Text(kHostPortLabel)), TextWidth(Text(kAddressLabel)), TextWidth(Text(kFightsLabel)) });
                    label(kRoleLabel, margin, y, column - margin);
                    toggle(kHost, kJoin, column, y);
                    y += row + Scale(10);
                    const int portWidth = Scale(84);
                    if (Visible(kHostPort))
                    {
                        label(kHostPortLabel, margin, y, column - margin);
                        field(kHostPort, column, y, portWidth);
                    }
                    else
                    {
                        const int portLabel = TextWidth(Text(kJoinPortLabel)) + Scale(10);
                        const int addressWidth = right - column - Scale(16) - portLabel - portWidth;
                        label(kAddressLabel, margin, y, column - margin);
                        field(kAddress, column, y, addressWidth);
                        label(kJoinPortLabel, column + addressWidth + Scale(16), y, portLabel);
                        field(kJoinPort, right - portWidth, y, portWidth);
                    }
                    y += row + Scale(10);
                    label(kFightsLabel, margin, y, column - margin);
                    toggle(kRollback, kLockstep, column, y);
                    y += row + Scale(12);
                    const int noteHeight = TextHeight(s.fonts.body, kNote, right - column);
                    place(kNoteText, column, y, right - column, noteHeight);
                    y += noteHeight + Scale(4);
                }
            }
            const int cardBottom = y + cardPad;
            s.card = { outer, cardTop, width - outer, cardBottom };
            s.bandTop = cardBottom + Scale(14);
            const int padding = Scale(14);
            int x = width - outer;
            for (const int id : { kSecondary, kPrimary })
            {
                if (!Visible(id))
                    continue;
                const int buttonWidth = ButtonWidth(id);
                x -= buttonWidth;
                place(id, x, s.bandTop + padding, buttonWidth, row);
                x -= Scale(8);
            }
            const int optionsWidth = ButtonWidth(kOptions);
            place(kOptions, outer, s.bandTop + padding, optionsWidth, row);
            if (Visible(kAchievements))
                place(kAchievements, outer + optionsWidth + Scale(8), s.bandTop + padding, ButtonWidth(kAchievements), row);
            const int height = s.bandTop + 2 * padding + row;

            // The window around that, kept on its monitor.
            RECT frame{ 0, 0, width, height };
            AdjustWindowRectExForDpi(&frame, kStyle, FALSE, kExStyle, s.dpi);
            const int frameWidth = frame.right - frame.left, frameHeight = frame.bottom - frame.top;
            if (IsIconic(s.window))
            {
                // Minimized (the checks ended meanwhile): the size and place it's restored to, which are in workspace
                // coordinates, from the primary monitor's work area's top left.
                WINDOWPLACEMENT placement{};
                placement.length = sizeof(placement);
                MONITORINFO primary{};
                primary.cbSize = sizeof(primary);
                if (GetWindowPlacement(s.window, &placement) && GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &primary))
                {
                    RECT normal = placement.rcNormalPosition;
                    OffsetRect(&normal, primary.rcWork.left, primary.rcWork.top);
                    MONITORINFO monitor{};
                    monitor.cbSize = sizeof(monitor);
                    GetMonitorInfoW(MonitorFromRect(&normal, MONITOR_DEFAULTTONEAREST), &monitor);
                    const int top = std::max(int(monitor.rcWork.top), std::min(int(normal.top), int(monitor.rcWork.bottom) - frameHeight));
                    placement.rcNormalPosition = { normal.left, top, normal.left + frameWidth, top + frameHeight };
                    OffsetRect(&placement.rcNormalPosition, -primary.rcWork.left, -primary.rcWork.top);
                    SetWindowPlacement(s.window, &placement);
                }
            }
            else
            {
                RECT current{};
                GetWindowRect(s.window, &current);
                MONITORINFO monitor{};
                monitor.cbSize = sizeof(monitor);
                GetMonitorInfoW(MonitorFromWindow(s.window, MONITOR_DEFAULTTONEAREST), &monitor);
                const int top = std::max(int(monitor.rcWork.top), std::min(int(current.top), int(monitor.rcWork.bottom) - frameHeight));
                SetWindowPos(s.window, nullptr, current.left, top, frameWidth, frameHeight, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            // The controls too: the window clips them, so invalidating it alone leaves them as they were.
            RedrawWindow(s.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }

        // Sets the controls for the screen and the choices, then lays them out.
        void ShowScreen()
        {
            State& s = *g_state;
            std::wstring heading, body, primary = L"&Launch";
            bool showPrimary = true, showDisc = !s.discPath.empty(), showPlay = false;
            switch (s.screen)
            {
            case Screen::kChecking:
                heading = L"Getting ready";
                body = s.status;
                showPrimary = false;
                break;
            case Screen::kNeedDisc:
                heading = L"Select your " GAME_ANY_DISC " disc image";
                body = s.message; // what's wrong with the one tried, if one was
                primary = L"&Select disc image...";
                showDisc = false;
                break;
            case Screen::kReady:
                heading = L"Ready to play";
                showPlay = true;
                break;
            case Screen::kFailed:
                heading = L"Can't start the game";
                body = s.message;
                primary = L"&Try again";
                break;
            }
            const bool busy = s.worker.joinable();
            Show(kHeading, s.screen != Screen::kReady);
            SetText(kHeading, heading);
            SetText(kBody, body);
            for (const int id : { kDiscLabel, kDiscPath, kDiscChange })
                Show(id, showDisc);
            EnableWindow(Control(kDiscChange), !busy);
            // Not while the checks may write settings.ini (remembering the disc image).
            EnableWindow(Control(kOptions), !busy);
            // A game without netplay (GAME_NETPLAY 0) just plays: no choices.
            const bool choose = showPlay && GAME_NETPLAY, netplay = choose && Checked(kNetplay), host = !Checked(kJoin);
            for (const int id : { kLocal, kNetplay, kModeNote })
                Show(id, choose);
            SetText(kModeNote, netplay ? L"Versus with another PC" : L"On this PC");
            // Netplay's: the host's port, or the address and port of the host to join.
            for (const int id : { kRoleLabel, kHost, kJoin, kFightsLabel, kRollback, kLockstep, kNoteText })
                Show(id, netplay);
            for (const int id : { kHostPortLabel, kHostPort })
                Show(id, netplay && host);
            for (const int id : { kAddressLabel, kAddress, kJoinPortLabel, kJoinPort })
                Show(id, netplay && !host);
            // The achievements, once the disc image's executable has given their names and pictures, with how many are
            // earned.
            const bool showAchievements = s.screen == Screen::kReady && !s.spa.Achievements().empty();
            if (showAchievements)
            {
                const AchievementList list = ListAchievements(s.folder, s.spa);
                SetText(kAchievements, L"Achi&evements (" + Number(list.earned) + L"/" + Number(uint32_t(list.achievements.size())) + L")");
            }
            Show(kAchievements, showAchievements);
            SetText(kPrimary, primary);
            Show(kPrimary, showPrimary);
            EnableWindow(Control(kPrimary), showPrimary);
            Layout();
            // The keyboard's focus on something that's still there.
            const HWND focus = GetFocus();
            if (!focus || !IsWindowVisible(focus) || !IsWindowEnabled(focus))
                SetFocus(IsWindowEnabled(Control(kPrimary)) && Visible(kPrimary) ? Control(kPrimary) : Control(kSecondary));
        }

        // The checks, on the worker thread.
        void StartPreparing(const std::wstring& chosen)
        {
            State& s = *g_state;
            if (s.worker.joinable())
                return;
            s.message.clear();
            s.stop = false;
            s.status = L"Checking...";
            s.screen = Screen::kChecking;
            s.worker = std::thread([chosen] {
                State& s = *g_state;
                std::wstring message;
                Disc disc;
                const auto report = [](const std::wstring& text) {
                    State& s = *g_state;
                    std::lock_guard lock(s.lock);
                    s.report = text;
                    if (!s.reportPosted)
                    {
                        s.reportPosted = true;
                        PostMessageW(s.window, kReportMessage, 0, 0);
                    }
                };
                const Readiness result = Prepare(s.folder, chosen, report, message, disc);
                // With DOAX2 Costumes on, their disc images as the game's start would check them the first time (the
                // DOAX2 one's 2.5 GB, as Play checks it too, and the disc image's costume archives, 1.7 GB, read whole),
                // here while the window says so: once an image, then remembered (a line an older launcher kept is
                // checked again once). A wrong one is Play's or the game's to report (or turn the costumes off): with a
                // DOAX2 disc image chosen, kept for Play, which shows it without checking again (SwimsuitFailure).
                SwimsuitFailure failure;
                if (const GameOptions options = result == Readiness::kReady && GAME_SWIMSUITS ? LoadGameOptions(s.folder) : GameOptions();
                    options.swimsuits)
                {
                    std::wstring problem, shownWhat;
                    int shown = -1;
                    const CheckProgress progress = [&](const std::wstring& what, uint64_t done, uint64_t total) {
                        if (const int percent = total ? int(done * 100 / total) : 100; percent != shown || what != shownWhat)
                        {
                            shown = percent;
                            shownWhat = what;
                            report(L"Checking " + what + L"... " + std::to_wstring(percent) + L"%");
                        }
                        return !s.stop;
                    };
                    if (options.swimsuitDisc.empty())
                        CheckCostumes(s.folder, disc, progress, problem);
                    else
                    {
                        // The images as they are before the check reads them: one changed after it is checked again.
                        const std::wstring doax2 = FullPath(options.swimsuitDisc);
                        const Stamp doax2Stamp = StampOf(doax2), doa4Stamp = StampOf(disc.path);
                        const launcher::Checked checked = CheckSwimsuitDiscs(s.folder, options.swimsuitDisc, disc, progress, problem);
                        if ((checked == launcher::Checked::kDoax2Failed || checked == launcher::Checked::kDoa4Failed) && !problem.empty())
                            failure = { checked, problem, doax2, disc.path, doax2Stamp, doa4Stamp, StampOf(DiscChecks(s.folder)) };
                    }
                }
                {
                    std::lock_guard lock(s.lock);
                    s.result = result;
                    s.resultMessage = message;
                    disc.xex.clear(); // (the achievements are read)
                    s.resultSpa = std::move(disc.spa);
                    s.resultDisc = std::move(disc);
                    s.resultSwimsuits = std::move(failure);
                }
                PostMessageW(s.window, kDoneMessage, 0, 0);
            });
            ShowScreen();
        }

        std::wstring AskForDisc()
        {
            State& s = *g_state;
            return dialog::AskForDiscImage(s.window, L"Select your " GAME_ANY_DISC " disc image",
                s.discPath.empty() ? s.folder.root : ParentOf(s.discPath));
        }

        void ChooseDisc()
        {
            if (g_state->worker.joinable())
                return;
            const std::wstring chosen = AskForDisc();
            if (!chosen.empty())
                StartPreparing(chosen);
        }

        // The worker's failed check of DOAX2's costumes' disc images while it still holds (SwimsuitFailure): the costumes
        // on, playing on this PC (a netplay session plays without them, and StartGame checks nothing then), the same two
        // disc images, unchanged since, and no check kept since. What Play says of it, or empty: then StartGame checks as
        // before.
        std::wstring KnownSwimsuitProblem()
        {
            const State& s = *g_state;
            const SwimsuitFailure& f = s.swimsuitFailure;
            if (f.result == launcher::Checked::kPassed || f.problem.empty() || (GAME_NETPLAY && s.choices.netplay))
                return {};
            const GameOptions options = LoadGameOptions(s.folder);
            const auto same = [](const std::wstring& a, const std::wstring& b) {
                return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
            };
            if (!options.swimsuits || options.swimsuitDisc.empty() || !same(FullPath(options.swimsuitDisc), f.doax2) ||
                !same(s.disc.path, f.doa4) || !(StampOf(f.doax2) == f.doax2Stamp) || !(StampOf(f.doa4) == f.doa4Stamp) ||
                !(StampOf(DiscChecks(s.folder)) == f.checks))
                return {};
            return SwimsuitsRefused(f.problem);
        }

        void Play()
        {
            State& s = *g_state;
            SaveTheChoices();
            if (const std::wstring known = KnownSwimsuitProblem(); !known.empty())
            {
                MessageBoxW(s.window, known.c_str(), kTitle, MB_ICONWARNING | MB_OK);
                return;
            }
            const HCURSOR cursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            const std::wstring problem = StartGame(s.folder, s.choices, false, nullptr);
            SetCursor(cursor);
            if (!problem.empty())
            {
                MessageBoxW(s.window, problem.c_str(), kTitle, MB_ICONWARNING | MB_OK);
                return;
            }
            DestroyWindow(s.window);
        }

        void OnReport()
        {
            State& s = *g_state;
            std::wstring text;
            {
                std::lock_guard lock(s.lock);
                text = s.report;
                s.reportPosted = false;
            }
            if (s.closing)
                return;
            if (s.screen == Screen::kChecking && s.status != text)
            {
                s.status = text;
                SetText(kBody, s.status);
            }
        }

        void SyncAnimation();

        void OnDone()
        {
            State& s = *g_state;
            if (s.worker.joinable())
                s.worker.join();
            if (s.closing)
            {
                DestroyWindow(s.window);
                return;
            }
            {
                std::lock_guard lock(s.lock);
                if (!s.resultDisc.path.empty())
                    s.discPath = s.resultDisc.path;
                s.disc = std::move(s.resultDisc);
                s.resultDisc = {};
                s.swimsuitFailure = std::move(s.resultSwimsuits);
                s.resultSwimsuits = {};
                s.spa = std::move(s.resultSpa);
                s.message = s.resultMessage;
                switch (s.result)
                {
                case Readiness::kReady:
                    s.screen = Screen::kReady;
                    break;
                case Readiness::kNeedDisc:
                    s.screen = Screen::kNeedDisc;
                    s.discPath.clear();
                    break;
                case Readiness::kFailed:
                    s.screen = Screen::kFailed;
                    break;
                }
            }
            ShowScreen();
            if (!IsWindowVisible(s.window))
                ShowWindow(s.window, SW_SHOW);
            SyncAnimation();
        }

        void SyncAnimation()
        {
            State& s = *g_state;
            if (!s.window)
                return;
#if GAME_LAUNCHER_ART
            const bool want = theme::AnimationsEnabled() && !IsIconic(s.window) && !s.closing;
#else
            const bool want = false;
#endif
            if (want && !s.animating)
            {
                if (s.animStart == 0)
                    s.animStart = GetTickCount64();
                SetTimer(s.window, kAnimTimer, 22, nullptr);
                s.animating = true;
            }
            else if (!want && s.animating)
            {
                KillTimer(s.window, kAnimTimer);
                s.animating = false;
            }
        }

        void HeroBadge(const wchar_t*& text, COLORREF& color)
        {
            const State& s = *g_state;
            const theme::Palette& c = theme::Colors();
            text = L"Ready";
            color = c.dark ? RGB(0x8F, 0xE6, 0xA8) : RGB(0x1B, 0x7A, 0x3D);
            switch (s.screen)
            {
            case Screen::kChecking:
                text = L"Checking";
                color = c.dark ? RGB(0x8E, 0xC5, 0xFF) : RGB(0x22, 0x5D, 0x99);
                break;
            case Screen::kNeedDisc:
                text = L"Disc Needed";
                color = c.dark ? RGB(0xF5, 0xC2, 0x6B) : RGB(0x9E, 0x62, 0x08);
                break;
            case Screen::kFailed:
                text = L"Error";
                color = c.dark ? RGB(0xFF, 0x78, 0x82) : RGB(0xB8, 0x1D, 0x29);
                break;
            case Screen::kReady:
                break;
            }
        }

        // The petals' clock: seconds since they started, wrapped every theme::kHeroLoopSeconds, over which their motion
        // repeats (DrawHeroBanner), so that a float keeps its precision however long the window stays open.
        float AnimSeconds()
        {
            const State& s = *g_state;
            if (!s.animating || s.animStart == 0)
                return 0.0f;
            const ULONGLONG loop = ULONGLONG(theme::kHeroLoopSeconds) * 1000;
            return float((GetTickCount64() - s.animStart) % loop) * 0.001f;
        }

        void PaintHeroOnly(HDC dc)
        {
            const State& s = *g_state;
            RECT client{};
            GetClientRect(s.window, &client);
            const int width = client.right - client.left, height = s.heroBottom;
            if (width <= 0 || height <= 0)
                return;
            const wchar_t* badgeText = nullptr;
            COLORREF badgeColor = 0;
            HeroBadge(badgeText, badgeColor);

            const HDC memory = CreateCompatibleDC(dc);
            const HBITMAP bitmap = memory ? CreateCompatibleBitmap(dc, width, height) : nullptr;
            const HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : nullptr;
            const HDC target = bitmap ? memory : dc;
            const RECT hero{ 0, 0, width, height };
            theme::DrawHeroBanner(target, hero, L"" GAME_TITLE, L"PC Recompilation Launcher", badgeText, badgeColor, s.dpi, AnimSeconds());
            if (bitmap)
            {
                BitBlt(dc, 0, 0, width, height, memory, 0, 0, SRCCOPY);
                SelectObject(memory, old);
                DeleteObject(bitmap);
            }
            if (memory)
                DeleteDC(memory);
        }

        void Paint(HDC dc)
        {
            const State& s = *g_state;
            RECT client{};
            GetClientRect(s.window, &client);
            const int width = client.right - client.left, height = client.bottom - client.top;
            if (width <= 0 || height <= 0)
                return;

            const HDC memory = CreateCompatibleDC(dc);
            const HBITMAP bitmap = memory ? CreateCompatibleBitmap(dc, width, height) : nullptr;
            const HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : nullptr;
            const HDC target = bitmap ? memory : dc;

            const wchar_t* badgeText = nullptr;
            COLORREF badgeColor = 0;
            HeroBadge(badgeText, badgeColor);

            RECT hero = client, content = client, band = client;
            hero.bottom = s.heroBottom;
            content.top = s.heroBottom;
            content.bottom = s.bandTop;
            band.top = s.bandTop;
            theme::DrawHeroBanner(target, hero, L"" GAME_TITLE, L"PC Recompilation Launcher", badgeText, badgeColor, s.dpi, AnimSeconds());
            theme::DrawWatermark(target, content, s.dpi);
            theme::DrawCard(target, s.card, s.dpi);
            if (s.dividerY > 0)
            {
                const int inset = Scale(14);
                theme::DrawDivider(target, RECT{ s.card.left + inset, s.dividerY, s.card.right - inset, s.dividerY + std::max(1, Scale(1)) });
            }
            theme::DrawBrushedBand(target, band, s.dpi);
            for (const RECT& track : s.tracks)
                theme::DrawTrack(target, track, s.dpi);
            const HWND focus = GetFocus();
            for (const auto& [id, field] : s.fields)
                theme::DrawField(target, field, focus == Control(id), s.dpi);

            if (bitmap)
            {
                BitBlt(dc, 0, 0, width, height, memory, 0, 0, SRCCOPY);
                SelectObject(memory, old);
                DeleteObject(bitmap);
            }
            if (memory)
                DeleteDC(memory);
        }

        // The text box whose field holds a point of the window, or 0.
        int FieldAt(POINT point)
        {
            for (const auto& [id, field] : g_state->fields)
            {
                if (PtInRect(&field, point))
                    return id;
            }
            return 0;
        }

        LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            State& s = *g_state;
            switch (message)
            {
            case WM_SETFOCUS:
                dialog::RestoreFocus(window, s.focus);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                const HDC dc = BeginPaint(window, &paint);
                if (paint.rcPaint.bottom <= s.heroBottom && s.heroBottom > 0)
                    PaintHeroOnly(dc);
                else
                    Paint(dc);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_PRINTCLIENT:
                Paint(HDC(wParam));
                return 0;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT:
            {
                const theme::Palette& c = theme::Colors();
                const HDC dc = HDC(wParam);
                const HWND control = HWND(lParam);
                const int id = GetDlgCtrlID(control);
                if (id == kHostPort || id == kAddress || id == kJoinPort)
                {
                    SetTextColor(dc, IsWindowEnabled(control) ? c.text : c.faint);
                    SetBkColor(dc, c.field);
                    return LRESULT(theme::Brush(c.field));
                }
                COLORREF text = c.text;
                switch (id)
                {
                case kHeading:
                    text = c.heading;
                    break;
                case kDiscLabel:
                case kModeNote:
                case kRoleLabel:
                case kHostPortLabel:
                case kAddressLabel:
                case kJoinPortLabel:
                case kFightsLabel:
                case kNoteText:
                    text = c.muted;
                    break;
                default:
                    break;
                }
                SetTextColor(dc, IsWindowEnabled(control) ? text : c.faint);
                SetBkColor(dc, c.card);
                return LRESULT(theme::Brush(c.card));
            }
            case WM_NOTIFY:
            {
                const NMHDR* header = reinterpret_cast<const NMHDR*>(lParam);
                if (header->code != NM_CUSTOMDRAW)
                    break;
                const theme::Palette& c = theme::Colors();
                const NMCUSTOMDRAW& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
                switch (int(header->idFrom))
                {
                case kPrimary:
                    return theme::DrawButton(draw, theme::Kind::kPrimary, c.band, s.dpi);
                case kSecondary:
                case kOptions:
                case kAchievements:
                    return theme::DrawButton(draw, theme::Kind::kButton, c.band, s.dpi);
                case kDiscChange:
                    return theme::DrawButton(draw, theme::Kind::kButton, c.card, s.dpi);
                case kLocal:
                case kNetplay:
                case kHost:
                case kJoin:
                case kRollback:
                case kLockstep:
                    return theme::DrawButton(draw, theme::Kind::kSegment, c.track, s.dpi);
                default:
                    break;
                }
                break;
            }
            case WM_LBUTTONDOWN:
                // A field's room around its text box gives it the focus too.
                if (const int id = FieldAt(POINT{ short(LOWORD(lParam)), short(HIWORD(lParam)) }))
                    SetFocus(Control(id));
                return 0;
            case WM_SETCURSOR:
                if (HWND(wParam) == window && LOWORD(lParam) == HTCLIENT)
                {
                    POINT point{};
                    GetCursorPos(&point);
                    ScreenToClient(window, &point);
                    if (FieldAt(point))
                    {
                        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                        return TRUE;
                    }
                }
                break;
            case DM_GETDEFID:
                return MAKELRESULT(kPrimary, DC_HASDEFID);
            case WM_COMMAND:
            {
                const int id = LOWORD(wParam);
                const int code = HIWORD(wParam);
                switch (id)
                {
                case kPrimary:
                    if (!IsWindowEnabled(Control(kPrimary)) || !Visible(kPrimary))
                        return 0;
                    if (s.screen == Screen::kNeedDisc)
                        ChooseDisc();
                    else if (s.screen == Screen::kReady)
                        Play();
                    else if (s.screen == Screen::kFailed)
                        StartPreparing(s.discPath);
                    return 0;
                case kSecondary:
                    SendMessageW(window, WM_CLOSE, 0, 0);
                    return 0;
                case kDiscChange:
                    ChooseDisc();
                    return 0;
                case kOptions:
                    // With the disc image that checked out, as the game is served it: the Options window checks its
                    // costume archives as DOAX2's disc image is chosen.
                    if (IsWindowEnabled(Control(kOptions)))
                        ShowOptions(window, s.folder, s.screen == Screen::kReady ? s.disc : Disc());
                    return 0;
                case kAchievements:
                    if (Visible(kAchievements))
                    {
                        ShowAchievements(window, s.folder, s.spa, s.choices.showHidden);
                        SaveTheChoices(); // showing hidden ones, as the player left it
                        if (IsWindow(window))
                            ShowScreen(); // what's earned may have changed
                    }
                    return 0;
                case kLocal:
                case kNetplay:
                case kHost:
                case kJoin:
                    if (code == BN_CLICKED)
                        ShowScreen();
                    return 0;
                case kHostPort:
                case kAddress:
                case kJoinPort:
                    // Its field's border shows the focus.
                    if (code == EN_SETFOCUS || code == EN_KILLFOCUS)
                    {
                        for (const auto& [field, rect] : s.fields)
                        {
                            if (field == id)
                                InvalidateRect(window, &rect, FALSE);
                        }
                    }
                    return 0;
                default:
                    break;
                }
                break;
            }
            case kReportMessage:
                OnReport();
                return 0;
            case kDoneMessage:
                OnDone();
                return 0;
            case WM_TIMER:
                if (wParam == kShowTimer)
                {
                    KillTimer(window, kShowTimer);
                    if (!IsWindowVisible(window))
                        ShowWindow(window, SW_SHOW);
                    SyncAnimation();
                }
                else if (wParam == kAnimTimer)
                {
                    if (IsWindowVisible(window) && !IsIconic(window) && s.heroBottom > 0)
                    {
                        RECT client{};
                        GetClientRect(window, &client);
                        const RECT hero{ 0, 0, client.right, s.heroBottom };
                        InvalidateRect(window, &hero, FALSE);
                    }
                }
                return 0;
            case WM_SIZE:
                SyncAnimation();
                return 0;
            case WM_DPICHANGED:
            {
                s.dpi = HIWORD(wParam);
                CreateFonts();
                Layout();
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(window, nullptr, suggested->left, suggested->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_SETTINGCHANGE:
            case WM_SYSCOLORCHANGE:
            case WM_THEMECHANGED:
                if (message == WM_SETTINGCHANGE && wParam == SPI_SETNONCLIENTMETRICS)
                {
                    CreateFonts();
                    Layout();
                }
                // A high contrast theme turned on or off.
                theme::Refresh();
                SyncAnimation();
                if (!(theme::Colors() == s.colors))
                {
                    s.colors = theme::Colors();
                    theme::StyleFrame(window);
                    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
                }
                break;
            case WM_CLOSE:
                if (s.worker.joinable())
                {
                    // The checks take a moment: the window closes when they're done (OnDone), with the choices as they
                    // are now. The costume archives' check, which can take longer, stops at once.
                    SaveTheChoices();
                    s.closing = true;
                    s.stop = true;
                    ShowWindow(window, SW_HIDE);
                    return 0;
                }
                SaveTheChoices();
                DestroyWindow(window);
                return 0;
            case WM_DESTROY:
                if (s.animating)
                {
                    KillTimer(window, kAnimTimer);
                    s.animating = false;
                }
                PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
    }

    int RunWindow(const Folder& folder, const std::wstring& disc, const Choices& choices)
    {
        State state;
        g_state = &state;
        state.folder = folder;
        state.choices = choices;
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_STANDARD_CLASSES };
        InitCommonControlsEx(&controls);

        WNDCLASSEXW type{};
        type.cbSize = sizeof(type);
        type.lpfnWndProc = WindowProc;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        dialog::LoadIcons(instance, type.hIcon, type.hIconSm);
        type.lpszClassName = kClassName;
        if (!RegisterClassExW(&type))
            return 1;
        state.window = CreateWindowExW(kExStyle, kClassName, kTitle, kStyle, CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, nullptr, nullptr, instance, nullptr);
        if (!state.window)
            return 1;
        state.dpi = GetDpiForWindow(state.window);
        state.colors = theme::Colors();
        theme::StyleFrame(state.window);
        CreateControls(instance);
        CreateFonts();
        ShowChoices();
        StartPreparing(disc);

        // In the middle of its monitor. Shown when the checks are done, or after a moment if they take longer, so a start
        // that's ready shows no checking screen.
        RECT frame{};
        GetWindowRect(state.window, &frame);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(state.window, MONITOR_DEFAULTTOPRIMARY), &monitor);
        const RECT& work = monitor.rcWork;
        SetWindowPos(state.window, nullptr, work.left + (work.right - work.left - (frame.right - frame.left)) / 2,
            work.top + (work.bottom - work.top - (frame.bottom - frame.top)) / 3, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetTimer(state.window, kShowTimer, 400, nullptr);

        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            if (!IsDialogMessageW(state.window, &message))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            dialog::NoteFocus(state.window, state.focus);
        }
        if (state.worker.joinable())
            state.worker.join();
        dialog::DeleteFonts(state.fonts);
        g_state = nullptr;
        return 0;
    }
}
