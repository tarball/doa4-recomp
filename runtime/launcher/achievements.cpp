// The achievements (launcher.h) and their window (window.h): the title's achievements from its SPA data, with those the
// game recorded as earned and when, in a list view grouped into those unlocked, those locked and those only Xbox Live
// earns, the earned ones' pictures in color and the others' grayed; secret ones not yet earned are hidden unless its
// check box, Show hidden achievements, shows them (remembered in launcher.ini). Windows' own controls in the launcher's
// look (theme.h; the list view's rows, group headers and column headers drawn here), laid out at the monitor's scale, as
// the launcher's window is; it waits for this one to close, as for a dialog.
#include "launcher/dialog.h"
#include "launcher/launcher.h"
#include "launcher/theme.h"
#include "launcher/window.h"

#include "util/image.h"
#include "xam/achievement_file.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <map>
#include <vector>

#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <uxtheme.h>

namespace launcher
{
    namespace
    {
        // The console's language, as the game runs (XGetLanguage, kernel/misc.cpp): English.
        constexpr uint32_t kLanguage = 1;

        // Whether GAME_ONLINE_ACHIEVEMENTS names `id`: IDs, and ranges first-last, with commas between.
        bool Online(uint32_t id)
        {
            const char* p = GAME_ONLINE_ACHIEVEMENTS;
            while (*p)
            {
                char* end = nullptr;
                const unsigned long first = strtoul(p, &end, 10);
                if (end == p)
                    break;
                unsigned long last = first;
                p = end;
                if (*p == '-')
                {
                    last = strtoul(p + 1, &end, 10);
                    p = end;
                }
                if (id >= first && id <= last)
                    return true;
                while (*p == ',' || *p == ' ')
                    p++;
            }
            return false;
        }

