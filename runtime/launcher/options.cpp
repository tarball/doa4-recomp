// The Options window (window.h): the game's options that settings.ini keeps (LoadGameOptions), each a switch as the
// launcher's window has them, most with a line under each saying what the choice does, in three tabs: Graphics (the
// display and the rendering's options), Enhancements (what the original game doesn't do: skipping the intro, sharp
// text, upscaled 2D art, and in a group of their own Dead or Alive Xtreme 2's costumes, GAME_SWIMSUITS, with the disc
// image they're made from, grayed while they're off, checked as it's chosen; the costumes themselves are chosen in the
// game, in character select) and Keyboard (player 1's keys for the controller's inputs the game reads, keyboard.h, in two
// columns of rows either side of a drawing of the controller, pad.h). It's in a window of the same look (theme.h), the
// tabs a strip under the heading, the window as tall as the tallest tab and no taller than its monitor's work area (where
// the rows don't fit, they scroll between the strip and the band of buttons, which stay). Save writes what the player
// changed on the tabs (SaveGameOptions) and closes; Cancel or Escape closes. The game reads them as it starts; its own
// video settings, changed while it runs, write the graphics options it changed (and keep the other lines as the file has
// them: settings.cpp).
//
// The Keyboard tab: a row for each input, its label and its keys as key caps ("None" for none). A click on a row, or on
// its part of the drawing, or Enter or Space on a row with the keyboard's focus, starts choosing its key: the next key
// pressed is its only one (its cap red, "Press a key", its part of the drawing red); + on a row under the mouse or with
// the focus (or Insert) adds one, up to three; a right-click on a key's cap takes it away, Delete all of them. A key
// another input had is taken off it, and the line under the drawing says so. Escape, a click elsewhere, another tab or
// another window cancels. The keys are caught in the window's loop before the dialog keys (which would take Enter,
// Escape, Tab and the arrows); a key's repeats and its release are swallowed. The rows are one stop for Tab, the arrows
// moving between them (up and down a column, left and right to the other's nearest), the focused one's keys in full in
// the line. Reset to defaults (Alt+R) gives every input its default keys again.
//
// DOAX2's costumes' disc images are checked as the game's start would check them the first time (CheckSwimsuitDiscs:
// 2.5 GB of the DOAX2 disc image and 1.7 GB of DOA4's, read whole, a moment, or longer from a hard disk), on a thread of
// their own, whenever the costumes are turned on or their disc image is chosen: the band's line says "Checking ..." and
// how far it's got, Save waits for it (and for the dialogs and the message box around it, until its result is applied),
// and the rest of the window goes on working. Off, Cancel or closing the window stops it, keeping nothing; Change...
// stops it and checks the image chosen instead (or the same again, if none is). Once both pass, the image is the
// costumes' and both checks are kept in the data folder, as the game keeps them, so that the game's start finds them
// made; a wrong one is refused with what's wrong, the costumes off unless an image that passed before is still theirs.
#include "launcher/window.h"

#include "launcher/dialog.h"
#include "launcher/pad.h"
#include "launcher/theme.h"

#include "keyboard.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>