        // A time as the achievements file has it ("2026-11-10T14:03:12Z", UTC) in this PC's time zone and format, or as
        // it is if it isn't one.
        std::wstring LocalTime(const std::string& utc)
        {
            unsigned year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
            if (sscanf(utc.c_str(), "%4u-%2u-%2uT%2u:%2u:%2uZ", &year, &month, &day, &hour, &minute, &second) != 6)
                return FromUtf8(utc);
            SYSTEMTIME time{};
            time.wYear = WORD(year);
            time.wMonth = WORD(month);
            time.wDay = WORD(day);
            time.wHour = WORD(hour);
            time.wMinute = WORD(minute);
            time.wSecond = WORD(second);
            SYSTEMTIME local{};
            wchar_t date[80], clock[80];
            if (!SystemTimeToTzSpecificLocalTime(nullptr, &time, &local) ||
                !GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, date, 80, nullptr) ||
                !GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, clock, 80))
                return FromUtf8(utc);
            return std::wstring(date) + L" " + clock;
        }
    }

    AchievementList ListAchievements(const Folder& folder, const spa::Data& spa, bool showHidden)
    {
        AchievementList list;
        const std::filesystem::path file = achievements::FileIn(std::filesystem::path(folder.data));
        list.file = file.wstring();
        const std::map<uint32_t, std::string> earned = achievements::Read(file);
        for (const spa::Achievement& entry : spa.Achievements())
        {
            Achievement achievement;
            achievement.id = entry.id;
            achievement.gamerscore = entry.gamerscore;
            achievement.imageId = entry.imageId;
            achievement.secret = !entry.Shown();
            achievement.online = Online(entry.id);
            if (const auto found = earned.find(entry.id); found != earned.end())
            {
                achievement.earned = true;
                achievement.when = found->second;
                achievement.shown = LocalTime(achievement.when);
            }
            achievement.hidden = achievement.secret && !achievement.earned && !showHidden;
            if (achievement.hidden)
            {
                achievement.name = L"Secret achievement";
                achievement.description = L"Unlock this achievement to reveal its details.";
            }
            else
            {
                // Until it's earned, how to earn it (the SPA data's text for before, as the console showed), if it has
                // that; then what earned it.
                achievement.name = FromUtf8(spa.String(entry.nameId, kLanguage));
                if (!achievement.earned)
                    achievement.description = FromUtf8(spa.String(entry.unachievedId, kLanguage));
                if (achievement.description.empty())
                    achievement.description = FromUtf8(spa.String(entry.descriptionId, kLanguage));
            }
            list.totalGamerscore += achievement.gamerscore;
            if (achievement.earned)
            {
                list.earned++;
                list.gamerscore += achievement.gamerscore;
            }
            list.achievements.push_back(std::move(achievement));
        }
        return list;
    }

    std::wstring Number(uint32_t value)
    {
        wchar_t separator[8] = L",";
        if (!GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, separator, 8))
            wcscpy(separator, L",");
        const std::wstring digits = std::to_wstring(value);
        std::wstring text;
        for (size_t i = 0; i < digits.size(); i++)
        {
            if (i && (digits.size() - i) % 3 == 0)
                text += separator;
            text += digits[i];
        }
        return text;
    }

    namespace
    {
        constexpr wchar_t kClassName[] = L"" GAME_PREFIX "Achievements";
        constexpr wchar_t kTitle[] = L"" GAME_TITLE " Achievements";
        // Sizable, but without a minimize box: the launcher's window waits, disabled, while this one's open, and a
        // minimized one would leave nothing on the screen to go back to (Options has none either).
        constexpr DWORD kStyle = (WS_OVERLAPPEDWINDOW & ~WS_MINIMIZEBOX) | WS_CLIPCHILDREN, kExStyle = WS_EX_CONTROLPARENT;

        enum Id : int
        {
            kHeading = 100,
            kBody,
            kList,
            kOpenFolder,
            kShowHidden,
            kClose = IDCANCEL,
        };

        enum Column : int
        {
            kName,
            kDescription,
            kGamerscore,
            kUnlocked,
            kColumns,
        };

        enum Group : int
        {
            kUnlockedGroup = 1,
            kLockedGroup,
            kOnlineGroup,
        };

        struct State
        {
            HWND window = nullptr;
            UINT dpi = 96;
            dialog::Fonts fonts; // semibold: the list's group headers
            theme::Palette colors{};       // those the window is drawn in
            HIMAGELIST pictures = nullptr; // the achievements' pictures, in the list's order
            int headerBottom = 0;          // where the top brushed header bar ends
            RECT card{};                   // inner card container over the watermark
            int bandTop = 0;               // where the button band begins
            bool ready = false;            // the controls are there
            bool columnsSized = false;     // the columns have their widths at this scale (the player may change them)
            bool done = false;
            HWND focus = nullptr;          // the control the keyboard's focus was on last (dialog::NoteFocus)

            const spa::Data* spa = nullptr;
            const Folder* folder = nullptr;
            bool showHidden = false;
            AchievementList list;
            int sortColumn = kUnlocked;
            bool ascending = false; // the newest first
            // Where the list's rows leave room that DrawRow and DrawList fill (the list view would draw lines between
            // the columns there), found as each paint starts (Measure): the pixels between one row and the next, each
            // group's last row's bottom and the group's bottom, and the bottom of them all.
            int rowGap = 0;
            int groupLast[4] = {}, groupEnd[4] = {};
            int end = INT_MIN;
        };

        State* g_state = nullptr;

        int GroupOf(const Achievement& achievement)
        {
            return achievement.earned ? kUnlockedGroup : achievement.online ? kOnlineGroup : kLockedGroup;
        }

        HWND Control(int id)
        {
            return GetDlgItem(g_state->window, id);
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

        // The width of `text` on one line.
        int TextWidth(const std::wstring& text)
        {
            const HDC dc = GetDC(g_state->window);
            const HGDIOBJ old = SelectObject(dc, g_state->fonts.body);
            RECT rect{ 0, 0, 0, 0 };
            DrawTextW(dc, text.c_str(), -1, &rect, DT_CALCRECT | DT_SINGLELINE);
            SelectObject(dc, old);
            ReleaseDC(g_state->window, dc);
            return int(rect.right - rect.left);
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

        // A 32-bit top-down DIB section, its pixels zero (transparent), or nullptr.
        HBITMAP Bitmap(int width, int height, uint8_t*& pixels)
        {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height; // top down
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            const HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            pixels = static_cast<uint8_t*>(bits);
            return bitmap;
        }

        // An achievement's picture, `size` pixels square, in premultiplied BGRA: the SPA data's, grayed and half
        // transparent until it's earned, or a question mark for a secret one until then (or a picture that can't be
        // decoded).
        std::vector<uint8_t> Picture(const Achievement& achievement, int size)
        {
            const theme::Palette& c = theme::Colors();
            const size_t bytes = size_t(size) * size_t(size) * 4;
            const bool hidden = achievement.hidden;
            const std::vector<uint8_t> png = hidden ? std::vector<uint8_t>() : g_state->spa->Image(achievement.imageId);
            uint32_t width = uint32_t(size), height = uint32_t(size);
            std::vector<uint8_t> pixels;
            if (!png.empty() && util::DecodeImage(png.data(), png.size(), width, height, true, pixels) && pixels.size() == bytes)
            {
                if (!achievement.earned)
                {
                    for (size_t i = 0; i < bytes; i += 4)
                    {
                        // Gray (its colors premultiplied), then 55% opaque, over whatever's behind it.
                        const uint32_t gray = (pixels[i] * 114u + pixels[i + 1] * 587u + pixels[i + 2] * 299u) / 1000u;
                        pixels[i] = pixels[i + 1] = pixels[i + 2] = uint8_t(gray * 140u / 255u);
                        pixels[i + 3] = uint8_t(pixels[i + 3] * 140u / 255u);
                    }
                }
                return pixels;
            }
            pixels.assign(bytes, 0);
            uint8_t* bits = nullptr;
            const HBITMAP bitmap = Bitmap(size, size, bits);
            if (!bitmap)
                return pixels;
            const HDC dc = CreateCompatibleDC(nullptr);
            const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
            RECT rect{ 0, 0, size, size };
            theme::Fill(dc, rect, c.track);
            LOGFONTW font{};
            font.lfHeight = -size * 3 / 5;
            font.lfWeight = FW_SEMIBOLD;
            font.lfQuality = ANTIALIASED_QUALITY;
            wcscpy(font.lfFaceName, L"Segoe UI");
            const HFONT mark = CreateFontIndirectW(&font);
            const HGDIOBJ oldFont = SelectObject(dc, mark);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, c.muted);
            DrawTextW(dc, L"?", 1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, oldFont);
            DeleteObject(mark);
            SelectObject(dc, oldBitmap);
            DeleteDC(dc);
            GdiFlush();
            memcpy(pixels.data(), bits, bytes);
            DeleteObject(bitmap);
            for (size_t i = 3; i < bytes; i += 4)
                pixels[i] = 0xFF; // opaque: GDI leaves alpha 0
            return pixels;
        }

        // The pictures at the window's scale, which set the list's rows' height: each with room above and below it,
        // between the rows, and after it, before the name.
        void MakePictures()
        {
            State& s = *g_state;
            const int size = Scale(40), above = Scale(3), after = Scale(8);
            const int width = size + after, height = size + 2 * above;
            const HIMAGELIST pictures = ImageList_Create(width, height, ILC_COLOR32, int(s.list.achievements.size()), 0);
            for (const Achievement& achievement : s.list.achievements)
            {
                const std::vector<uint8_t> picture = Picture(achievement, size);
                uint8_t* pixels = nullptr;
                const HBITMAP bitmap = Bitmap(width, height, pixels);
                if (bitmap && picture.size() == size_t(size) * size_t(size) * 4)
                {
                    for (int row = 0; row < size; row++)
                        memcpy(pixels + (size_t(row + above) * width) * 4, picture.data() + size_t(row) * size * 4, size_t(size) * 4);
                }
                ImageList_Add(pictures, bitmap, nullptr);
                if (bitmap)
                    DeleteObject(bitmap);
            }
            SendMessageW(Control(kList), LVM_SETIMAGELIST, LVSIL_SMALL, LPARAM(pictures));
            if (s.pictures)
                ImageList_Destroy(s.pictures);
            s.pictures = pictures;
        }

        int Sign(int value)
        {
            return value < 0 ? -1 : value > 0 ? 1 : 0;
        }

        int CALLBACK Compare(LPARAM first, LPARAM second, LPARAM)
        {
            const State& s = *g_state;
            const Achievement& a = s.list.achievements[size_t(first)];
            const Achievement& b = s.list.achievements[size_t(second)];
            const auto text = [](const std::wstring& x, const std::wstring& y) {
                return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, x.c_str(), int(x.size()), y.c_str(),
                           int(y.size()), nullptr, nullptr, 0) - CSTR_EQUAL;
            };
            int order = 0;
            switch (s.sortColumn)
            {
            case kName:
                order = text(a.name, b.name);
                break;
            case kDescription:
                order = text(a.description, b.description);
                break;
            case kGamerscore:
                order = a.gamerscore < b.gamerscore ? -1 : a.gamerscore > b.gamerscore ? 1 : 0;
                break;
            default:
                order = Sign(a.when.compare(b.when));
                break;
            }
            if (!s.ascending)
                order = -order;
            // Ties in the title's order.
            return order ? order : a.id < b.id ? -1 : a.id > b.id ? 1 : 0;
        }

        // Sorts the list by the column chosen, its header's arrow showing which way.
        void Sort()
        {
            const State& s = *g_state;
            const HWND list = Control(kList);
            SendMessageW(list, LVM_SORTITEMS, 0, LPARAM(Compare));
            const HWND header = HWND(SendMessageW(list, LVM_GETHEADER, 0, 0));
            for (int column = 0; column < kColumns; column++)
            {
                HDITEMW item{};
                item.mask = HDI_FORMAT;
                SendMessageW(header, HDM_GETITEMW, WPARAM(column), LPARAM(&item));
                item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                if (column == s.sortColumn)
                    item.fmt |= s.ascending ? HDF_SORTUP : HDF_SORTDOWN;
                SendMessageW(header, HDM_SETITEMW, WPARAM(column), LPARAM(&item));
            }
        }

        // The list's column headers in the colors (the list view's header's NM_CUSTOMDRAW, which goes to the list view:
        // ListProc): each column's name, the sorted one's arrow, and lines between them and below.
        LRESULT DrawHeader(const NMCUSTOMDRAW& draw)
        {
            const theme::Palette& c = theme::Colors();
            const HWND header = draw.hdr.hwndFrom;
            const HDC dc = draw.hdc;
            const int line = std::max(1, Scale(1));
            switch (draw.dwDrawStage)
            {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
            case CDDS_ITEMPREPAINT:
            {
                const int index = int(draw.dwItemSpec);
                wchar_t text[64] = L"";
                HDITEMW item{};
                item.mask = HDI_TEXT | HDI_FORMAT;
                item.pszText = text;
                item.cchTextMax = 64;
                SendMessageW(header, HDM_GETITEMW, WPARAM(index), LPARAM(&item));
                const RECT rect = draw.rc;
                theme::Fill(dc, rect, (draw.uItemState & CDIS_SELECTED) ? c.buttonPressed : (draw.uItemState & CDIS_HOT) ? c.button : c.card);
                const HGDIOBJ old = SelectObject(dc, HFONT(SendMessageW(header, WM_GETFONT, 0, 0)));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, c.muted);
                RECT measured{};
                DrawTextW(dc, text, -1, &measured, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                // Its name at its side (the gamerscore's on the right), and the sorted one's arrow beside it.
                const bool right = (item.fmt & HDF_JUSTIFYMASK) == HDF_RIGHT, sorted = (item.fmt & (HDF_SORTUP | HDF_SORTDOWN)) != 0;
                const int padding = Scale(10), arrow = Scale(8), gap = Scale(6);
                RECT inside{ rect.left + padding, rect.top, rect.right - padding, rect.bottom };
                if (sorted && right)
                    inside.left += arrow + gap;
                else if (sorted)
                    inside.right -= arrow + gap;
                DrawTextW(dc, text, -1, &inside, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | (right ? DT_RIGHT : DT_LEFT));
                if (sorted)
                {
                    const int width = std::min(int(measured.right), std::max(0, int(inside.right - inside.left)));
                    const int x = right ? inside.right - width - gap - arrow : inside.left + width + gap;
                    const int height = Scale(4), top = (rect.top + rect.bottom - height) / 2;
                    theme::Arrow(dc, RECT{ x, top, x + arrow, top + height }, (item.fmt & HDF_SORTUP) != 0, c.muted);
                }
                SelectObject(dc, old);
                if (index + 1 < int(SendMessageW(header, HDM_GETITEMCOUNT, 0, 0)))
                    theme::Fill(dc, RECT{ rect.right - line, rect.top + Scale(6), rect.right, rect.bottom - Scale(6) }, c.line);
                return CDRF_SKIPDEFAULT;
            }
            case CDDS_POSTPAINT:
            {
                RECT client{}, last{};
                GetClientRect(header, &client);
                const int count = int(SendMessageW(header, HDM_GETITEMCOUNT, 0, 0));
                if (count > 0)
                    SendMessageW(header, HDM_GETITEMRECT, SendMessageW(header, HDM_ORDERTOINDEX, WPARAM(count - 1), 0), LPARAM(&last));
                theme::Fill(dc, RECT{ last.right, client.top, client.right, client.bottom }, c.card);
                theme::Fill(dc, RECT{ client.left, client.bottom - line, client.right, client.bottom }, c.line);
                return CDRF_DODEFAULT;
            }
            default:
                return CDRF_DODEFAULT;
            }
        }

        LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
        {
            if (message == WM_NOTIFY)
            {
                const NMHDR* header = reinterpret_cast<const NMHDR*>(lParam);
                if (header->code == NM_CUSTOMDRAW && header->hwndFrom == HWND(SendMessageW(list, LVM_GETHEADER, 0, 0)) && g_state)
                    return DrawHeader(*reinterpret_cast<const NMCUSTOMDRAW*>(lParam));
            }
            else if (message == WM_NCDESTROY)
                RemoveWindowSubclass(list, ListProc, 1);
            return DefSubclassProc(list, message, wParam, lParam);
        }

        // A group's header: its name and count, and a line to the list's side.
        void DrawGroup(const NMLVCUSTOMDRAW& draw)
        {
            const State& s = *g_state;
            const theme::Palette& c = theme::Colors();
            const HWND list = draw.nmcd.hdr.hwndFrom;
            const HDC dc = draw.nmcd.hdc;
            const int id = int(draw.nmcd.dwItemSpec);
            RECT rect{};
            if (!ListView_GetGroupRect(list, id, LVGGR_HEADER, &rect))
                rect = draw.rcText;
            theme::Fill(dc, rect, c.card);
            // And the room above it, where the list view would draw lines between the columns.
            if (RECT whole{}; ListView_GetGroupRect(list, id, LVGGR_GROUP, &whole) && whole.top < rect.top)
                theme::Fill(dc, RECT{ whole.left, whole.top, whole.right, rect.top }, c.card);
            wchar_t text[96] = L"";
            LVGROUP group{};
            group.cbSize = sizeof(group);
            group.mask = LVGF_HEADER;
            group.pszHeader = text;
            group.cchHeader = 96;
            SendMessageW(list, LVM_GETGROUPINFO, WPARAM(id), LPARAM(&group));
            const HGDIOBJ old = SelectObject(dc, s.fonts.semibold);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, c.text);
            RECT inside = rect;
            inside.left += Scale(6);
            DrawTextW(dc, text, -1, &inside, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            RECT measured{};
            DrawTextW(dc, text, -1, &measured, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, old);
            const int x = inside.left + measured.right + Scale(10), middle = (rect.top + rect.bottom) / 2;
            if (x < rect.right - Scale(6))
                theme::Fill(dc, RECT{ x, middle, rect.right - Scale(6), middle + std::max(1, Scale(1)) }, c.line);
        }

        // A row, whole: the chosen one's and the one under the mouse's background, the picture, and each column's text
        // in its cell, the name brighter than the rest, a description that doesn't fit on a line on two. (The list
        // view's own drawing puts lines between the columns.)
        void DrawRow(const NMLVCUSTOMDRAW& draw)
        {
            const State& s = *g_state;
            const theme::Palette& c = theme::Colors();
            const HWND list = draw.nmcd.hdr.hwndFrom;
            const HDC dc = draw.nmcd.hdc;
            const int index = int(draw.nmcd.dwItemSpec);
            const size_t which = size_t(draw.nmcd.lItemlParam);
            RECT row{};
            if (which >= s.list.achievements.size() || !ListView_GetItemRect(list, index, &row, LVIR_BOUNDS))
                return;
            const Achievement& achievement = s.list.achievements[which];
            const bool selected = ListView_GetItemState(list, index, LVIS_SELECTED) != 0;
            const bool hot = (draw.nmcd.uItemState & CDIS_HOT) != 0;
            theme::Fill(dc, row, c.card);
            RECT below{ row.left, row.bottom, row.right, row.bottom + s.rowGap };
            if (const int group = GroupOf(achievement); row.bottom == s.groupLast[group])
                below.bottom = std::max(below.bottom, LONG(s.groupEnd[group]));
            if (below.bottom > below.top)
                theme::Fill(dc, below, c.card);
            if (selected || hot)
                theme::Rounded(dc, row, Scale(4), selected ? c.selection : c.hover);
            RECT icon{};
            if (s.pictures && ListView_GetItemRect(list, index, &icon, LVIR_ICON))
            {
                int width = 0, height = 0;
                ImageList_GetIconSize(s.pictures, &width, &height);
                ImageList_Draw(s.pictures, int(which), dc, icon.left, (icon.top + icon.bottom - height) / 2, ILD_NORMAL);
            }
            const HGDIOBJ old = SelectObject(dc, HFONT(SendMessageW(list, WM_GETFONT, 0, 0)));
            SetBkMode(dc, TRANSPARENT);
            const int padding = Scale(6);
            for (int column = 0; column < kColumns; column++)
            {
                RECT cell{};
                if (!ListView_GetSubItemRect(list, index, column, LVIR_LABEL, &cell))
                    continue;
                std::wstring shown;
                switch (column)
                {
                case kName:
                    shown = achievement.name;
                    break;
                case kDescription:
                    shown = achievement.description;
                    break;
                case kGamerscore:
                    shown = Number(achievement.gamerscore);
                    break;
                default:
                    shown = achievement.shown;
                    break;
                }
                SetTextColor(dc, selected ? c.selectionText : column == kName ? c.text : c.muted);
                cell.left += padding;
                cell.right -= padding;
                // Wrapped, its lines in the cell's middle.
                RECT measured{ 0, 0, std::max(0, int(cell.right - cell.left)), 0 };
                const UINT format = DT_NOPREFIX | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | (column == kGamerscore ? DT_RIGHT : DT_LEFT);
                DrawTextW(dc, shown.c_str(), -1, &measured, format | DT_CALCRECT);
                const int height = std::min(int(measured.bottom), int(cell.bottom - cell.top));
                cell.top += (cell.bottom - cell.top - height) / 2;
                cell.bottom = cell.top + height;
                DrawTextW(dc, shown.c_str(), -1, &cell, format);
            }
            SelectObject(dc, old);
        }

        // The room the list's rows leave (State::rowGap, groupLast, groupEnd, end), as it is now.
        void Measure(HWND list)
        {
            State& s = *g_state;
            s.rowGap = 0;
            int pitch = 0, height = 0;
            std::fill(std::begin(s.groupLast), std::end(s.groupLast), INT_MIN);
            std::fill(std::begin(s.groupEnd), std::end(s.groupEnd), INT_MIN);
            s.end = INT_MIN;
            const int count = int(SendMessageW(list, LVM_GETITEMCOUNT, 0, 0));
            std::vector<RECT> rows(size_t(std::max(count, 0)));
            for (int i = 0; i < count; i++)
            {
                LVITEMW item{};
                item.mask = LVIF_PARAM;
                item.iItem = i;
                if (!ListView_GetItemRect(list, i, &rows[size_t(i)], LVIR_BOUNDS) || !SendMessageW(list, LVM_GETITEMW, 0, LPARAM(&item)) ||
                    size_t(item.lParam) >= s.list.achievements.size())
                    continue;
                const int group = GroupOf(s.list.achievements[size_t(item.lParam)]);
                s.groupLast[group] = std::max(s.groupLast[group], int(rows[size_t(i)].bottom));
                s.end = std::max(s.end, int(rows[size_t(i)].bottom));
                height = rows[size_t(i)].bottom - rows[size_t(i)].top;
            }
            // The rows' pitch: the smallest step between two rows' tops.
            for (int i = 1; i < count; i++)
            {
                const int step = std::abs(int(rows[size_t(i)].top - rows[size_t(i - 1)].top));
                if (step > 0 && (!pitch || step < pitch))
                    pitch = step;
            }
            if (pitch > height && pitch - height <= Scale(4))
                s.rowGap = pitch - height;
            for (const int group : { kUnlockedGroup, kLockedGroup, kOnlineGroup })
            {
                RECT rect{};
                if (ListView_GetGroupRect(list, group, LVGGR_GROUP, &rect))
                {
                    s.groupEnd[group] = rect.bottom;
                    s.end = std::max(s.end, int(rect.bottom));
                }
            }
        }

        // The list's rows and group headers in the colors.
        LRESULT DrawList(NMLVCUSTOMDRAW& draw)
        {
            switch (draw.nmcd.dwDrawStage)
            {
            case CDDS_PREPAINT:
                if (draw.dwItemType == LVCDI_GROUP)
                {
                    DrawGroup(draw);
                    return CDRF_SKIPDEFAULT;
                }
                Measure(draw.nmcd.hdr.hwndFrom);
                return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
            case CDDS_ITEMPREPAINT:
                DrawRow(draw);
                return CDRF_SKIPDEFAULT;
            case CDDS_POSTPAINT:
                // The room below the last group, once the list view has drawn it.
                if (const int end = g_state->end; end != INT_MIN)
                {
                    RECT client{};
                    GetClientRect(draw.nmcd.hdr.hwndFrom, &client);
                    if (end < client.bottom)
                        theme::Fill(draw.nmcd.hdc, RECT{ client.left, std::max(LONG(end), client.top), client.right, client.bottom }, theme::Colors().card);
                }
                return CDRF_DODEFAULT;
            default:
                return CDRF_DODEFAULT;
            }
        }

        void SetSubitem(int index, int column, const std::wstring& text)
        {
            LVITEMW item{};
            item.iSubItem = column;
            item.pszText = const_cast<wchar_t*>(text.c_str());
            SendMessageW(Control(kList), LVM_SETITEMTEXTW, WPARAM(index), LPARAM(&item));
        }

        // The list's groups and rows.
        void Fill()
        {
            const State& s = *g_state;
            const HWND list = Control(kList);
            SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
            SendMessageW(list, LVM_REMOVEALLGROUPS, 0, 0);
            uint32_t counts[4] = {};
            for (const Achievement& achievement : s.list.achievements)
                counts[GroupOf(achievement)]++;
            const std::pair<int, std::wstring> groups[] = {
                { kUnlockedGroup, L"Unlocked" },
                { kLockedGroup, L"Locked" },
                { kOnlineGroup, L"Requires Xbox Live (unavailable)" },
            };
            for (const auto& [id, name] : groups)
            {
                if (!counts[id])
                    continue;
                std::wstring header = name + L" (" + Number(counts[id]) + L")";
                LVGROUP group{};
                group.cbSize = sizeof(group);
                group.mask = LVGF_HEADER | LVGF_GROUPID;
                group.pszHeader = header.data();
                group.iGroupId = id;
                SendMessageW(list, LVM_INSERTGROUP, WPARAM(-1), LPARAM(&group));
            }
            for (size_t i = 0; i < s.list.achievements.size(); i++)
            {
                const Achievement& achievement = s.list.achievements[i];
                LVITEMW item{};
                item.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_GROUPID;
                item.iItem = int(i);
                item.pszText = const_cast<wchar_t*>(achievement.name.c_str());
                item.iImage = int(i);
                item.lParam = LPARAM(i);
                item.iGroupId = GroupOf(achievement);
                const int index = int(SendMessageW(list, LVM_INSERTITEMW, 0, LPARAM(&item)));
                if (index < 0)
                    continue;
                SetSubitem(index, kDescription, achievement.description);
                SetSubitem(index, kGamerscore, Number(achievement.gamerscore));
                SetSubitem(index, kUnlocked, achievement.shown);
            }
            Sort();
        }

        void CreateControls(HINSTANCE instance)
        {
            State& s = *g_state;
            const auto add = [&](int id, const wchar_t* type, const wchar_t* text, DWORD style, DWORD exStyle = 0) {
                return CreateWindowExW(exStyle, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, s.window, HMENU(INT_PTR(id)), instance, nullptr);
            };
            add(kHeading, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX);
            add(kBody, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX);
            const HWND list = add(kList, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS | WS_TABSTOP | WS_GROUP);
            add(kOpenFolder, WC_BUTTONW, L"&Open folder", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP);
            add(kShowHidden, WC_BUTTONW, L"Show &hidden achievements", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP);
            add(kClose, WC_BUTTONW, L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP);
            SendMessageW(Control(kShowHidden), BM_SETCHECK, s.showHidden ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_LABELTIP);
            SendMessageW(list, LVM_ENABLEGROUPVIEW, TRUE, 0);
            theme::StyleList(list);
            SetWindowSubclass(list, ListProc, 1, 0); // its header's drawing
            const std::pair<const wchar_t*, int> columns[kColumns] = {
                { L"Achievement", LVCFMT_LEFT },
                { L"Description", LVCFMT_LEFT },
                { L"Gamerscore", LVCFMT_RIGHT },
                { L"Unlocked", LVCFMT_LEFT },
            };
            for (int i = 0; i < kColumns; i++)
            {
                LVCOLUMNW column{};
                column.mask = LVCF_TEXT | LVCF_FMT | LVCF_WIDTH | LVCF_SUBITEM;
                column.fmt = columns[i].second;
                column.cx = 100;
                column.pszText = const_cast<wchar_t*>(columns[i].first);
                column.iSubItem = i;
                SendMessageW(list, LVM_INSERTCOLUMNW, WPARAM(i), LPARAM(&column));
            }
            // What's been earned, out of everything; the gamerscore likewise.
            const AchievementList& a = s.list;
            SetWindowTextW(Control(kHeading), (Number(a.earned) + L" of " + Number(uint32_t(a.achievements.size())) + L" unlocked").c_str());
#if GAME_NETPLAY
            const std::wstring note = L" Achievements are disabled during netplay.";
#else
            const std::wstring note;
#endif
            SetWindowTextW(Control(kBody), (Number(a.gamerscore) + L" of " + Number(a.totalGamerscore) + L" Gamerscore." + note).c_str());
            // The folder of the file the game keeps them in, once there is one.
            std::error_code error;
            if (!std::filesystem::is_regular_file(std::filesystem::path(a.file), error))
                ShowWindow(Control(kOpenFolder), SW_HIDE);
        }

        // Places the controls at the window's scale: the summary, the list filling the window, and the band of buttons.
        void Layout()
        {
            State& s = *g_state;
            if (!s.ready)
                return;
            RECT client{};
            GetClientRect(s.window, &client);
            const int outer = Scale(16), cardPad = Scale(14), margin = outer + cardPad;
            const int inner = std::max(0, int(client.right) - 2 * margin);
            const auto place = [](int id, int x, int y, int cx, int cy) {
                SetWindowPos(Control(id), nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
            };
            s.headerBottom = theme::HeaderBarHeight(s.dpi);
            const int cardTop = s.headerBottom + Scale(14);
            int y = cardTop + cardPad;
            const int headingHeight = TextHeight(s.fonts.heading, Text(kHeading), inner);
            place(kHeading, margin, y, inner, headingHeight);
            y += headingHeight + Scale(4);
            const int bodyHeight = TextHeight(s.fonts.body, Text(kBody), inner);
            place(kBody, margin, y, inner, bodyHeight);
            y += bodyHeight + Scale(12);
            const int button = theme::ControlHeight(s.dpi), padding = Scale(14);
            s.bandTop = std::max(y + cardPad + Scale(14), int(client.bottom) - 2 * padding - button);
            const int cardBottom = std::max(y + cardPad, s.bandTop - Scale(14));
            s.card = { outer, cardTop, std::max(outer, int(client.right) - outer), cardBottom };
            const HWND list = Control(kList);
            place(kList, margin, y, inner, std::max(0, cardBottom - cardPad - y));
            const int closeWidth = ButtonWidth(kClose);
            place(kClose, int(client.right) - outer - closeWidth, s.bandTop + padding, closeWidth, button);
            // Open folder on the left, if there's a file to show, then the check box.
            const bool folderShown = (GetWindowLongW(Control(kOpenFolder), GWL_STYLE) & WS_VISIBLE) != 0;
            const int folderWidth = ButtonWidth(kOpenFolder);
            place(kOpenFolder, outer, s.bandTop + padding, folderWidth, button);
            const int checkX = outer + (folderShown ? folderWidth + Scale(16) : 0);
            place(kShowHidden, checkX, s.bandTop + padding, std::min(theme::CheckWidth(TextWidth(Text(kShowHidden)), s.dpi),
                std::max(0, int(client.right) - outer - closeWidth - Scale(16) - checkX)), button);

            // The columns: their widths at this scale at first, then the description's taking what the others leave.
            if (!s.columnsSized)
            {
                SendMessageW(list, LVM_SETCOLUMNWIDTH, kName, Scale(230));
                SendMessageW(list, LVM_SETCOLUMNWIDTH, kGamerscore, Scale(100));
                SendMessageW(list, LVM_SETCOLUMNWIDTH, kUnlocked, Scale(150));
                s.columnsSized = true;
            }
            RECT inside{};
            GetClientRect(list, &inside);
            int others = 0;
            for (const int column : { kName, kGamerscore, kUnlocked })
                others += int(SendMessageW(list, LVM_GETCOLUMNWIDTH, column, 0));
            SendMessageW(list, LVM_SETCOLUMNWIDTH, kDescription, std::max(Scale(120), int(inside.right) - others));
            RedrawWindow(s.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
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

            RECT header = client, content = client, band = client;
            header.bottom = s.headerBottom;
            content.top = s.headerBottom;
            content.bottom = s.bandTop;
            band.top = s.bandTop;
            theme::DrawHeaderBar(target, header, L"Achievements", L"" GAME_PREFIX, s.dpi, theme::HeaderIcon::kTrophy);
            theme::DrawWatermark(target, content, s.dpi);
            theme::DrawCard(target, s.card, s.dpi);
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

        // Lists the achievements again, secret ones not yet earned hidden or shown.
        void ShowHidden(bool show)
        {
            State& s = *g_state;
            s.showHidden = show;
            s.list = ListAchievements(*s.folder, *s.spa, show);
            MakePictures();
            Fill();
        }

        // Shows the achievements file in its folder.
        void OpenFolder()
        {
            if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(g_state->list.file.c_str()))
            {
                SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
                ILFree(item);
            }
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
                SetTextColor(dc, GetDlgCtrlID(HWND(lParam)) == kHeading ? c.heading : c.muted);
                SetBkColor(dc, c.card);
                return LRESULT(theme::Brush(c.card));
            }
            case DM_GETDEFID:
                return MAKELRESULT(kClose, DC_HASDEFID);
            case WM_SIZE:
                Layout();
                return 0;
            case WM_GETMINMAXINFO:
            {
                RECT frame{ 0, 0, Scale(560), Scale(360) };
                AdjustWindowRectExForDpi(&frame, kStyle, FALSE, kExStyle, s.dpi);
                MINMAXINFO* limits = reinterpret_cast<MINMAXINFO*>(lParam);
                limits->ptMinTrackSize = { frame.right - frame.left, frame.bottom - frame.top };
                return 0;
            }
            case WM_COMMAND:
                switch (LOWORD(wParam))
                {
                case kClose:
                    SendMessageW(window, WM_CLOSE, 0, 0);
                    return 0;
                case kOpenFolder:
                    OpenFolder();
                    return 0;
                case kShowHidden:
                    if (HIWORD(wParam) == BN_CLICKED)
                        ShowHidden(SendMessageW(Control(kShowHidden), BM_GETCHECK, 0, 0) == BST_CHECKED);
                    return 0;
                default:
                    break;
                }
                break;
            case WM_NOTIFY:
            {
                const NMHDR* header = reinterpret_cast<const NMHDR*>(lParam);
                if (header->code == NM_CUSTOMDRAW)
                {
                    if (header->idFrom == kList)
                        return DrawList(*reinterpret_cast<NMLVCUSTOMDRAW*>(lParam));
                    if (header->idFrom == kOpenFolder || header->idFrom == kClose)
                        return theme::DrawButton(*reinterpret_cast<const NMCUSTOMDRAW*>(lParam), theme::Kind::kButton, theme::Colors().band, s.dpi);
                    if (header->idFrom == kShowHidden)
                        return theme::DrawButton(*reinterpret_cast<const NMCUSTOMDRAW*>(lParam), theme::Kind::kCheck, theme::Colors().band, s.dpi);
                    break;
                }
                if (header->idFrom != kList)
                    break;
                if (header->code == LVN_COLUMNCLICK)
                {
                    // The same column again turns the order around; another starts in its natural order: names and
                    // descriptions A to Z, the gamerscore highest first, the time unlocked newest first.
                    const int column = reinterpret_cast<const NMLISTVIEW*>(lParam)->iSubItem;
                    if (column == s.sortColumn)
                        s.ascending = !s.ascending;
                    else
                    {
                        s.sortColumn = column;
                        s.ascending = column == kName || column == kDescription;
                    }
                    Sort();
                    return 0;
                }
                if (header->code == LVN_GETINFOTIPW)
                {
                    // The whole of a row, which its columns may cut short.
                    NMLVGETINFOTIPW* tip = reinterpret_cast<NMLVGETINFOTIPW*>(lParam);
                    LVITEMW item{};
                    item.mask = LVIF_PARAM;
                    item.iItem = tip->iItem;
                    if (tip->pszText && tip->cchTextMax > 0 && SendMessageW(header->hwndFrom, LVM_GETITEMW, 0, LPARAM(&item)) &&
                        size_t(item.lParam) < s.list.achievements.size())
                    {
                        const Achievement& achievement = s.list.achievements[size_t(item.lParam)];
                        std::wstring text = achievement.name + L"\n" + achievement.description;
                        if (achievement.earned)
                            text += L"\nUnlocked " + achievement.shown;
                        wcsncpy(tip->pszText, text.c_str(), size_t(tip->cchTextMax) - 1);
                        tip->pszText[tip->cchTextMax - 1] = L'\0';
                    }
                    return 0;
                }
                break;
            }
            case WM_DPICHANGED:
            {
                s.dpi = HIWORD(wParam);
                CreateFonts();
                MakePictures();
                s.columnsSized = false;
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left, suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                Layout();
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
                if (!(theme::Colors() == s.colors))
                {
                    s.colors = theme::Colors();
                    theme::StyleFrame(window);
                    theme::StyleList(Control(kList));
                    MakePictures();
                    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
                }
                break;
            case WM_CLOSE:
                s.done = true;
                return 0;
            default:
                break;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
    }

    void ShowAchievements(HWND owner, const Folder& folder, const spa::Data& spa, bool& showHidden)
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
            return RegisterClassExW(&type) != 0;
        }();
        if (!registered)
            return;
        State state;
        state.spa = &spa;
        state.folder = &folder;
        state.showHidden = showHidden;
        state.list = ListAchievements(folder, spa, showHidden);
        state.colors = theme::Colors();
        state.dpi = GetDpiForWindow(owner);
        g_state = &state;

        // Centered on the launcher's window, at its monitor's scale, and kept on that monitor.
        RECT frame{ 0, 0, Scale(820), Scale(600) };
        AdjustWindowRectExForDpi(&frame, kStyle, FALSE, kExStyle, state.dpi);
        RECT ownerFrame{};
        GetWindowRect(owner, &ownerFrame);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
        const RECT& work = monitor.rcWork;
        const int width = std::min(int(frame.right - frame.left), int(work.right - work.left));
        const int height = std::min(int(frame.bottom - frame.top), int(work.bottom - work.top));
        const int x = std::clamp(int(ownerFrame.left + ownerFrame.right - width) / 2, int(work.left), int(work.right) - width);
        const int y = std::clamp(int(ownerFrame.top + ownerFrame.bottom - height) / 2, int(work.top), int(work.bottom) - height);
        state.window = CreateWindowExW(kExStyle, kClassName, kTitle, kStyle, x, y, width, height, owner, nullptr, instance, nullptr);
        if (!state.window)
        {
            g_state = nullptr;
            return;
        }
        state.dpi = GetDpiForWindow(state.window);
        theme::StyleFrame(state.window);
        CreateControls(instance);
        CreateFonts();
        MakePictures();
        Fill();
        state.ready = true;
        Layout();

        // As a dialog: the launcher's window waits, disabled, until this one closes.
        dialog::RunModal(owner, state.window, Control(kList), state.done, state.focus);
        showHidden = state.showHidden;
        if (state.pictures)
            ImageList_Destroy(state.pictures);
        dialog::DeleteFonts(state.fonts);
        g_state = nullptr;
    }
}