namespace launcher
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"" GAME_PREFIX "Options";
        constexpr wchar_t kBodyClassName[] = L"" GAME_PREFIX "OptionsBody"; // the rows' window, which scrolls
        constexpr wchar_t kPadClassName[] = L"" GAME_PREFIX "OptionsPad";   // the Keyboard tab's drawing of the controller
        constexpr wchar_t kTitle[] = L"" GAME_TITLE " Options";
        constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, kExStyle = WS_EX_CONTROLPARENT;

        // The options, each a row: its label, its switch's parts and the line under it (Note).
        enum Row : int
        {
            kIntro,
            kDisplay,
            kResolution,
            kMsaa,
            kCoverage,
            kFiltering,
            kSharpText,
            kUpscale,
            kSwimsuits,
            kRows,
        };
        constexpr uint32_t kSamples[] = { 0, 4, 8 };
        constexpr uint32_t kAnisotropy[] = { 0, 2, 4, 8, 16 };

        struct RowText
        {
            const wchar_t* label;
            std::vector<const wchar_t*> parts;
        };
        const RowText kRowText[kRows] = {
            { L"Intro Videos", { L"Show", L"Skip" } },
            { L"Display", { L"Windowed", L"Fullscreen" } },
            { L"Resolution", { L"1x", L"2x", L"3x", L"4x" } },
            { L"Anti-Aliasing", { L"2x", L"4x", L"8x" } },
            { L"Alpha to Coverage", { L"Off", L"On" } },
            { L"Texture Filtering", { L"Off", L"2x", L"4x", L"8x", L"16x" } },
            { L"Sharp Text", { L"Off", L"On" } },
            { L"Upscaled 2D Art", { L"Off", L"On" } },
            { L"DOAX2 Costumes", { L"Off", L"On" } },
        };

        // The tabs, each its rows in their order; the window opens on the first.
        enum Tab : int
        {
            kGraphicsTab,
            kEnhancementsTab,
            kKeyboardTab, // no switches: its own rows (LayoutKeys)
            kTabs,
        };
        const wchar_t* const kTabNames[kTabs] = { L"Graphics", L"Enhancements", L"Keyboard" };
        const std::vector<int> kTabRows[kTabs] = {
            { kDisplay, kResolution, kMsaa, kCoverage, kFiltering },
            { kIntro, kSharpText, kUpscale, kSwimsuits },
            {},
        };

        // The rows this game has: skipping the intro needs a game layer for it (GAME_SKIP_INTRO), the swimsuits DOA4's
        // (GAME_SWIMSUITS).
        bool Offered(int row)
        {
            return (row != kIntro || GAME_SKIP_INTRO) && (row != kSwimsuits || GAME_SWIMSUITS);
        }

        enum Id : int
        {
            kBody = 99,
            kHeading = 100,
            kFirstTab = 101, // the tabs' buttons, kFirstTab + tab
            kDiscLabel = 104, // the swimsuits' disc image: its label, its path, its button
            kDiscPath,
            kDiscChange,
            kSwimsuitsGroup, // the heading of the swimsuits' group (their switch and their disc image)
            kCheckLine,      // the band's line while the disc images are checked

            kRowIds = 200, // a row's: its label, its note, then its parts (RowId)
            kKeyRows = 300, // the Keyboard tab's: an input's row, kKeyRows + its keyboard::Control
            kKeyHeadings = 330, // its headings (0..kKeyHeadingCount-1)
            kPadView = 340,     // the drawing
            kKeyLine,           // the status/feedback line under it
            kKeyHint,           // the persistent compact usage hint at the bottom
            kKeyReset,          // Reset to defaults
            kSave = IDOK,
            kCancel = IDCANCEL,
        };
        // DIPs: client width of the Options window. The Keyboard tab's key columns take what its margins, gaps and
        // drawing leave (224 DIPs each), room for any three keys' caps beside a row's label (the widest three,
        // Backspace, Num + and Num 9, 173 DIPs in Segoe UI 9 pt, of 178), so that a row's keys show whole.
        constexpr int kWindowWidth = 768;
        constexpr int kKeyHeadingCount = 7;
        constexpr int kLabel = 0, kNote = 1, kPart = 2;
        // Posted when DOAX2's costumes are turned on without their disc image, which is asked for then (WindowProc); and by
        // the disc images' check, as it gets on and when it's done (its number, State::generation, in wParam).
        constexpr UINT kAskDisc = WM_APP + 1, kCheckReport = WM_APP + 2, kCheckDone = WM_APP + 3;
        int RowId(int row, int what)
        {
            return kRowIds + row * 10 + what;
        }

        // The tab whose button a control is, or -1.
        int TabAt(int id)
        {
            return id >= kFirstTab && id < kFirstTab + int(kTabs) ? id - kFirstTab : -1;
        }

        template <size_t N>
        int IndexOf(const uint32_t (&values)[N], uint32_t value)
        {
            return int(std::find(values, values + N, value) - values) % int(N);
        }

        // The part of a row's switch the options choose, and the options with a row's part chosen.
        int PartOf(const GameOptions& options, int row)
        {
            const settings::Graphics& g = options.graphics;
            switch (row)
            {
            case kIntro:
                return options.skipIntro ? 1 : 0;
            case kDisplay:
                return g.fullscreen ? 1 : 0;
            case kResolution:
                return int(g.resolutionScale) - 1;
            case kMsaa:
                return IndexOf(kSamples, g.msaaSamples);
            case kCoverage:
                return g.alphaToCoverage ? 1 : 0;
            case kFiltering:
                return IndexOf(kAnisotropy, g.anisotropy);
            case kSharpText:
                return g.sharpText ? 1 : 0;
            case kUpscale:
                return g.upscale2d ? 1 : 0;
            case kSwimsuits:
                return options.swimsuits ? 1 : 0;
            default:
                return 0;
            }
        }

        void Choose(GameOptions& options, int row, int part)
        {
            settings::Graphics& g = options.graphics;
            switch (row)
            {
            case kIntro:
                options.skipIntro = part != 0;
                break;
            case kDisplay:
                g.fullscreen = part != 0;
                break;
            case kResolution:
                g.resolutionScale = uint32_t(part + 1);
                break;
            case kMsaa:
                g.msaaSamples = kSamples[part];
                break;
            case kCoverage:
                g.alphaToCoverage = part != 0;
                break;
            case kFiltering:
                g.anisotropy = kAnisotropy[part];
                break;
            case kSharpText:
                g.sharpText = part != 0;
                break;
            case kUpscale:
                g.upscale2d = part != 0;
                break;
            case kSwimsuits:
                options.swimsuits = part != 0;
                break;
            default:
                break;
            }
        }

        // What a row's part does, as the game's own video settings say it (runtime/game/video_menu.cpp), or nothing (the
        // intro's, whose label says it, and DOAX2's costumes off).
        std::wstring Note(int row, int part)
        {
            switch (row)
            {
            case kDisplay:
                return part ? L"Fills the screen with a borderless window. Alt+Enter switches back."
                            : L"Shows the game in a window. Alt+Enter switches to fullscreen.";
            case kResolution:
                return part == 0 ? L"Renders at 1280×720, the original resolution."
                                 : L"Renders at " + std::to_wstring(1280 * (part + 1)) + L"×" + std::to_wstring(720 * (part + 1)) +
                        L" — sharper, with higher GPU load.";
            case kMsaa:
                return part == 0 ? L"Smooths polygon edges with 2x MSAA (the original setting)."
                                 : L"Smooths polygon edges with " + std::to_wstring(kSamples[part]) + L"x MSAA.";
            case kCoverage:
                return part ? L"Smooths foliage and other cut-out edges with MSAA."
                            : L"Keeps foliage and cut-out edges as in the original.";
            case kFiltering:
                return part == 0 ? L"Uses the original texture filtering."
                                 : L"Keeps textures sharp at an angle with " + std::to_wstring(kAnisotropy[part]) + L"x anisotropic filtering.";
            case kSharpText:
                return part ? L"Scales text sharpness with the resolution." : L"Renders text at the original resolution.";
            case kUpscale:
                return part ? L"Upscales icons, portraits, and menu art with xBR and bilateral filtering."
                            : L"Renders icons, portraits, and menu art at the original resolution.";
            case kSwimsuits:
                return part ? L"Enables DOAX2 swimsuits for returning female characters.\r\nRequires a Dead or Alive Xtreme 2 (USA) disc image."
                            : L"Uses only the original Dead or Alive 4 costumes.";
            default:
                return {};
            }
        }

        // Whether a row has a line under it: one of its parts has a note. Its room is kept for the longest, so the rows
        // under it don't move as the choice changes.
        bool HasNote(int row)
        {
            for (size_t part = 0; part < kRowText[row].parts.size(); part++)
            {
                if (!Note(row, int(part)).empty())
                    return true;
            }
            return false;
        }

        struct State
        {
            HWND window = nullptr;
            HWND body = nullptr; // the shown tab's rows, between the tab strip and the band
            UINT dpi = 96;
            dialog::Fonts fonts; // semibold: the tabs' and the group's heading's
            theme::Palette colors{}; // those the window is drawn in
            int tab = kGraphicsTab;  // the tab shown
            int headerBottom = 0;    // where the top brushed header bar ends
            int stripLine = 0;       // the line under the tab strip
            int bandTop = 0;         // where the button band begins
            // In the body's content, which scrolls (Layout): the shown tab's switches' tracks, its rows' tops and bottoms
            // (each with its note), its content's height, and the part of it shown, as tall as the taller tab's content
            // where that fits.
            std::vector<RECT> tracks;
            std::vector<std::pair<int, int>> rowSpans;
            int contentHeight = 0, viewHeight = 0, scroll = 0;
            // From the switch turned on without a disc image (kAskDisc posted) until its dialog is done, or, with one
            // chosen, until its check's result is applied (OnChecked): Save's guard counts on it (Settling).
            bool askingDisc = false;
            // Open now: OnChecked's message box or Change...'s dialog, the costumes still being settled there (Settling; a
            // count, as one can open in the other's message loop).
            int settling = 0;
            bool done = false;
            HWND focus = nullptr; // the control the keyboard's focus was on last (dialog::NoteFocus)
            // The Keyboard tab: the input being given a key (kControls: none), whether the key's added to its keys, the key
            // taken last, whose repeats and release are swallowed (its message's virtual key), the input under the mouse on
            // the drawing, the row that's the rows' Tab stop, the line under the drawing (empty: the focused row's keys, or
            // the hint), whether the click a row's about to report was on its +, and each row's top in the tab's content.
            keyboard::Control choosing = keyboard::kControls;
            bool adding = false;
            WPARAM swallow = 0;
            keyboard::Control padHot = keyboard::kControls;
            keyboard::Control roving = keyboard::kControls;
            std::wstring keyLine;
            bool plusClicked = false;
            int keyRowTop[keyboard::kControls]{};

            Folder folder;
            GameOptions options;
            GameOptions loaded; // as the window opened with them: Save writes those the player changed

            // The disc images' check (StartChecking), on its thread: the DOAX2 disc image being checked (the disc's row
            // shows it; options.swimsuitDisc only once it passes), whether the costumes were turned on for it (they're off
            // again unless it passes), the launcher's window's disc image (its costume archives checked after it), the
            // band's line, the check's number (its messages carry it: a stopped one's are dropped), and its stop. Its
            // thread writes what's under checkLock alone, and posts.
            std::thread checker;
            std::wstring checkingDisc;
            bool turningOn = false;
            Disc doa4;
            std::wstring checkLine;
            WPARAM generation = 0;
            std::atomic<bool> stop{ false };
            std::mutex checkLock;
            std::wstring checkReport;  // the line, as the thread has it last
            bool reportPosted = false; // and kCheckReport is on its way
            Checked checkResult = Checked::kStopped;
            std::wstring checkProblem;
        };

        State* g_state = nullptr;

        HWND Control(int id)
        {
            const HWND control = GetDlgItem(g_state->window, id);
            return control || !g_state->body ? control : GetDlgItem(g_state->body, id);
        }

        int Scale(int value)
        {
            return MulDiv(value, int(g_state->dpi), 96);
        }

        std::wstring Text(int id)
        {
            const HWND control = Control(id);
            std::wstring text(size_t(GetWindowTextLengthW(control)) + 1, L'\0');
            text.resize(size_t(GetWindowTextW(control, text.data(), int(text.size()))));
            return text;
        }

        // The size of `text` in `font`: wrapped at `width`, or on one line if `width` is 0.
        SIZE TextSize(HFONT font, const std::wstring& text, int width)
        {
            const HDC dc = GetDC(g_state->window);
            const HGDIOBJ old = SelectObject(dc, font);
            RECT rect{ 0, 0, width, 0 };
            DrawTextW(dc, text.empty() ? L"Ag" : text.c_str(), -1, &rect,
                DT_CALCRECT | DT_NOPREFIX | (width ? DT_WORDBREAK | DT_EDITCONTROL : DT_SINGLELINE));
            SelectObject(dc, old);
            ReleaseDC(g_state->window, dc);
            return SIZE{ rect.right - rect.left, rect.bottom - rect.top };
        }

        int ButtonWidth(int id)
        {
            return std::max(Scale(96), int(TextSize(g_state->fonts.body, Text(id), 0).cx) + Scale(32));
        }

        void CreateFonts()
        {
            State& s = *g_state;
            dialog::Fonts fonts = dialog::MakeFonts(s.dpi);
            for (const HWND parent : { s.window, s.body })
            {
                for (HWND child = GetWindow(parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
                {
                    const int id = GetDlgCtrlID(child);
                    const bool isTab = TabAt(id) >= 0;
                    const bool semibold = id == kSwimsuitsGroup || (id >= kKeyHeadings && id < kKeyHeadings + kKeyHeadingCount);
                    SendMessageW(child, WM_SETFONT, WPARAM(id == kHeading ? fonts.heading : isTab ? fonts.display : semibold ? fonts.semibold : fonts.body), TRUE);
                }
            }
            dialog::DeleteFonts(s.fonts);
            s.fonts = fonts;
        }

        // --- The Keyboard tab ---

        // Its three columns (0 left, 1 right, 2 center Menu under the controller), top to bottom: an input's row, or a
        // heading (kHeadingItem + which).
        constexpr int kHeadingItem = 1000;
        constexpr int kLabelWidth = 42; // DIPs: a row's label, before its caps
        const std::vector<int> kKeyColumns[3] = {
            { kHeadingItem + 0, keyboard::kLT, keyboard::kLB, kHeadingItem + 1, keyboard::kLeftStickUp, keyboard::kLeftStickDown, keyboard::kLeftStickLeft,
                keyboard::kLeftStickRight, keyboard::kLeftStickClick, kHeadingItem + 2, keyboard::kDpadUp, keyboard::kDpadDown, keyboard::kDpadLeft,
                keyboard::kDpadRight },
            { kHeadingItem + 3, keyboard::kRT, keyboard::kRB, kHeadingItem + 4, keyboard::kA, keyboard::kB, keyboard::kX, keyboard::kY, kHeadingItem + 5,
                keyboard::kRightStickUp, keyboard::kRightStickDown, keyboard::kRightStickLeft, keyboard::kRightStickRight, keyboard::kRightStickClick },
            { kHeadingItem + 6, keyboard::kBack, keyboard::kStart },
        };
        const wchar_t* const kKeyHeadingText[kKeyHeadingCount] = { L"Left shoulder", L"Left stick", L"D-pad", L"Right shoulder", L"Face buttons",
            L"Right stick", L"Menu" };

        // Whether a heading heads at least one offered input in its column.
        bool HeadingShown(int heading)
        {
            for (const std::vector<int>& column : kKeyColumns)
            {
                const auto it = std::find(column.begin(), column.end(), kHeadingItem + heading);
                if (it == column.end())
                    continue;
                for (auto next = it + 1; next != column.end() && *next < kHeadingItem; ++next)
                {
                    if (keyboard::Offered(keyboard::Control(*next)))
                        return true;
                }
            }
            return false;
        }

        // An input's name, for the line under the drawing and the rows' accessible names.
        std::wstring ControlName(keyboard::Control control)
        {
            static const wchar_t* const names[keyboard::kControls] = { L"A", L"B", L"X", L"Y", L"LB", L"RB", L"LT", L"RT", L"Back", L"Start",
                L"D-pad Up", L"D-pad Down", L"D-pad Left", L"D-pad Right", L"Left stick Up", L"Left stick Down", L"Left stick Left",
                L"Left stick Right", L"Left stick Click", L"Right stick Up", L"Right stick Down", L"Right stick Left", L"Right stick Right",
                L"Right stick Click" };
            return control >= 0 && control < keyboard::kControls ? names[control] : L"";
        }

        // A row's label: under a heading, the direction or Click alone.
        std::wstring RowLabel(keyboard::Control control)
        {
            static const wchar_t* const parts[5] = { L"Up", L"Down", L"Left", L"Right", L"Click" };
            if (control >= keyboard::kDpadUp && control <= keyboard::kDpadRight)
                return parts[control - keyboard::kDpadUp];
            if (control >= keyboard::kLeftStickUp && control <= keyboard::kLeftStickClick)
                return parts[control - keyboard::kLeftStickUp];
            if (control >= keyboard::kRightStickUp && control <= keyboard::kRightStickClick)
                return parts[control - keyboard::kRightStickUp];
            return ControlName(control);
        }

        std::wstring Widen(const std::string& text)
        {
            return std::wstring(text.begin(), text.end()); // keyboard.h's names are ASCII
        }

        // A key as its cap shows it: the arrows as arrows, a punctuation key as the character it types in this PC's
        // layout, the others by their short names.
        std::wstring CapText(uint8_t key)
        {
            switch (key)
            {
            case VK_UP: return L"\u2191";
            case VK_DOWN: return L"\u2193";
            case VK_LEFT: return L"\u2190";
            case VK_RIGHT: return L"\u2192";
            default: break;
            }
            if ((key >= VK_OEM_1 && key <= VK_OEM_3) || (key >= VK_OEM_4 && key <= VK_OEM_8) || key == VK_OEM_102)
            {
                if (const UINT typed = MapVirtualKeyW(key, MAPVK_VK_TO_CHAR) & 0x7FFF; typed >= 0x21)
                    return std::wstring(1, wchar_t(typed));
            }
            return Widen(keyboard::ShortName(key));
        }

        // An input's keys in full ("X, K"; "none").
        std::wstring KeysText(keyboard::Control control)
        {
            const std::vector<uint8_t>& keys = g_state->options.keys[size_t(control)];
            if (keys.empty())
                return L"None";
            std::wstring text;
            for (const uint8_t key : keys)
                text += (text.empty() ? L"" : L", ") + Widen(keyboard::KeyName(key));
            return text;
        }

        HWND KeyRow(keyboard::Control control)
        {
            return control >= 0 && control < keyboard::kControls ? GetDlgItem(g_state->body, int(kKeyRows) + int(control)) : nullptr;
        }

        // The input whose row a control is, or kControls.
        keyboard::Control RowControl(HWND control)
        {
            const int id = control && GetParent(control) == g_state->body ? GetDlgCtrlID(control) : 0;
            return id >= kKeyRows && id < int(kKeyRows) + int(keyboard::kControls) ? keyboard::Control(id - kKeyRows) : keyboard::kControls;
        }

        // A row's caps, left to right after its label: its keys', or "Press a key" while it's given one (after them when
        // it's added), "None" where it has none, + where one can be added and the row's under the mouse or focused; "+N"
        // in place of the last where they don't all fit.
        enum CapKind
        {
            kKeyCap,
            kPlusCap,
            kMoreCap,
            kPressCap,
            kNoneCap,
        };
        struct Cap
        {
            RECT rect;
            CapKind kind;
            size_t key; // kKeyCap's index in the input's keys
            std::wstring text;
        };

        std::vector<Cap> CapsOf(keyboard::Control control, const RECT& row, bool plus)
        {
            State& s = *g_state;
            const std::vector<uint8_t>& keys = s.options.keys[size_t(control)];
            const bool choosing = s.choosing == control;
            std::vector<Cap> wanted;
            if (!choosing || s.adding)
            {
                for (size_t i = 0; i < keys.size(); i++)
                    wanted.push_back({ {}, kKeyCap, i, CapText(keys[i]) });
            }
            if (choosing)
                wanted.push_back({ {}, kPressCap, 0, L"Press a key" });
            else if (keys.empty())
                wanted.push_back({ {}, kNoneCap, 0, L"None" });
            else if (plus && keys.size() < size_t(keyboard::kMaxKeys))
                wanted.push_back({ {}, kPlusCap, 0, L"+" });
            const int height = Scale(20), top = (row.top + row.bottom - height) / 2, right = row.right - Scale(4);
            int x = row.left + Scale(kLabelWidth);
            std::vector<Cap> caps;
            for (size_t i = 0; i < wanted.size(); i++)
            {
                Cap cap = wanted[i];
                const int width = cap.kind == kNoneCap ? int(TextSize(s.fonts.body, cap.text, 0).cx)
                                                       : std::max(Scale(20), int(TextSize(s.fonts.body, cap.text, 0).cx) + Scale(12));
                if (x + width > right && !caps.empty())
                {
                    // The keys left as "+N", N of them, over the last that fitted if it doesn't fit after it. A + or a
                    // Press a key that doesn't fit is left out, not counted: Insert and the hint add a key too, and the
                    // line under the drawing says to press one.
                    const size_t hidden = size_t(std::count_if(wanted.begin() + ptrdiff_t(i), wanted.end(),
                        [](const Cap& later) { return later.kind == kKeyCap; }));
                    if (hidden == 0)
                        break;
                    Cap more{ {}, kMoreCap, 0, L"+" + std::to_wstring(hidden) };
                    const int moreWidth = std::max(Scale(20), int(TextSize(s.fonts.body, more.text, 0).cx) + Scale(12));
                    if (x + moreWidth > right)
                    {
                        x = caps.back().rect.left;
                        more.text = L"+" + std::to_wstring(hidden + 1);
                        caps.pop_back();
                    }
                    more.rect = RECT{ x, top, x + moreWidth, top + height };
                    caps.push_back(more);
                    break;
                }
                cap.rect = RECT{ x, top, x + width, top + height };
                caps.push_back(cap);
                x += width + Scale(4);
            }
            return caps;
        }

        // The rows' accessible names ("B: X, K", "B: press a key"), the drawing, and the line under it.
        void ShowKeys()
        {
            State& s = *g_state;
            for (int c = 0; c < keyboard::kControls; c++)
            {
                if (const HWND row = KeyRow(keyboard::Control(c)))
                {
                    const std::wstring name = ControlName(keyboard::Control(c)) + L": " + (s.choosing == c ? L"press a key" : KeysText(keyboard::Control(c)));
                    SetWindowTextW(row, name.c_str());
                    InvalidateRect(row, nullptr, FALSE);
                }
            }
            std::wstring line = s.keyLine;
            if (line.empty())
            {
                const keyboard::Control focused = RowControl(GetFocus());
                line = focused != keyboard::kControls ? ControlName(focused) + L": " + KeysText(focused)
                                                      : L"Select any control or button on the controller to bind a key.";
            }
            if (const HWND control = GetDlgItem(s.body, kKeyLine))
            {
                SetWindowTextW(control, line.c_str());
                InvalidateRect(control, nullptr, TRUE);
            }
            if (const HWND view = GetDlgItem(s.body, kPadView))
                InvalidateRect(view, nullptr, FALSE);
        }

        // Starts choosing an input's key, in place of its keys or added to them; and ends it, with what to say.
        void StartChoosing(keyboard::Control control, bool adding)
        {
            State& s = *g_state;
            if (control == keyboard::kControls || !keyboard::Offered(control))
                return;
            if (adding && s.options.keys[size_t(control)].size() >= size_t(keyboard::kMaxKeys))
            {
                s.keyLine = ControlName(control) + L" already has 3 keys. Right-click one to remove, or press Del to clear.";
                ShowKeys();
                return;
            }
            s.choosing = control;
            s.adding = adding;
            s.keyLine = (adding ? L"Press an additional key for " : L"Press a key for ") + ControlName(control) + L" (Esc cancels, Del clears)";
            ShowKeys();
        }

        void StopChoosing(const std::wstring& line = {})
        {
            State& s = *g_state;
            if (s.choosing == keyboard::kControls)
                return;
            s.choosing = keyboard::kControls;
            s.keyLine = line;
            ShowKeys();
        }

        // The key a key message is: Shift and Ctrl as the left or right one (their scan code, their extended bit).
        uint8_t KeyOf(const MSG& message)
        {
            const UINT scan = (UINT(message.lParam) >> 16) & 0xFF;
            const bool extended = (message.lParam >> 24) & 1;
            switch (message.wParam)
            {
            case VK_SHIFT:
                return uint8_t(MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX));
            case VK_CONTROL:
                return extended ? VK_RCONTROL : VK_LCONTROL;
            case VK_MENU:
                return extended ? VK_RMENU : VK_LMENU;
            default:
                return uint8_t(message.wParam);
            }
        }

        // The Keyboard tab's share of the window's loop, before the dialog keys: a key while one's chosen, a taken key's
        // repeats and release, and the keys of a row with the keyboard's focus. True if it took the message.
        bool TakeKeyMessage(const MSG& message)
        {
            State& s = *g_state;
            const bool down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
            const bool up = message.message == WM_KEYUP || message.message == WM_SYSKEYUP;
            const bool character = message.message == WM_CHAR || message.message == WM_SYSCHAR || message.message == WM_DEADCHAR ||
                                   message.message == WM_SYSDEADCHAR;
            if (s.choosing != keyboard::kControls)
            {
                // A click anywhere cancels (and on a row or the drawing, its own handler starts choosing that one).
                if (message.message == WM_LBUTTONDOWN || message.message == WM_RBUTTONDOWN || message.message == WM_NCLBUTTONDOWN ||
                    message.message == WM_NCRBUTTONDOWN || message.message == WM_MBUTTONDOWN)
                {
                    StopChoosing();
                    return false;
                }
                if (character)
                    return true;
                if (up)
                {
                    if (message.wParam == s.swallow)
                        s.swallow = 0;
                    return true;
                }
                if (!down)
                    return false;
                if (message.lParam & (1 << 30))
                    return true; // a repeat
                uint8_t key = KeyOf(message);
                bool alt = GetKeyState(VK_MENU) < 0;
                // AltGr: Windows sends a left Ctrl of its own just before the right Alt, at the same time. That pair is
                // Alt, refused (the game ignores the keyboard while Alt is held), its Alt swallowed too.
                if (message.wParam == VK_CONTROL && !((message.lParam >> 24) & 1))
                {
                    MSG next{};
                    if (PeekMessageW(&next, message.hwnd, WM_KEYDOWN, WM_SYSKEYDOWN, PM_NOREMOVE) && next.wParam == VK_MENU && ((next.lParam >> 24) & 1) &&
                        next.time == message.time)
                    {
                        PeekMessageW(&next, message.hwnd, next.message, next.message, PM_REMOVE);
                        key = VK_RMENU;
                        alt = false;
                    }
                }
                if (alt && message.wParam == VK_F4)
                {
                    StopChoosing(); // Alt+F4 closes the window, as ever
                    return false;
                }
                if (message.wParam == VK_ESCAPE)
                {
                    s.swallow = message.wParam;
                    StopChoosing();
                    return true;
                }
                if (message.wParam == VK_DELETE)
                {
                    const keyboard::Control control = s.choosing;
                    s.options.keys[size_t(control)].clear();
                    s.swallow = message.wParam;
                    StopChoosing(L"Cleared all keys for " + ControlName(control) + L".");
                    return true;
                }
                const char* refused = alt && message.wParam != VK_MENU ? keyboard::Refused(VK_MENU) : keyboard::Refused(key);
                if (refused)
                {
                    s.keyLine = Widen(refused);
                    ShowKeys();
                    return true;
                }
                const keyboard::Control control = s.choosing;
                const bool adding = s.adding;
                bool changed = false;
                const keyboard::Control from = keyboard::Assign(s.options.keys, control, key, adding, &changed);
                const std::wstring keyName = Widen(keyboard::KeyName(key));
                s.swallow = message.wParam;
                StopChoosing(from != keyboard::kControls
                        ? L"Moved " + keyName + L" from " + ControlName(from) + L" to " + ControlName(control) + L"."
                        : (adding ? L"Added " : L"Bound ") + keyName + L" to " + ControlName(control) + L".");
                return true;
            }
            if (message.message == WM_SYSKEYDOWN && message.wParam == 'R' && !(message.lParam & (1 << 30)))
            {
                // Alt+R: Reset to defaults (no mnemonic on its button, so that a letter typed on a row doesn't press it).
                s.swallow = message.wParam;
                SendMessageW(s.window, WM_COMMAND, MAKEWPARAM(kKeyReset, BN_CLICKED), LPARAM(GetDlgItem(s.body, kKeyReset)));
                return true;
            }
            if (s.swallow)
            {
                if ((down && message.wParam == s.swallow) || character)
                    return true;
                if (up && message.wParam == s.swallow)
                {
                    s.swallow = 0;
                    return true;
                }
            }
            const keyboard::Control row = RowControl(message.hwnd);
            if (row == keyboard::kControls || message.message != WM_KEYDOWN || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_CONTROL) < 0)
                return false;
            switch (message.wParam)
            {
            case VK_RETURN:
                // Choosing its key (the dialog keys would press Save, the default button).
                s.swallow = VK_RETURN;
                StartChoosing(row, false);
                return true;
            case VK_INSERT:
                StartChoosing(row, true);
                return true;
            case VK_DELETE:
                s.options.keys[size_t(row)].clear();
                s.keyLine = L"Cleared all keys for " + ControlName(row) + L".";
                ShowKeys();
                return true;
            case VK_UP:
            case VK_DOWN:
            case VK_LEFT:
            case VK_RIGHT:
            {
                // Up and down a column, past its headings; left and right across Left (0) <-> Center Menu (2) <-> Right (1).
                int column = 0;
                for (int col = 0; col < 3; col++)
                {
                    if (std::find(kKeyColumns[col].begin(), kKeyColumns[col].end(), int(row)) != kKeyColumns[col].end())
                    {
                        column = col;
                        break;
                    }
                }
                const auto nearestIn = [&](int col, int maxDist = INT_MAX) {
                    keyboard::Control found = keyboard::kControls;
                    int best = maxDist;
                    for (const int item : kKeyColumns[col])
                    {
                        if (item >= keyboard::kControls || !KeyRow(keyboard::Control(item)))
                            continue;
                        const int distance = std::abs(s.keyRowTop[item] - s.keyRowTop[row]);
                        if (distance < best)
                        {
                            best = distance;
                            found = keyboard::Control(item);
                        }
                    }
                    return found;
                };
                keyboard::Control next = keyboard::kControls;
                if (message.wParam == VK_UP || message.wParam == VK_DOWN)
                {
                    const std::vector<int>& items = kKeyColumns[column];
                    const auto at = std::find(items.begin(), items.end(), int(row));
                    if (message.wParam == VK_DOWN)
                    {
                        for (auto it = at + 1; it != items.end() && next == keyboard::kControls; ++it)
                            next = *it < keyboard::kControls && KeyRow(keyboard::Control(*it)) ? keyboard::Control(*it) : keyboard::kControls;
                    }
                    else
                    {
                        for (auto it = at; it != items.begin() && next == keyboard::kControls;)
                        {
                            --it;
                            next = *it < keyboard::kControls && KeyRow(keyboard::Control(*it)) ? keyboard::Control(*it) : keyboard::kControls;
                        }
                    }
                }
                else if (message.wParam == VK_RIGHT)
                {
                    if (column == 0)
                    {
                        next = nearestIn(2, Scale(48));
                        if (next == keyboard::kControls)
                            next = nearestIn(1);
                    }
                    else if (column == 2)
                        next = nearestIn(1);
                }
                else if (message.wParam == VK_LEFT)
                {
                    if (column == 1)
                    {
                        next = nearestIn(2, Scale(48));
                        if (next == keyboard::kControls)
                            next = nearestIn(0);
                    }
                    else if (column == 2)
                        next = nearestIn(0);
                }
                if (next != keyboard::kControls)
                    SetFocus(KeyRow(next));
                return true;
            }
            default:
                return false;
            }
        }

        // The rows' Tab stop follows the keyboard's focus among them, and the line shows the focused row's keys.
        void KeyFocusChanged(HWND focus)
        {
            State& s = *g_state;
            const keyboard::Control row = RowControl(focus);
            if (row != keyboard::kControls && row != s.roving)
            {
                if (const HWND old = KeyRow(s.roving))
                    SetWindowLongW(old, GWL_STYLE, GetWindowLongW(old, GWL_STYLE) & ~WS_TABSTOP);
                SetWindowLongW(focus, GWL_STYLE, GetWindowLongW(focus, GWL_STYLE) | WS_TABSTOP);
                s.roving = row;
            }
            if (s.choosing == keyboard::kControls)
                s.keyLine.clear();
            ShowKeys();
        }

        // A row's: whether a click is on its + (decided as the button's let go, before the click's reported; each press
        // starts again), and a right-click on a key's cap, which takes that key away.
        LRESULT CALLBACK RowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
        {
            State* state = g_state;
            if (state && (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK))
                state->plusClicked = false;
            else if (state && message == WM_LBUTTONUP)
            {
                RECT rect{};
                GetClientRect(window, &rect);
                const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                for (const Cap& cap : CapsOf(RowControl(window), rect, true))
                    state->plusClicked = state->plusClicked || (cap.kind == kPlusCap && PtInRect(&cap.rect, point));
            }
            else if (state && message == WM_RBUTTONUP)
            {
                const keyboard::Control control = RowControl(window);
                RECT rect{};
                GetClientRect(window, &rect);
                const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                for (const Cap& cap : CapsOf(control, rect, true))
                {
                    if (cap.kind == kKeyCap && PtInRect(&cap.rect, point))
                    {
                        std::vector<uint8_t>& keys = state->options.keys[size_t(control)];
                        const std::wstring name = Widen(keyboard::KeyName(keys[cap.key]));
                        keys.erase(keys.begin() + ptrdiff_t(cap.key));
                        state->keyLine = L"Removed " + name + L" from " + ControlName(control) +
                            (keys.empty() ? L" (now unbound)." : L". Remaining: " + KeysText(control));
                        ShowKeys();
                        break;
                    }
                }
                return 0;
            }
            else if (message == WM_NCDESTROY)
                RemoveWindowSubclass(window, RowProc, 0);
            return DefSubclassProc(window, message, wParam, lParam);
        }

        // A row: its label (a face button's in a ring of its color) and its caps, the background lighter under the mouse,
        // the focus ring around it.
        LRESULT DrawKeyRow(const NMCUSTOMDRAW& draw, keyboard::Control control)
        {
            if (draw.dwDrawStage != CDDS_PREPAINT)
                return CDRF_DODEFAULT;
            const State& s = *g_state;
            const theme::Palette& c = theme::Colors();
            const HDC dc = draw.hdc;
            const RECT rect = draw.rc;
            const LRESULT cues = SendMessageW(draw.hdr.hwndFrom, WM_QUERYUISTATE, 0, 0);
            const bool focused = (draw.uItemState & CDIS_FOCUS) && !(cues & UISF_HIDEFOCUS);
            const bool hot = (draw.uItemState & CDIS_HOT) || s.padHot == control;
            const int line = std::max(1, Scale(1));
            theme::Fill(dc, rect, c.card);
            if ((hot || s.choosing == control) && !c.highContrast)
                theme::Rounded(dc, rect, Scale(4), c.hover);
            const HGDIOBJ old = SelectObject(dc, s.fonts.body);
            SetBkMode(dc, TRANSPARENT);
            RECT label = rect;
            label.left += Scale(4);
            label.right = rect.left + Scale(kLabelWidth) - Scale(4);
            if (control >= keyboard::kA && control <= keyboard::kY)
            {
                // A face button's letter in a ring of its color (the system's text color in a high contrast theme).
                constexpr COLORREF light[4] = { RGB(0x2F, 0x86, 0x26), RGB(0xC0, 0x2A, 0x2A), RGB(0x26, 0x62, 0xC4), RGB(0xB3, 0x80, 0x00) };
                constexpr COLORREF dark[4] = { RGB(0x5C, 0xC4, 0x4E), RGB(0xEB, 0x5A, 0x5A), RGB(0x5C, 0x97, 0xF2), RGB(0xF2, 0xC2, 0x30) };
                const COLORREF color = c.highContrast ? c.text : (c.dark ? dark : light)[control - keyboard::kA];
                const int size = Scale(18), y = (rect.top + rect.bottom - size) / 2;
                const RECT ring{ label.left, y, label.left + size, y + size };
                theme::Rounded(dc, ring, size / 2, CLR_INVALID, color, std::max(1, Scale(1) + Scale(1) / 2));
                const HGDIOBJ semibold = SelectObject(dc, s.fonts.semibold);
                SetTextColor(dc, color);
                RECT letter = ring;
                const wchar_t text[2] = { L"ABXY"[control - keyboard::kA], 0 };
                DrawTextW(dc, text, -1, &letter, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, semibold);
            }
            else
            {
                SetTextColor(dc, keyboard::Offered(control) ? c.text : c.faint);
                const std::wstring text = RowLabel(control);
                DrawTextW(dc, text.c_str(), -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            for (const Cap& cap : CapsOf(control, rect, hot || focused))
            {
                COLORREF fill = c.button, edge = c.edge != CLR_INVALID ? c.edge : c.fieldEdge, text = c.buttonText;
                switch (cap.kind)
                {
                case kPressCap:
                    fill = c.highContrast ? c.selection : c.primary;
                    edge = CLR_INVALID;
                    text = c.highContrast ? c.selectionText : c.primaryText;
                    break;
                case kPlusCap:
                case kMoreCap:
                    fill = CLR_INVALID;
                    edge = c.highContrast ? c.text : c.faint;
                    text = c.muted;
                    break;
                case kNoneCap:
                    fill = edge = CLR_INVALID;
                    text = hot ? c.muted : c.faint;
                    break;
                case kKeyCap:
                    break;
                }
                if (fill != CLR_INVALID || edge != CLR_INVALID)
                    theme::Rounded(dc, cap.rect, Scale(4), fill, edge, edge != CLR_INVALID ? line : 0);
                SetTextColor(dc, text);
                RECT inside = cap.rect;
                DrawTextW(dc, cap.text.c_str(), -1, &inside, (cap.kind == kNoneCap ? DT_LEFT : DT_CENTER) | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            SelectObject(dc, old);
            if (focused)
                theme::Rounded(dc, rect, Scale(4), CLR_INVALID, c.focus, std::max(2, Scale(2)));
            return CDRF_SKIPDEFAULT;
        }

        // The drawing's window: the controller with the input given a key, the focused row's and the one under the mouse
        // marked; a click on an input starts choosing its key.
        LRESULT CALLBACK PadProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            State* state = g_state;
            if (!state || !state->window)
                return DefWindowProcW(window, message, wParam, lParam);
            State& s = *state;
            switch (message)
            {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                const HDC dc = BeginPaint(window, &paint);
                RECT client{};
                GetClientRect(window, &client);
                // Drawn off the screen first, so that the mouse's marks don't flicker.
                const HDC memory = CreateCompatibleDC(dc);
                const HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
                const HGDIOBJ old = SelectObject(memory, bitmap);
                const COLORREF backdrop = theme::Colors().card;
                theme::Fill(memory, client, backdrop);
                pad::Look look;
                look.dpi = s.dpi;
                look.choosing = s.choosing;
                look.focus = RowControl(GetFocus());
                look.hot = s.padHot;
                look.backdrop = backdrop;
                const SIZE size = pad::Size(s.dpi);
                pad::Draw(memory, POINT{ (client.right - size.cx) / 2, 0 }, look);
                BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
                SelectObject(memory, old);
                DeleteObject(bitmap);
                DeleteDC(memory);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_MOUSEMOVE:
            case WM_MOUSELEAVE:
            {
                keyboard::Control hot = keyboard::kControls;
                if (message == WM_MOUSEMOVE)
                {
                    RECT client{};
                    GetClientRect(window, &client);
                    const SIZE size = pad::Size(s.dpi);
                    hot = pad::At(POINT{ GET_X_LPARAM(lParam) - (client.right - size.cx) / 2, GET_Y_LPARAM(lParam) }, s.dpi);
                    TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window, 0 };
                    TrackMouseEvent(&track);
                }
                if (hot != s.padHot)
                {
                    const HWND before = KeyRow(s.padHot), after = KeyRow(hot);
                    s.padHot = hot;
                    InvalidateRect(window, nullptr, FALSE);
                    for (const HWND row : { before, after })
                    {
                        if (row)
                            InvalidateRect(row, nullptr, FALSE);
                    }
                }
                return 0;
            }
            case WM_SETCURSOR:
                if (LOWORD(lParam) == HTCLIENT && s.padHot != keyboard::kControls)
                {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
                break;
            case WM_LBUTTONDOWN:
            {
                RECT client{};
                GetClientRect(window, &client);
                const SIZE size = pad::Size(s.dpi);
                const keyboard::Control control = pad::At(POINT{ GET_X_LPARAM(lParam) - (client.right - size.cx) / 2, GET_Y_LPARAM(lParam) }, s.dpi);
                if (const HWND row = KeyRow(control))
                {
                    SetFocus(row);
                    StartChoosing(control, false);
                }
                return 0;
            }
            default:
                break;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }

        void CreateControls(HINSTANCE instance)
        {
            State& s = *g_state;
            const auto create = [&](HWND parent, int id, const wchar_t* type, const wchar_t* text, DWORD style, DWORD exStyle = 0) {
                return CreateWindowExW(exStyle, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, parent, HMENU(INT_PTR(id)), instance, nullptr);
            };
            // The rows go in the body, a control parent, so that the dialog keys go into it (IsDialogMessage).
            const auto add = [&](int id, const wchar_t* type, const wchar_t* text, DWORD style) {
                create(s.body, id, type, text, style);
            };
            // In the tab order. Each switch is a group of radio buttons, from its first part to the next WS_GROUP control:
            // the labels between them are WS_GROUP too. The arrow keys move between its parts, choosing them. The tab strip
            // is such a group too, ended by the body's WS_GROUP.
            const DWORD label = SS_LEFT | SS_NOPREFIX | WS_GROUP;
            create(s.window, kHeading, WC_STATICW, L"Options", label);
            for (int tab = 0; tab < kTabs; tab++)
                create(s.window, kFirstTab + tab, WC_BUTTONW, kTabNames[tab], BS_AUTORADIOBUTTON | WS_TABSTOP | (tab ? 0 : WS_GROUP));
            s.body = create(s.window, kBody, kBodyClassName, L"", WS_CLIPCHILDREN | WS_VSCROLL | WS_GROUP, WS_EX_CONTROLPARENT);
            theme::StyleScrollBars(s.body);
            for (const std::vector<int>& rows : kTabRows)
            {
                for (const int row : rows)
                {
                    if (!Offered(row))
                        continue;
                    if (row == kSwimsuits)
                        add(kSwimsuitsGroup, WC_STATICW, L"Dead or Alive Xtreme 2", label);
                    add(RowId(row, kLabel), WC_STATICW, kRowText[row].label, label);
                    for (size_t part = 0; part < kRowText[row].parts.size(); part++)
                        add(RowId(row, kPart + int(part)), WC_BUTTONW, kRowText[row].parts[part], BS_AUTORADIOBUTTON | WS_TABSTOP | (part ? 0 : WS_GROUP));
                    if (HasNote(row))
                        add(RowId(row, kNote), WC_STATICW, L"", label);
                    if (row == kSwimsuits)
                    {
                        // The disc image they're made from: its path compacted to fit (Layout), and a button to choose it.
                        add(kDiscLabel, WC_STATICW, L"DOAX2 disc image", label);
                        add(kDiscPath, WC_STATICW, L"", SS_LEFTNOWORDWRAP | SS_NOPREFIX | WS_GROUP);
                        add(kDiscChange, WC_BUTTONW, L"&Change...", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP);
                    }
                }
            }
            // The Keyboard tab: its rows, each a push button the window draws (one Tab stop for them all: the first, then
            // the one focused last, KeyFocusChanged), in reading order; its group headings, the drawing, the status line,
            // Reset, and the persistent usage hint.
            for (const std::vector<int>& column : kKeyColumns)
            {
                for (size_t i = 0; i < column.size(); i++)
                {
                    const int item = column[i];
                    if (item >= kHeadingItem)
                    {
                        if (HeadingShown(item - kHeadingItem))
                            add(kKeyHeadings + item - kHeadingItem, WC_STATICW, kKeyHeadingText[item - kHeadingItem], label);
                    }
                    else if (item < keyboard::kControls && keyboard::Offered(keyboard::Control(item)))
                    {
                        const bool first = s.roving == keyboard::kControls;
                        const HWND row = create(s.body, kKeyRows + item, WC_BUTTONW, L"", BS_PUSHBUTTON | (first ? WS_TABSTOP | WS_GROUP : 0));
                        SetWindowSubclass(row, RowProc, 0, 0);
                        if (first)
                            s.roving = keyboard::Control(item);
                    }
                }
            }
            create(s.body, kPadView, kPadClassName, L"", WS_GROUP);
            add(kKeyLine, WC_STATICW, L"", SS_CENTER | SS_NOPREFIX | WS_GROUP);
            add(kKeyHint, WC_STATICW, L"Click a control to rebind  \u00B7  + to add a key  \u00B7  Right-click a key to remove  \u00B7  Del to clear",
                SS_CENTER | SS_NOPREFIX | WS_GROUP);
            add(kKeyReset, WC_BUTTONW, L"Reset to defaults", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP); // Alt+R: TakeKeyMessage
            // The band's line, left of the buttons, while the disc images are checked (ShowChecking).
            if (Offered(kSwimsuits))
                ShowWindow(create(s.window, kCheckLine, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | WS_GROUP), SW_HIDE);
            create(s.window, kSave, WC_BUTTONW, L"Save", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP);
            create(s.window, kCancel, WC_BUTTONW, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP);
        }

        // The disc image's row, which only DOAX2's costumes use: grayed while they're off, its label and path in the faint
        // color (WM_CTLCOLORSTATIC: disabled, the statics would be drawn in the system's gray whatever the colors) and
        // Change... disabled, which Tab then skips.
        void ShowDiscRow()
        {
            if (!Offered(kSwimsuits))
                return;
            EnableWindow(Control(kDiscChange), g_state->options.swimsuits);
            for (const int id : { kDiscLabel, kDiscPath })
                InvalidateRect(Control(id), nullptr, TRUE);
        }

        // The switches' parts as the options choose them, the notes under them, the disc image's row, and the tab shown.
        void ShowChoices()
        {
            for (int row = 0; row < kRows; row++)
            {
                if (!Offered(row))
                    continue;
                const int chosen = PartOf(g_state->options, row);
                for (size_t part = 0; part < kRowText[row].parts.size(); part++)
                    SendMessageW(Control(RowId(row, kPart + int(part))), BM_SETCHECK, int(part) == chosen ? BST_CHECKED : BST_UNCHECKED, 0);
                if (const HWND note = Control(RowId(row, kNote)))
                    SetWindowTextW(note, Note(row, chosen).c_str());
            }
            ShowDiscRow();
            ShowKeys();
            for (int tab = 0; tab < kTabs; tab++)
                SendMessageW(Control(kFirstTab + tab), BM_SETCHECK, tab == g_state->tab ? BST_CHECKED : BST_UNCHECKED, 0);
        }

        // The row and part of a switch's radio button, or false.
        bool PartAt(int id, int& row, int& part)
        {
            if (id < kRowIds || id >= RowId(kRows, 0))
                return false;
            row = (id - kRowIds) / 10;
            part = (id - kRowIds) % 10 - kPart;
            return part >= 0 && part < int(kRowText[row].parts.size());
        }

        // The work area of `monitor`, for testing no taller than DEBUG_LAUNCHER_WORK_AREA says (in DIPs: a smaller
        // screen's, or one at a larger scale).
        RECT WorkArea(HMONITOR monitor)
        {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            GetMonitorInfoW(monitor, &info);
            RECT work = info.rcWork;
            if (const char* cap = std::getenv(GAME_PREFIX "_DEBUG_LAUNCHER_WORK_AREA"); cap && std::atoi(cap) > 0)
                work.bottom = std::min(work.bottom, LONG(work.top + Scale(std::atoi(cap))));
            return work;
        }

        // Shows the body's content from `position` down (clamped), the scroll bar's thumb there.
        void ScrollTo(int position)
        {
            State& s = *g_state;
            position = std::clamp(position, 0, std::max(0, s.contentHeight - s.viewHeight));
            if (position == s.scroll)
                return;
            const int by = s.scroll - position;
            s.scroll = position;
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_POS;
            info.nPos = position;
            SetScrollInfo(s.body, SB_VERT, &info, TRUE);
            // The controls too, those out of view included (no rectangle).
            ScrollWindowEx(s.body, 0, by, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
            UpdateWindow(s.body);
        }

        // Scrolls the body so that a control in it is in view: its whole row if it's a switch's part (with its note), with
        // the room between rows around it.
        void ScrollIntoView(HWND control)
        {
            State& s = *g_state;
            if (!control || !IsChild(s.body, control))
                return;
            int row = 0, part = 0, top = 0, bottom = 0;
            if (PartAt(GetDlgCtrlID(control), row, part))
            {
                top = s.rowSpans[size_t(row)].first;
                bottom = s.rowSpans[size_t(row)].second;
            }
            else
            {
                RECT rect{};
                GetWindowRect(control, &rect);
                MapWindowPoints(nullptr, s.body, reinterpret_cast<POINT*>(&rect), 2);
                top = rect.top + s.scroll;
                bottom = rect.bottom + s.scroll;
            }
            const int room = Scale(14);
            if (bottom + room > s.scroll + s.viewHeight)
                ScrollTo(bottom + room - s.viewHeight);
            if (top - room < s.scroll)
                ScrollTo(top - room);
        }

        // A tab's rows laid out in the body's content from its top, at the window's scale: the labels in a column
        // `labels` wide, the switches right of it, each with its note under it (if it has one, as tall as its longest),
        // and DOAX2's costumes under their group's heading, the disc image's row after them. Their places, the switches'
        // tracks and the rows' spans (DOAX2's costumes' with the heading) go into those given (any may be null). Returns
        // the content's height.
        // The Keyboard tab laid out in the body's content from its top: two symmetric side columns of grouped rows
        // (224 DIPs wide, the width the window leaves them; 10 DIPs between groups), the two-view controller drawing
        // centered between them at the top,
        // the status line, the Menu group (Back, Start) and Reset under it, and a persistent usage hint along the bottom.
        // Returns the content's height.
        int LayoutKeys(std::vector<std::pair<int, RECT>>* places)
        {
            State& s = *g_state;
            const int width = Scale(kWindowWidth), margin = Scale(24), gap = Scale(36), middle = Scale(200);
            const int column = Scale((kWindowWidth - 2 * 24 - 2 * 36 - 200) / 2);
            const int lefts[2] = { margin, margin + column + gap + middle + gap }, center = margin + column + gap;
            const int pitch = Scale(24), line = TextSize(s.fonts.body, L"", 0).cy;
            const int heading = line + Scale(4), groupGap = Scale(10), labelInset = Scale(4);
            const auto place = [&](int id, int x, int y, int cx, int cy) {
                if (places)
                    places->emplace_back(id, RECT{ x, y, x + cx, y + cy });
            };
            int sideHeight = 0;
            for (int side = 0; side < 2; side++)
            {
                int y = 0;
                const std::vector<int>& items = kKeyColumns[side];
                for (size_t i = 0; i < items.size(); i++)
                {
                    const int item = items[i];
                    if (item >= kHeadingItem)
                    {
                        if (!HeadingShown(item - kHeadingItem))
                            continue;
                        if (y > 0)
                            y += groupGap;
                        place(kKeyHeadings + item - kHeadingItem, lefts[side] + labelInset, y, column - labelInset, line);
                        y += heading;
                    }
                    else if (keyboard::Offered(keyboard::Control(item)))
                    {
                        place(kKeyRows + item, lefts[side], y, column, pitch);
                        s.keyRowTop[item] = y;
                        y += pitch;
                    }
                }
                sideHeight = std::max(sideHeight, y);
            }
            const SIZE drawing = pad::Size(s.dpi);
            place(kPadView, center, 0, middle, drawing.cy);
            const int statusTop = drawing.cy + Scale(8), statusHeight = 2 * line + Scale(4);
            place(kKeyLine, center, statusTop, middle, statusHeight);

            // Center Menu group (Back, Start) directly below the status line.
            int centerY = statusTop + statusHeight + Scale(4);
            const int menuLeft = center + (middle - column) / 2;
            for (const int item : kKeyColumns[2])
            {
                if (item >= kHeadingItem)
                {
                    if (!HeadingShown(item - kHeadingItem))
                        continue;
                    place(kKeyHeadings + item - kHeadingItem, menuLeft + labelInset, centerY, column - labelInset, line);
                    centerY += heading;
                }
                else if (keyboard::Offered(keyboard::Control(item)))
                {
                    place(kKeyRows + item, menuLeft, centerY, column, pitch);
                    s.keyRowTop[item] = centerY;
                    centerY += pitch;
                }
            }
            const int row = theme::ControlHeight(s.dpi), resetWidth = ButtonWidth(kKeyReset);
            const int resetY = std::max(sideHeight - row, centerY + Scale(10));
            place(kKeyReset, center + (middle - resetWidth) / 2, resetY, resetWidth, row);

            const int columnsBottom = std::max(sideHeight, resetY + row);
            const int hintTop = columnsBottom + Scale(12);
            place(kKeyHint, margin, hintTop, width - 2 * margin, line);
            return hintTop + line + Scale(4);
        }

        int LayoutTab(int tab, int labels, std::vector<std::pair<int, RECT>>* places, std::vector<RECT>* tracks,
            std::vector<std::pair<int, int>>* spans)
        {
            State& s = *g_state;
            if (tab == kKeyboardTab)
                return LayoutKeys(places);
            const int width = Scale(kWindowWidth), margin = Scale(24), right = width - margin;
            const int line = TextSize(s.fonts.body, L"", 0).cy, row = theme::ControlHeight(s.dpi), lineY = (row - line) / 2;
            const int column = margin + labels + Scale(24), noteWidth = right - column;
            const int padding = theme::TrackPadding(s.dpi);
            const auto place = [&](int id, int x, int y, int cx, int cy) {
                if (places)
                    places->emplace_back(id, RECT{ x, y, x + cx, y + cy });
            };
            int y = 0;
            for (const int r : kTabRows[tab])
            {
                if (!Offered(r))
                    continue;
                const int top = y;
                if (r == kSwimsuits)
                {
                    // Their group's heading, with more room above it than between rows.
                    if (y > 0)
                        y += Scale(8);
                    const int height = TextSize(s.fonts.semibold, Text(kSwimsuitsGroup), 0).cy;
                    place(kSwimsuitsGroup, margin, y, right - margin, height);
                    y += height + Scale(10);
                }
                place(RowId(r, kLabel), margin, y + lineY, labels + Scale(8), line);
                const std::vector<const wchar_t*>& parts = kRowText[r].parts;
                int partWidth = 0;
                for (const wchar_t* part : parts)
                    partWidth = std::max(partWidth, int(TextSize(s.fonts.body, part, 0).cx) + Scale(28));
                for (size_t part = 0; part < parts.size(); part++)
                    place(RowId(r, kPart + int(part)), column + padding + int(part) * partWidth, y + padding, partWidth, row - 2 * padding);
                if (tracks)
                    tracks->push_back(RECT{ column, y, column + 2 * padding + int(parts.size()) * partWidth, y + row });
                y += row;
                if (HasNote(r))
                {
                    int noteHeight = 0;
                    for (size_t part = 0; part < parts.size(); part++)
                        noteHeight = std::max(noteHeight, int(TextSize(s.fonts.body, Note(r, int(part)), noteWidth).cy));
                    place(RowId(r, kNote), column, y + Scale(5), noteWidth, noteHeight);
                    y += Scale(5) + noteHeight;
                }
                if (spans)
                    (*spans)[size_t(r)] = { top, y };
                y += Scale(14);
                if (r == kSwimsuits)
                {
                    // The disc image's row: its label in the column, its path with its middle left out (...) where it's
                    // too long (the file's name stays), its button at the right.
                    // While one's checked, it (it's the costumes' once it passes).
                    const int buttonWidth = ButtonWidth(kDiscChange), pathWidth = right - column - buttonWidth - Scale(12);
                    const std::wstring& disc = s.checkingDisc.empty() ? s.options.swimsuitDisc : s.checkingDisc;
                    const std::wstring shown = dialog::CompactPath(s.window, s.fonts.body, disc.empty() ? L"None selected" : disc, pathWidth);
                    SetWindowTextW(Control(kDiscPath), shown.c_str());
                    place(kDiscLabel, margin, y + lineY, labels + Scale(8), line);
                    place(kDiscPath, column, y + lineY, pathWidth, line);
                    place(kDiscChange, right - buttonWidth, y, buttonWidth, row);
                    y += row + Scale(14);
                }
            }
            return y + Scale(4);
        }

        // The controls of a tab's rows.
        std::vector<int> ControlsOf(int tab)
        {
            std::vector<int> ids;
            if (tab == kKeyboardTab)
            {
                for (int c = 0; c < keyboard::kControls; c++)
                {
                    if (KeyRow(keyboard::Control(c)))
                        ids.push_back(kKeyRows + c);
                }
                for (int heading = 0; heading < kKeyHeadingCount; heading++)
                {
                    if (GetDlgItem(g_state->body, kKeyHeadings + heading))
                        ids.push_back(kKeyHeadings + heading);
                }
                ids.insert(ids.end(), { kPadView, kKeyLine, kKeyHint, kKeyReset });
                return ids;
            }
            for (const int r : kTabRows[tab])
            {
                if (!Offered(r))
                    continue;
                ids.push_back(RowId(r, kLabel));
                if (HasNote(r))
                    ids.push_back(RowId(r, kNote));
                for (size_t part = 0; part < kRowText[r].parts.size(); part++)
                    ids.push_back(RowId(r, kPart + int(part)));
                if (r == kSwimsuits)
                    ids.insert(ids.end(), { kSwimsuitsGroup, kDiscLabel, kDiscPath, kDiscChange });
            }
            return ids;
        }

        // Places the controls at the window's scale, top to bottom, and sizes the window to them, as tall as its
        // monitor's work area allows: the heading, the tab strip, the body with the shown tab's rows (the other tab's
        // hidden) as tall as the taller tab's, and the band. Where the rows don't fit, they scroll in the body (wider by
        // its scroll bar, on both tabs), the heading and the strip above it and the band below it staying. `suggested` is
        // where WM_DPICHANGED moves the window.
        void Layout(const RECT* suggested = nullptr)
        {
            State& s = *g_state;
            const int width = Scale(kWindowWidth), margin = Scale(24), inner = width - 2 * margin;
            const int row = theme::ControlHeight(s.dpi);
            const auto fix = [](int id, int x, int y, int cx, int cy) {
                SetWindowPos(Control(id), nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            };

            s.headerBottom = theme::HeaderBarHeight(s.dpi);
            ShowWindow(Control(kHeading), SW_HIDE);
            fix(kHeading, margin, 0, inner, 0);

            // The tab strip: each tab its uppercase text's width and some room either side.
            const int stripTop = s.headerBottom + Scale(8), tabPadding = Scale(10);
            int x = margin - tabPadding;
            for (int tab = 0; tab < kTabs; tab++)
            {
                std::wstring upper = kTabNames[tab];
                for (wchar_t& ch : upper)
                {
                    if (ch >= L'a' && ch <= L'z')
                        ch = wchar_t(ch - L'a' + L'A');
                }
                const int tabWidth = int(TextSize(s.fonts.display, upper, 0).cx) + 2 * tabPadding + Scale(4);
                fix(kFirstTab + tab, x, stripTop, tabWidth, row);
                x += tabWidth + Scale(8);
            }
            s.stripLine = stripTop + row;
            const int bodyTop = s.stripLine + std::max(1, Scale(1)) + Scale(14);

            // Both tabs' rows, in one column of labels, as long as its longest.
            int labels = Offered(kSwimsuits) ? int(TextSize(s.fonts.body, Text(kDiscLabel), 0).cx) : 0;
            for (int r = 0; r < kRows; r++)
                labels = std::max(labels, Offered(r) ? int(TextSize(s.fonts.body, kRowText[r].label, 0).cx) : 0);
            std::vector<std::pair<int, RECT>> places; // the shown tab's, placed once the part of it shown is known
            s.tracks.clear();
            s.rowSpans.assign(kRows, {});
            int tallest = 0;
            for (int tab = 0; tab < kTabs; tab++)
            {
                const int height = tab == s.tab ? LayoutTab(tab, labels, &places, &s.tracks, &s.rowSpans) : LayoutTab(tab, labels, nullptr, nullptr, nullptr);
                if (tab == s.tab)
                    s.contentHeight = height;
                tallest = std::max(tallest, height);
            }

            // The window around the heading, the strip, the body and the band, kept on its monitor (the one it's going
            // to), no taller than its work area: the body shows what fits of the taller tab, at least a few rows, and
            // the shown tab's scroll bar then.
            const int bandPadding = Scale(14), bandHeight = 2 * bandPadding + row;
            const auto frameOf = [&](int clientWidth, int clientHeight) {
                RECT frame{ 0, 0, clientWidth, clientHeight };
                AdjustWindowRectExForDpi(&frame, kStyle, FALSE, kExStyle, s.dpi);
                return SIZE{ frame.right - frame.left, frame.bottom - frame.top };
            };
            RECT current{};
            GetWindowRect(s.window, &current);
            const RECT work = WorkArea(suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(s.window, MONITOR_DEFAULTTONEAREST));
            const int over = frameOf(width, bodyTop + tallest + bandHeight).cy - int(work.bottom - work.top);
            s.viewHeight = over > 0 ? std::max(std::min(tallest, Scale(200)), tallest - over) : tallest;
            const int clientWidth = width + (s.viewHeight < tallest ? GetSystemMetricsForDpi(SM_CXVSCROLL, s.dpi) : 0);
            s.scroll = std::clamp(s.scroll, 0, std::max(0, s.contentHeight - s.viewHeight));

            SetWindowPos(s.body, nullptr, 0, bodyTop, clientWidth, s.viewHeight, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS; // the bar hidden where the page holds the range
            info.nMax = s.contentHeight - 1;
            info.nPage = UINT(s.viewHeight);
            info.nPos = s.scroll;
            SetScrollInfo(s.body, SB_VERT, &info, TRUE);
            for (const auto& [id, rect] : places)
                fix(id, rect.left, rect.top - s.scroll, rect.right - rect.left, rect.bottom - rect.top);
            for (int tab = 0; tab < kTabs; tab++)
            {
                for (const int id : ControlsOf(tab))
                {
                    const HWND control = Control(id);
                    if (control && ((GetWindowLongW(control, GWL_STYLE) & WS_VISIBLE) != 0) != (tab == s.tab))
                        ShowWindow(control, tab == s.tab ? SW_SHOWNA : SW_HIDE);
                }
            }

            s.bandTop = bodyTop + s.viewHeight;
            x = clientWidth - margin;
            for (const int id : { kCancel, kSave })
            {
                const int buttonWidth = ButtonWidth(id);
                x -= buttonWidth;
                fix(id, x, s.bandTop + bandPadding, buttonWidth, row);
                x -= Scale(8);
            }
            // The check's line in the band's room left of them, its text's middle level with theirs.
            if (Control(kCheckLine))
            {
                const int line = TextSize(s.fonts.body, L"", 0).cy;
                fix(kCheckLine, margin, s.bandTop + bandPadding + (row - line) / 2, std::max(0, x - Scale(8) - margin), line);
            }

            const SIZE frame = frameOf(clientWidth, s.bandTop + bandHeight);
            const int left = suggested ? int(suggested->left) : int(current.left);
            const int top = std::max(int(work.top), std::min(suggested ? int(suggested->top) : int(current.top), int(work.bottom) - int(frame.cy)));
            SetWindowPos(s.window, nullptr, left, top, frame.cx, frame.cy, SWP_NOZORDER | SWP_NOACTIVATE);
            RedrawWindow(s.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }

        // Shows a tab: its button chosen, its rows from their top. The keyboard's focus, if it was on the strip or on the
        // tab hidden, goes to its button.
        void ShowTab(int tab)
        {
            State& s = *g_state;
            const HWND focus = GetFocus();
            const bool follow = focus && (IsChild(s.body, focus) || (GetParent(focus) == s.window && TabAt(GetDlgCtrlID(focus)) >= 0));
            if (follow)
                SetFocus(Control(kFirstTab + tab)); // first, so that no control hidden has it
            for (int t = 0; t < kTabs; t++)
                SendMessageW(Control(kFirstTab + t), BM_SETCHECK, t == tab ? BST_CHECKED : BST_UNCHECKED, 0);
            if (tab == s.tab)
                return;
            StopChoosing();
            s.tab = tab;
            s.scroll = 0;
            Layout();
        }

        void Paint(HDC dc)
        {
            const State& s = *g_state;
            const theme::Palette& c = theme::Colors();
            RECT client{};
            GetClientRect(s.window, &client);
            const int width = client.right - client.left, height = client.bottom - client.top;
            if (width <= 0 || height <= 0)
                return;

            // Double-buffer so the brushed header bar, divider, and bottom band never flicker on tab switches.
            const HDC memory = CreateCompatibleDC(dc);
            const HBITMAP bitmap = memory ? CreateCompatibleBitmap(dc, width, height) : nullptr;
            const HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : nullptr;
            const HDC target = bitmap ? memory : dc;

            RECT header = client, tabArea = client, strip = client, bodyArea = client, band = client;
            header.bottom = s.headerBottom;
            strip.top = s.stripLine;
            strip.bottom = s.stripLine + std::max(1, Scale(1));
            tabArea.top = s.headerBottom;
            tabArea.bottom = strip.bottom; // fill behind the fading divider so no transparent seam shows through
            bodyArea.top = strip.bottom;
            bodyArea.bottom = s.bandTop;
            band.top = s.bandTop;
            theme::DrawHeaderBar(target, header, L"Options", L"" GAME_PREFIX, s.dpi, theme::HeaderIcon::kGear);
            theme::Fill(target, tabArea, c.background);
            theme::DrawDivider(target, strip);
            theme::Fill(target, bodyArea, c.card);
            theme::DrawBrushedBand(target, band, s.dpi);

            if (bitmap)
            {
                BitBlt(dc, 0, 0, width, height, memory, 0, 0, SRCCOPY);
                SelectObject(memory, old);
                DeleteObject(bitmap);
            }
            if (memory)
                DeleteDC(memory);
        }

        // The body: its background and the shown tab's switches' tracks, where its content is scrolled to.
        void PaintBody(HDC dc)
        {
            const State& s = *g_state;
            RECT client{};
            GetClientRect(s.body, &client);
            theme::Fill(dc, client, theme::Colors().card);
            for (RECT track : s.tracks)
            {
                OffsetRect(&track, 0, -s.scroll);
                if (track.bottom > client.top && track.top < client.bottom)
                    theme::DrawTrack(dc, track, s.dpi);
            }
        }

        // Asks for the Dead or Alive Xtreme 2 disc image the swimsuits are made from: the one chosen, or empty. The dialog
        // opens in the folder of `last` (Change...'s: the one whose check it stopped), else of the one being checked, else
        // of the one chosen before.
        std::wstring AskForSwimsuitDisc(std::wstring last = {})
        {
            State& s = *g_state;
            if (last.empty())
                last = s.checkingDisc.empty() ? s.options.swimsuitDisc : s.checkingDisc;
            return dialog::AskForDiscImage(s.window, L"Select your Dead or Alive Xtreme 2 (USA) disc image", last.empty() ? s.folder.root : ParentOf(last));
        }

        bool Checking()
        {
            return g_state->checker.joinable();
        }

        // Held while OnChecked's message box or Change...'s dialog is open (State::settling).
        struct Settle
        {
            Settle() { g_state->settling++; }
            ~Settle() { g_state->settling--; }
            Settle(const Settle&) = delete;
            Settle& operator=(const Settle&) = delete;
        };

        // Whether DOAX2's costumes are being settled: from the switch turned on, or Change..., until the disc image is
        // chosen, checked and the check's result applied (or none is: a dialog cancelled, Off). That's the first disc
        // image's dialog and its check (askingDisc), a check (Checking), and Change...'s dialog or a check's message box
        // (settling), whatever started it. Save does nothing meanwhile.
        bool Settling()
        {
            const State& s = *g_state;
            return s.askingDisc || Checking() || s.settling > 0;
        }

        // The band's line and Save as the check leaves them: the line says what's checked and how far it's got, and Save
        // waits for it, so that it never writes DOAX2's costumes on with a disc image that hasn't passed (the keyboard's
        // focus, if it was on Save, to Cancel).
        void ShowChecking()
        {
            State& s = *g_state;
            const HWND line = Control(kCheckLine);
            if (!line)
                return;
            const bool checking = Checking();
            SetWindowTextW(line, checking ? s.checkLine.c_str() : L"");
            ShowWindow(line, checking ? SW_SHOWNA : SW_HIDE);
            if (checking && GetFocus() == Control(kSave))
                SetFocus(Control(kCancel));
            EnableWindow(Control(kSave), !checking);
        }

        // Stops the check under way, if one is, and waits for its thread: at most a piece's read (8 MB, a few hundredths of
        // a second). It keeps nothing, and its messages still to come are dropped. What the window shows is the caller's.
        void StopChecking()
        {
            State& s = *g_state;
            if (!s.checker.joinable())
                return;
            s.stop = true;
            s.checker.join();
            s.generation++;
            s.checkingDisc.clear();
        }

        // Checks `chosen` as DOAX2's disc image, then the launcher's disc image's costume archives (CheckSwimsuitDiscs), on a
        // thread of its own, in place of a check under way. `turningOn`: the costumes were turned on for it, and go off
        // again unless it passes (OnChecked).
        void StartChecking(const std::wstring& chosen, bool turningOn)
        {
            State& s = *g_state;
            StopChecking();
            s.stop = false;
            s.checkingDisc = FullPath(chosen);
            s.turningOn = turningOn;
            s.checkLine = L"Checking the DOAX2 disc image...";
            const WPARAM generation = ++s.generation;
            {
                std::lock_guard lock(s.checkLock);
                s.checkReport.clear();
                s.reportPosted = false;
            }
            // Its inputs as they are now; it writes what's under checkLock alone, and posts to the window.
            s.checker = std::thread([&s, window = s.window, folder = s.folder, doax2 = s.checkingDisc, doa4 = s.doa4, generation] {
                int shown = -1;
                std::wstring shownWhat, problem;
                const Checked result = CheckSwimsuitDiscs(folder, doax2, doa4,
                    [&](const std::wstring& what, uint64_t done, uint64_t total) {
                        const int percent = total ? int(done * 100 / total) : 100;
                        if (percent != shown || what != shownWhat)
                        {
                            shown = percent;
                            shownWhat = what;
                            std::lock_guard lock(s.checkLock);
                            s.checkReport = L"Checking " + what + L"... " + std::to_wstring(percent) + L"%";
                            if (!s.reportPosted)
                            {
                                s.reportPosted = true;
                                PostMessageW(window, kCheckReport, generation, 0);
                            }
                        }
                        return !s.stop;
                    },
                    problem);
                {
                    std::lock_guard lock(s.checkLock);
                    s.checkResult = result;
                    s.checkProblem = problem;
                }
                PostMessageW(window, kCheckDone, generation, 0);
            });
            ShowChecking();
            Layout(); // the disc's row shows the image being checked
        }

        // The check done (kCheckDone): the image is the costumes' if it passed (DOA4's costume archives too). A wrong one is
        // refused with what's wrong, as before: the costumes off if they were turned on for it, or if it was theirs; a
        // DOAX2 image that passed beside DOA4's archives that didn't is theirs, off (DOA4's disc image is the one to
        // dump again). The switch then shows the choice, and the keyboard's focus, if it was on the switch, goes to the part
        // chosen, as when the disc image was asked for (kAskDisc), whose guard is let go now.
        void OnChecked()
        {
            State& s = *g_state;
            // Save waits past the message box until the result's applied (Checking is false once the thread's joined).
            const Settle settle;
            s.checker.join();
            Checked result = Checked::kStopped;
            std::wstring problem;
            {
                std::lock_guard lock(s.checkLock);
                result = s.checkResult;
                problem = s.checkProblem;
            }
            const std::wstring checked = s.checkingDisc;
            s.checkingDisc.clear();
            ShowChecking();
            if (!problem.empty())
                MessageBoxW(s.window, problem.c_str(), kTitle, MB_ICONWARNING | MB_OK);
            switch (result)
            {
            case Checked::kPassed:
                s.options.swimsuitDisc = checked;
                break;
            case Checked::kDoa4Failed:
                s.options.swimsuitDisc = checked;
                s.options.swimsuits = false;
                break;
            case Checked::kDoax2Failed:
                if (s.turningOn || s.options.swimsuitDisc.empty() ||
                    CompareStringOrdinal(checked.c_str(), -1, s.options.swimsuitDisc.c_str(), -1, TRUE) == CSTR_EQUAL)
                    s.options.swimsuits = false;
                break;
            case Checked::kStopped: // (StopChecking's: its done message is dropped)
                break;
            }
            s.turningOn = false;
            ShowChoices();
            Layout();
            const HWND focus = GetFocus(), chosen = Control(RowId(kSwimsuits, kPart + PartOf(s.options, kSwimsuits)));
            int row = 0, part = 0;
            if (IsWindowVisible(chosen) &&
                (!focus || focus == s.window || (IsChild(s.body, focus) && PartAt(GetDlgCtrlID(focus), row, part) && row == kSwimsuits)))
                SetFocus(chosen);
            s.askingDisc = false;
        }

        // Writes the options; the window closes unless that fails. Nothing while DOAX2's costumes are being settled
        // (Settling: from the switch turned on or Change... until the disc image is chosen, checked and the check's result
        // applied), so that it never writes them on with a disc image that hasn't passed. Save is disabled while a check
        // runs, and a dialog or the check's message box disables the window under it, but a posted command could still
        // come (the user's "Yes, add it", 2026-11-29). The costumes on with no disc image, as settings.ini had them, save.
        void Save()
        {
            State& s = *g_state;
            if (Settling())
                return;
            if (const std::wstring problem = SaveGameOptions(s.folder, s.loaded, s.options); !problem.empty())
            {
                MessageBoxW(s.window, problem.c_str(), kTitle, MB_ICONWARNING | MB_OK);
                return;
            }
            s.done = true;
        }

        LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            State* state = g_state;
            if (!state || !state->window)
                return DefWindowProcW(window, message, wParam, lParam);
            State& s = *state;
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
                Paint(dc);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_PRINTCLIENT:
                Paint(HDC(wParam));
                return 0;
            case WM_CTLCOLORSTATIC:
            {
                const theme::Palette& c = theme::Colors();
                const HDC dc = HDC(wParam);
                const int id = GetDlgCtrlID(HWND(lParam));
                // The headings, the options' labels and the disc image chosen, and the rest (the notes, no disc image)
                // muted; the disc image's row faint, as what's disabled is, while DOAX2's costumes are off (ShowDiscRow).
                if (id == kCheckLine)
                {
                    // In the band.
                    SetTextColor(dc, c.text);
                    SetBkColor(dc, c.band);
                    return LRESULT(theme::Brush(c.band));
                }
                COLORREF text = c.muted;
                if (id == kHeading || id == kSwimsuitsGroup || (id >= kKeyHeadings && id < kKeyHeadings + kKeyHeadingCount))
                    text = c.heading;
                else if (id == kKeyLine && s.choosing != keyboard::kControls)
                    text = c.text;
                else if ((id == kDiscLabel || id == kDiscPath) && !s.options.swimsuits)
                    text = c.faint;
                else if ((id >= kRowIds && (id - kRowIds) % 10 == kLabel) || id == kDiscLabel ||
                    (id == kDiscPath && !(s.options.swimsuitDisc.empty() && s.checkingDisc.empty())))
                    text = c.text;
                SetTextColor(dc, text);
                SetBkColor(dc, c.card);
                return LRESULT(theme::Brush(c.card));
            }
            case DM_GETDEFID:
                return MAKELRESULT(kSave, DC_HASDEFID);
            case kAskDisc:
            {
                // DOAX2's costumes turned on without their disc image: it's asked for, and they're off again without it.
                // The switch then shows the choice, and the keyboard's focus, which the dialog gives back to the part it
                // left, goes to the part chosen. One chosen is checked (StartChecking): they stay on while it is, and the
                // guard is held until the check's done (OnChecked), which turns them off again unless it passes.
                const std::wstring chosen = AskForSwimsuitDisc();
                if (s.done || !IsWindow(window))
                    return 0; // the window ended from outside while the dialog was open
                if (!chosen.empty())
                    StartChecking(chosen, true);
                else
                    s.options.swimsuits = false;
                ShowChoices();
                const HWND focus = GetFocus();
                int row = 0, part = 0;
                if (!focus || focus == window || (IsChild(s.body, focus) && PartAt(GetDlgCtrlID(focus), row, part) && row == kSwimsuits))
                    SetFocus(Control(RowId(kSwimsuits, kPart + PartOf(s.options, kSwimsuits))));
                if (!Checking())
                    s.askingDisc = false;
                return 0;
            }
            case kCheckReport:
            {
                std::wstring text;
                {
                    std::lock_guard lock(s.checkLock);
                    text = s.checkReport;
                    s.reportPosted = false;
                }
                // A stopped check's dropped.
                if (wParam == s.generation && Checking() && !text.empty() && text != s.checkLine)
                {
                    s.checkLine = text;
                    SetWindowTextW(Control(kCheckLine), text.c_str());
                }
                return 0;
            }
            case kCheckDone:
                if (wParam == s.generation && Checking())
                    OnChecked();
                return 0;
            case WM_COMMAND:
            {
                const int id = LOWORD(wParam);
                int row = 0, part = 0;
                if (id == kSave)
                    Save();
                else if (id == kCancel)
                {
                    // A check under way stops first (keeping nothing).
                    StopChecking();
                    s.done = true;
                }
                else if (id == kDiscChange)
                {
                    // Another disc image is checked in place of one being checked; if none is chosen, the one that was is
                    // checked again. Save waits while the dialog's open, the check stopped meanwhile. The dialog opens in
                    // that disc image's folder (StopChecking forgets it: review r8b, N2).
                    const Settle settle;
                    const std::wstring was = s.checkingDisc;
                    StopChecking();
                    const std::wstring chosen = AskForSwimsuitDisc(was);
                    if (s.done || !IsWindow(window))
                        return 0;
                    if (!chosen.empty() || !was.empty())
                        StartChecking(chosen.empty() ? was : chosen, s.turningOn);
                    else
                    {
                        ShowChecking();
                        Layout();
                    }
                }
                else if (TabAt(id) >= 0 && HIWORD(wParam) == BN_CLICKED)
                    ShowTab(TabAt(id));
                else if (id == kKeyReset && HIWORD(wParam) == BN_CLICKED)
                {
                    s.options.keys = keyboard::Defaults();
                    s.choosing = keyboard::kControls;
                    s.keyLine = L"Restored default keyboard bindings.";
                    ShowKeys();
                }
                else if (id >= kKeyRows && id < int(kKeyRows) + int(keyboard::kControls) && HIWORD(wParam) == BN_CLICKED)
                {
                    // A click (on its + to add a key) or Space.
                    const bool adding = s.plusClicked;
                    s.plusClicked = false;
                    StartChoosing(keyboard::Control(id - kKeyRows), adding);
                }
                else if (PartAt(id, row, part) && HIWORD(wParam) == BN_CLICKED)
                {
                    // While DOAX2's disc image is asked for, the switch's clicks are the keyboard's focus coming back to it
                    // (a radio button that takes the focus unchecked says it's clicked): none changes anything. Once it's
                    // chosen and checked, Off is the player's again.
                    if (row == kSwimsuits && s.askingDisc && !Checking())
                        return 0;
                    const bool wasOn = s.options.swimsuits;
                    Choose(s.options, row, part);
                    if (const HWND note = Control(RowId(row, kNote)))
                        SetWindowTextW(note, Note(row, part).c_str());
                    if (row == kSwimsuits && !s.options.swimsuits && Checking())
                    {
                        // Off while the disc images are checked: the check stops, keeping nothing, and the disc image is as
                        // it was before.
                        StopChecking();
                        s.turningOn = s.askingDisc = false;
                        ShowChecking();
                        Layout();
                    }
                    if (row == kSwimsuits)
                        ShowDiscRow();
                    // The swimsuits need their disc image: turned on without one, it's asked for once the click or key is
                    // done, its On checked first, so that the focus coming back to it from the dialog clicks nothing (asked
                    // from here, the dialog would open again as it closed, On still unchecked under the arrow keys). Turned
                    // on with one, it's checked again (from what's remembered, at once, if it's as it was).
                    if (row == kSwimsuits && s.options.swimsuits && !wasOn)
                    {
                        if (s.options.swimsuitDisc.empty())
                        {
                            s.askingDisc = true;
                            ShowChoices();
                            PostMessageW(s.window, kAskDisc, 0, 0);
                        }
                        else
                            StartChecking(s.options.swimsuitDisc, true);
                    }
                }
                else
                    break;
                return 0;
            }
            case WM_NOTIFY:
            {
                const NMHDR* header = reinterpret_cast<const NMHDR*>(lParam);
                if (header->code != NM_CUSTOMDRAW)
                    break;
                const theme::Palette& c = theme::Colors();
                const NMCUSTOMDRAW& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
                int row = 0, part = 0;
                if (header->idFrom == kSave)
                    return theme::DrawButton(draw, theme::Kind::kPrimary, c.band, s.dpi);
                if (header->idFrom == kCancel)
                    return theme::DrawButton(draw, theme::Kind::kButton, c.band, s.dpi);
                if (header->idFrom == kDiscChange)
                    return theme::DrawButton(draw, theme::Kind::kButton, c.card, s.dpi);
                if (TabAt(int(header->idFrom)) >= 0)
                    return theme::DrawButton(draw, theme::Kind::kTab, c.background, s.dpi);
                if (PartAt(int(header->idFrom), row, part))
                    return theme::DrawButton(draw, theme::Kind::kSegment, c.track, s.dpi);
                if (header->idFrom == kKeyReset)
                    return theme::DrawButton(draw, theme::Kind::kButton, c.card, s.dpi);
                if (header->idFrom >= kKeyRows && header->idFrom < UINT_PTR(int(kKeyRows) + int(keyboard::kControls)))
                    return DrawKeyRow(draw, keyboard::Control(header->idFrom - kKeyRows));
                break;
            }
            case WM_ACTIVATE:
                if (LOWORD(wParam) == WA_INACTIVE)
                    StopChoosing(); // another window: the key wouldn't come here
                break;
            case WM_MOUSEWHEEL:
                // Over the heading, the strip or the band, or with the focus on a button there: the body's.
                return SendMessageW(s.body, message, wParam, lParam);
            case WM_DPICHANGED:
            {
                // At the new scale, as far down the rows, on the monitor it's going to.
                const UINT old = s.dpi;
                s.dpi = HIWORD(wParam);
                s.scroll = MulDiv(s.scroll, int(s.dpi), int(old));
                CreateFonts();
                Layout(reinterpret_cast<const RECT*>(lParam));
                return 0;
            }
            case WM_DISPLAYCHANGE:
                Layout(); // the work area may have changed
                break;
            case WM_SETTINGCHANGE:
            case WM_SYSCOLORCHANGE:
            case WM_THEMECHANGED:
                if (message == WM_SETTINGCHANGE && wParam == SPI_SETNONCLIENTMETRICS)
                {
                    CreateFonts();
                    Layout();
                }
                else if (message == WM_SETTINGCHANGE && wParam == SPI_SETWORKAREA)
                    Layout();
                // Light or dark as Windows' setting for apps is, or a high contrast theme turned on or off.
                theme::Refresh();
                if (!(theme::Colors() == s.colors))
                {
                    s.colors = theme::Colors();
                    theme::StyleFrame(window);
                    theme::StyleScrollBars(s.body);
                    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
                }
                break;
            case WM_CLOSE:
                StopChecking();
                s.done = true;
                return 0;
            case WM_DESTROY:
                // Destroyed with the launcher's window (closed from outside while this one was open): the check stops.
                StopChecking();
                break;
            default:
                break;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }

        // The body's: it paints and scrolls, and what its controls tell their parent goes to the window's.
        LRESULT CALLBACK BodyProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            State* state = g_state;
            if (!state || window != state->body)
                return DefWindowProcW(window, message, wParam, lParam);
            State& s = *state;
            switch (message)
            {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                const HDC dc = BeginPaint(window, &paint);
                PaintBody(dc);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_PRINTCLIENT:
                PaintBody(HDC(wParam));
                return 0;
            case WM_VSCROLL:
            {
                const int line = TextSize(s.fonts.body, L"", 0).cy;
                switch (LOWORD(wParam))
                {
                case SB_LINEUP:
                    ScrollTo(s.scroll - line);
                    break;
                case SB_LINEDOWN:
                    ScrollTo(s.scroll + line);
                    break;
                case SB_PAGEUP:
                    ScrollTo(s.scroll - std::max(line, s.viewHeight - line));
                    break;
                case SB_PAGEDOWN:
                    ScrollTo(s.scroll + std::max(line, s.viewHeight - line));
                    break;
                case SB_TOP:
                    ScrollTo(0);
                    break;
                case SB_BOTTOM:
                    ScrollTo(s.contentHeight);
                    break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION:
                {
                    SCROLLINFO info{};
                    info.cbSize = sizeof(info);
                    info.fMask = SIF_TRACKPOS;
                    GetScrollInfo(window, SB_VERT, &info);
                    ScrollTo(info.nTrackPos);
                    break;
                }
                default:
                    break;
                }
                return 0;
            }
            case WM_MOUSEWHEEL:
            {
                // As many lines a notch as Windows' setting says, or a page.
                UINT lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                const int step = lines == WHEEL_PAGESCROLL ? s.viewHeight : int(lines) * TextSize(s.fonts.body, L"", 0).cy;
                ScrollTo(s.scroll - MulDiv(GET_WHEEL_DELTA_WPARAM(wParam), step, WHEEL_DELTA));
                return 0;
            }
            case WM_COMMAND:
            case WM_NOTIFY:
            case WM_CTLCOLORSTATIC:
            case DM_GETDEFID:
                return SendMessageW(s.window, message, wParam, lParam);
            default:
                break;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
    }

    void ShowOptions(HWND owner, const Folder& folder, const Disc& disc)
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        static const bool registered = [instance] {
            WNDCLASSEXW type{};
            type.cbSize = sizeof(type);
            type.lpfnWndProc = WindowProc;
            type.hInstance = instance;
            type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            dialog::LoadIcons(instance, type.hIcon, type.hIconSm);
            type.lpszClassName = kClassName;
            WNDCLASSEXW body{};
            body.cbSize = sizeof(body);
            body.lpfnWndProc = BodyProc;
            body.hInstance = instance;
            body.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            body.lpszClassName = kBodyClassName;
            WNDCLASSEXW drawing{};
            drawing.cbSize = sizeof(drawing);
            drawing.lpfnWndProc = PadProc;
            drawing.hInstance = instance;
            drawing.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            drawing.lpszClassName = kPadClassName;
            return RegisterClassExW(&type) != 0 && RegisterClassExW(&body) != 0 && RegisterClassExW(&drawing) != 0;
        }();
        if (!registered)
            return;
        State state;
        state.folder = folder;
        // The launcher's window's disc image, as the game is served it (its executable and achievements aren't needed).
        state.doa4.path = disc.path;
        state.doa4.narrow = disc.narrow;
        state.doa4.files = disc.files;
        state.options = state.loaded = LoadGameOptions(folder);
        state.colors = theme::Colors();
        state.dpi = GetDpiForWindow(owner);
        g_state = &state;

        // Made on the launcher's window's monitor, so that it's laid out at that monitor's scale and for its work area.
        RECT ownerFrame{};
        GetWindowRect(owner, &ownerFrame);
        state.window = CreateWindowExW(kExStyle, kClassName, kTitle, kStyle, ownerFrame.left, ownerFrame.top, 400, 300, owner, nullptr, instance, nullptr);
        if (!state.window)
        {
            g_state = nullptr;
            return;
        }
        state.dpi = GetDpiForWindow(state.window);
        theme::StyleFrame(state.window);
        CreateControls(instance);
        CreateFonts();
        ShowChoices();
        Layout();

        // Centered on the launcher's window, and kept on its monitor.
        RECT frame{};
        GetWindowRect(state.window, &frame);
        const RECT work = WorkArea(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST));
        const int width = frame.right - frame.left, height = frame.bottom - frame.top;
        const int x = std::clamp(int(ownerFrame.left + ownerFrame.right - width) / 2, int(work.left), std::max(int(work.left), int(work.right) - width));
        const int y = std::clamp(int(ownerFrame.top + ownerFrame.bottom - height) / 2, int(work.top), std::max(int(work.top), int(work.bottom) - height));
        SetWindowPos(state.window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

        // As a dialog: the launcher's window waits, disabled, until this one closes. The keyboard starts on the first
        // tab's first switch's choice.
        HWND first = nullptr;
        for (const int row : kTabRows[state.tab])
        {
            if (Offered(row))
            {
                first = Control(RowId(row, kPart + PartOf(state.options, row)));
                break;
            }
        }
        HWND focused = nullptr;
        dialog::RunModal(owner, state.window, first, state.done, state.focus,
            [&](const MSG& message) {
                // The Keyboard tab's keys first: while a key's chosen, Ctrl is a key like any other.
                if (state.tab == kKeyboardTab && (message.hwnd == state.window || IsChild(state.window, message.hwnd)) && TakeKeyMessage(message))
                    return true;
                // Ctrl+Tab and Ctrl+PageDown show the next tab, Ctrl+Shift+Tab and Ctrl+PageUp the one before, from
                // anywhere in the window (the dialog keys would take Ctrl+Tab as Tab).
                if (message.message == WM_KEYDOWN && (message.wParam == VK_TAB || message.wParam == VK_NEXT || message.wParam == VK_PRIOR) &&
                    GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0 && (message.hwnd == state.window || IsChild(state.window, message.hwnd)))
                {
                    const bool back = message.wParam == VK_PRIOR || (message.wParam == VK_TAB && GetKeyState(VK_SHIFT) < 0);
                    ShowTab((state.tab + (back ? kTabs - 1 : 1)) % kTabs);
                    return true;
                }
                return false;
            },
            [&] {
                // The keyboard's focus moved to a switch out of view (Tab, a click on one partly shown): scrolled to it,
                // after a click once the button's let go, so that the switch is still under the mouse and takes the click.
                if (const HWND focus = GetFocus(); focus != focused && !GetCapture())
                {
                    focused = focus;
                    ScrollIntoView(focus);
                    if (state.tab == kKeyboardTab)
                        KeyFocusChanged(focus);
                }
            });
        // However the window ended (Save, Cancel, closing it, or with the launcher's window), no check goes on past it.
        StopChecking();
        dialog::DeleteFonts(state.fonts);
        g_state = nullptr;
    }
}
