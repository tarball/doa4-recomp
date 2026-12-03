#include "ui/picker.h"

#include "log.h"
#include "ui/panels.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include <windows.h>

namespace ui::picker
{
    namespace
    {
        // The layout, in a 1280x720 frame's units, from the card's top left.
        constexpr float kPad = 10, kTabsTop = 7, kTabsHeight = 22, kTilesTop = 36, kNameHeight = 19, kBottom = 7, kGap = 12;
        constexpr float kTileAspect = 0.75f; // width over height, as the pictures are
        constexpr float kRadius = 10, kOpacity = 0.97f;
        constexpr float kTabSize = 14, kNameSize = 12.5f, kButtonSize = 11;
        constexpr uint32_t kBackground = 0x00221E1C, kTileBackground = 0x00383430, kPill = 0x00E6E6E6; // BGRX
        constexpr uint32_t kMark = 0x00F7C34F;                                                        // a light blue, BGRX
        // The largest frame height the card is drawn for: above it, the GPU enlarges it.
        constexpr uint32_t kMostHeight = 1440;

        struct State
        {
            View view;
            float opacity = 0;
            bool up = false;
            uint64_t version = 0, drawn = UINT64_MAX;
            uint32_t height = 0, drawnHeight = 0; // the frame height to draw for, and the one the card was drawn for
            std::shared_ptr<const notices::Card> card;
        };
        std::mutex g_lock;
        std::condition_variable g_wake;
        std::map<uint32_t, State>* g_states = nullptr; // made by the first Show (a map allocates as it's made)
        bool g_started = false;

        uint32_t HeightToDraw()
        {
            const uint32_t height = panels::PixelHeight();
            return std::clamp<uint32_t>(height ? height : 720, 360, kMostHeight);
        }

        std::wstring Wide(const std::string& text)
        {
            if (text.empty())
                return {};
            const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
            std::wstring wide(size_t(std::max(length, 0)), L'\0');
            if (length > 0)
                MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(), length);
            return wide;
        }

        HFONT Font(float pixels, int weight)
        {
            return CreateFontW(-int(std::lround(pixels)), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        }

        float TextWidth(HDC dc, HFONT font, const std::wstring& text)
        {
            SelectObject(dc, font);
            SIZE size{};
            GetTextExtentPoint32W(dc, text.c_str(), int(text.size()), &size);
            return float(size.cx);
        }

        // How much of pixel (x, y) a rounded rectangle w x h with corners of radius r covers (as the notices' cards).
        float Coverage(float x, float y, float w, float h, float r)
        {
            const float qx = std::fabs(x + 0.5f - w * 0.5f) - (w * 0.5f - r);
            const float qy = std::fabs(y + 0.5f - h * 0.5f) - (h * 0.5f - r);
            const float distance = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
            return std::clamp(0.5f - distance, 0.0f, 1.0f);
        }

        // An opaque card's pixels (BGRX) as GDI draws into them.
        struct Canvas
        {
            uint32_t* pixels;
            int w, h;

            void Fill(int x0, int y0, int x1, int y1, uint32_t color)
            {
                for (int y = std::max(y0, 0); y < std::min(y1, h); y++)
                    std::fill(pixels + size_t(y) * w + std::max(x0, 0), pixels + size_t(y) * w + std::max(std::min(x1, w), std::max(x0, 0)), color);
            }

            // A color over a pixel, `alpha` of it.
            void Blend(int x, int y, uint32_t color, float alpha)
            {
                if (x < 0 || y < 0 || x >= w || y >= h || alpha <= 0)
                    return;
                uint8_t* p = reinterpret_cast<uint8_t*>(&pixels[size_t(y) * w + x]);
                for (int c = 0; c < 3; c++)
                    p[c] = uint8_t(std::lround(p[c] + (float((color >> (8 * c)) & 0xFF) - p[c]) * std::min(alpha, 1.0f)));
            }

            // A rounded rectangle, antialiased.
            void Round(float x0, float y0, float x1, float y1, float r, uint32_t color)
            {
                for (int y = int(std::floor(y0)); y < int(std::ceil(y1)); y++)
                    for (int x = int(std::floor(x0)); x < int(std::ceil(x1)); x++)
                        Blend(x, y, color, Coverage(float(x) - x0, float(y) - y0, x1 - x0, y1 - y0, r));
            }

            // A picture (premultiplied) over the rectangle, scaled to it: an area average where it's shrunk, bilinear where
            // it's enlarged.
            void Picture(const util::Picture& picture, float x0, float y0, float x1, float y1)
            {
                const int sw = int(picture.width), sh = int(picture.height);
                if (sw <= 0 || sh <= 0 || picture.bgra.size() < size_t(sw) * sh * 4 || x1 <= x0 || y1 <= y0)
                    return;
                const float fx = float(sw) / (x1 - x0), fy = float(sh) / (y1 - y0);
                const auto texel = [&](int x, int y, int c) {
                    return float(picture.bgra[(size_t(std::clamp(y, 0, sh - 1)) * sw + size_t(std::clamp(x, 0, sw - 1))) * 4 + size_t(c)]);
                };
                for (int y = std::max(int(std::floor(y0)), 0); y < std::min(int(std::ceil(y1)), h); y++)
                    for (int x = std::max(int(std::floor(x0)), 0); x < std::min(int(std::ceil(x1)), w); x++)
                    {
                        float sum[4] = {};
                        if (fx > 1 || fy > 1)
                        {
                            // The source pixels under this one, each by how much of it they cover.
                            const float sx0 = (float(x) - x0) * fx, sx1 = sx0 + fx, sy0 = (float(y) - y0) * fy, sy1 = sy0 + fy;
                            float total = 0;
                            for (int sy = int(std::floor(sy0)); sy < int(std::ceil(sy1)); sy++)
                            {
                                const float wy = std::min(sy1, float(sy + 1)) - std::max(sy0, float(sy));
                                for (int sx = int(std::floor(sx0)); sx < int(std::ceil(sx1)); sx++)
                                {
                                    const float weight = wy * (std::min(sx1, float(sx + 1)) - std::max(sx0, float(sx)));
                                    for (int c = 0; c < 4; c++)
                                        sum[c] += texel(sx, sy, c) * weight;
                                    total += weight;
                                }
                            }
                            for (float& s : sum)
                                s /= total > 0 ? total : 1;
                        }
                        else
                        {
                            const float sx = (float(x) + 0.5f - x0) * fx - 0.5f, sy = (float(y) + 0.5f - y0) * fy - 0.5f;
                            const int ix = int(std::floor(sx)), iy = int(std::floor(sy));
                            const float ax = sx - float(ix), ay = sy - float(iy);
                            for (int c = 0; c < 4; c++)
                                sum[c] = (texel(ix, iy, c) * (1 - ax) + texel(ix + 1, iy, c) * ax) * (1 - ay) +
                                    (texel(ix, iy + 1, c) * (1 - ax) + texel(ix + 1, iy + 1, c) * ax) * ay;
                        }
                        // Covering the pixel only as far as the rectangle does at its edges.
                        const float cover = std::clamp(std::min(float(x + 1), x1) - std::max(float(x), x0), 0.0f, 1.0f) *
                            std::clamp(std::min(float(y + 1), y1) - std::max(float(y), y0), 0.0f, 1.0f);
                        uint8_t* p = reinterpret_cast<uint8_t*>(&pixels[size_t(y) * w + x]);
                        for (int c = 0; c < 3; c++)
                        {
                            const float over = sum[c] + p[c] * (1 - sum[3] / 255.0f);
                            p[c] = uint8_t(std::clamp(std::lround(p[c] + (over - p[c]) * cover), 0L, 255L));
                        }
                    }
            }
        };

        // The card of a view, drawn `scale` times its size in a 1280x720 frame.
        std::shared_ptr<const notices::Card> Draw(const View& view, float scale)
        {
            const HDC dc = CreateCompatibleDC(nullptr);
            if (!dc)
                return nullptr;
            auto card = std::make_shared<notices::Card>();
            card->x = view.x;
            card->y = view.y;
            card->w = view.w;
            card->h = view.h;
            card->width = uint32_t(std::lround(view.w * scale));
            card->height = uint32_t(std::lround(view.h * scale));
            const uint32_t w = card->width, h = card->height;
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = LONG(w);
            info.bmiHeader.biHeight = -LONG(h); // top-down
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            const HBITMAP bitmap = w && h ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
            const HFONT tabFont = Font(kTabSize * scale, FW_NORMAL), currentFont = Font(kTabSize * scale, FW_SEMIBOLD),
                        nameFont = Font(kNameSize * scale, FW_NORMAL), highlightFont = Font(kNameSize * scale, FW_SEMIBOLD),
                        buttonFont = Font(kButtonSize * scale, FW_SEMIBOLD),
                        crossFont = Font(std::max(view.h - kTilesTop - kNameHeight - kBottom, 1.0f) * 0.5f * scale, FW_NORMAL); // unavailable tiles'
            if (bitmap && tabFont && currentFont && nameFont && highlightFont && buttonFont)
            {
                const HGDIOBJ previous = SelectObject(dc, bitmap);
                Canvas canvas{ static_cast<uint32_t*>(bits), int(w), int(h) };
                canvas.Fill(0, 0, int(w), int(h), kBackground);
                SetBkMode(dc, TRANSPARENT);
                const auto rect = [scale](float x0, float y0, float x1, float y1) {
                    return RECT{ LONG(std::lround(x0 * scale)), LONG(std::lround(y0 * scale)), LONG(std::lround(x1 * scale)), LONG(std::lround(y1 * scale)) };
                };
                constexpr UINT kLine = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;

                // The tiles: the row from First on, centered.
                const size_t count = view.tiles.size(), columns = Columns(view.w, view.h), first = First(count, view.highlight, columns);
                const float tileH = view.h - kTilesTop - kNameHeight - kBottom, tileW = tileH * kTileAspect;
                const size_t shown = std::min(columns, count);
                const float rowW = float(columns) * tileW + float(columns - 1) * kGap;
                const float left = (view.w - rowW) * 0.5f;
                for (size_t i = 0; i < shown; i++)
                {
                    const Tile& tile = view.tiles[first + i];
                    const bool lit = first + i == view.highlight;
                    const float x0 = left + float(i) * (tileW + kGap), y0 = kTilesTop, x1 = x0 + tileW, y1 = y0 + tileH;
                    if (lit)
                        canvas.Round((x0 - 3) * scale, (y0 - 3) * scale, (x1 + 3) * scale, (y1 + 3) * scale, 4 * scale, 0x00FFFFFF);
                    canvas.Round(x0 * scale, y0 * scale, x1 * scale, y1 * scale, 2 * scale, kTileBackground);
                    if (tile.picture)
                        canvas.Picture(*tile.picture, x0 * scale, y0 * scale, x1 * scale, y1 * scale);
                    else
                    {
                        RECT r = rect(x0, y0, x1, y1);
                        SelectObject(dc, tabFont);
                        SetTextColor(dc, RGB(120, 116, 112));
                        DrawTextW(dc, tile.missing ? L"?" : L"\x2026", -1, &r, kLine | DT_CENTER);
                    }
                    if (tile.unavailable)
                    {
                        // Dimmed (its picture, or the placeholder, drawn first), and a cross over it, in the note's color.
                        GdiFlush();
                        const float sx0 = x0 * scale, sy0 = y0 * scale, sx1 = x1 * scale, sy1 = y1 * scale;
                        for (int y = int(std::floor(sy0)); y < int(std::ceil(sy1)); y++)
                            for (int x = int(std::floor(sx0)); x < int(std::ceil(sx1)); x++)
                                canvas.Blend(x, y, kTileBackground, 0.7f * Coverage(float(x) - sx0, float(y) - sy0, sx1 - sx0, sy1 - sy0, 2 * scale));
                        RECT r = rect(x0, y0, x1, y1);
                        SelectObject(dc, crossFont ? crossFont : highlightFont);
                        SetTextColor(dc, RGB(255, 196, 92));
                        DrawTextW(dc, L"\x00D7", -1, &r, kLine | DT_CENTER);
                    }
                    if (tile.marked)
                    {
                        const float cx = (x1 - 9) * scale, cy = (y0 + 9) * scale, radius = 4.5f * scale;
                        canvas.Round(cx - radius - scale, cy - radius - scale, cx + radius + scale, cy + radius + scale, radius + scale, kBackground);
                        canvas.Round(cx - radius, cy - radius, cx + radius, cy + radius, radius, kMark);
                    }
                    RECT name = rect(x0 - kGap * 0.5f + 1, y1 + 2, x1 + kGap * 0.5f - 1, y1 + kNameHeight);
                    SelectObject(dc, lit ? highlightFont : nameFont);
                    SetTextColor(dc, lit ? RGB(255, 255, 255) : RGB(184, 184, 192));
                    const std::wstring text = Wide(tile.name);
                    DrawTextW(dc, text.c_str(), -1, &name, kLine | DT_CENTER | DT_END_ELLIPSIS);
                }

                // The tabs, as many round the current one as fit between LB and RB, the place at the right.
                // The place, or the note in its stead.
                wchar_t number[32] = L"";
                if (count)
                    swprintf(number, 32, L"%zu / %zu", view.highlight + 1, count);
                const std::wstring placeText = view.note.empty() ? std::wstring(number) : Wide(view.note);
                const float placeW = TextWidth(dc, view.note.empty() ? tabFont : currentFont, placeText) / scale;
                const float lbW = TextWidth(dc, buttonFont, L"LB") / scale + 10, rbW = TextWidth(dc, buttonFont, L"RB") / scale + 10;
                const float moreW = TextWidth(dc, tabFont, L"\x2039") / scale + 6;
                std::vector<std::wstring> names;
                std::vector<float> widths;
                for (size_t t = 0; t < view.tabs.size(); t++)
                {
                    names.push_back(Wide(view.tabs[t].name) + L"  " + std::to_wstring(view.tabs[t].count));
                    widths.push_back(TextWidth(dc, t == view.tab ? currentFont : tabFont, names.back()) / scale + 16);
                }
                const float space = view.w - 2 * kPad - lbW - rbW - placeW - 16;
                size_t from = std::min(view.tab, names.empty() ? 0 : names.size() - 1), to = from; // [from, to]
                float used = names.empty() ? 0 : widths[from];
                for (bool grew = true; grew && !names.empty();)
                {
                    grew = false;
                    const auto fits = [&](float more, size_t a, size_t b) { return used + more + (a > 0 ? moreW : 0) + (b + 1 < names.size() ? moreW : 0) <= space; };
                    if (to + 1 < names.size() && fits(widths[to + 1] + 4, from, to + 1))
                    {
                        used += widths[++to] + 4;
                        grew = true;
                    }
                    if (from > 0 && fits(widths[from - 1] + 4, from - 1, to))
                    {
                        used += widths[--from] + 4;
                        grew = true;
                    }
                }
                float x = kPad;
                const auto button = [&](const wchar_t* label, float width) {
                    canvas.Round((x + 1) * scale, (kTabsTop + 3) * scale, (x + width - 3) * scale, (kTabsTop + kTabsHeight - 3) * scale, 3 * scale, 0x00504A44);
                    RECT r = rect(x + 1, kTabsTop + 3, x + width - 3, kTabsTop + kTabsHeight - 3);
                    SelectObject(dc, buttonFont);
                    SetTextColor(dc, RGB(220, 220, 224));
                    DrawTextW(dc, label, -1, &r, kLine | DT_CENTER);
                    x += width + 4;
                };
                // A tab or more out of sight that way.
                const auto more = [&](bool hidden, const wchar_t* arrow) {
                    if (!hidden)
                        return;
                    RECT r = rect(x, kTabsTop, x + moreW, kTabsTop + kTabsHeight);
                    SelectObject(dc, tabFont);
                    SetTextColor(dc, RGB(150, 150, 158));
                    DrawTextW(dc, arrow, -1, &r, kLine | DT_CENTER);
                    x += moreW;
                };
                button(L"LB", lbW);
                more(!names.empty() && from > 0, L"\x2039");
                for (size_t t = from; !names.empty() && t <= to; t++)
                {
                    const bool current = t == view.tab;
                    if (current)
                        canvas.Round(x * scale, kTabsTop * scale, (x + widths[t]) * scale, (kTabsTop + kTabsHeight) * scale, 4 * scale, kPill);
                    RECT r = rect(x, kTabsTop, x + widths[t], kTabsTop + kTabsHeight);
                    SelectObject(dc, current ? currentFont : tabFont);
                    SetTextColor(dc, current ? RGB(24, 24, 28) : RGB(200, 200, 206));
                    DrawTextW(dc, names[t].c_str(), -1, &r, kLine | DT_CENTER);
                    x += widths[t] + 4;
                }
                more(!names.empty() && to + 1 < names.size(), L"\x203A");
                button(L"RB", rbW);
                RECT place = rect(view.w - kPad - placeW - 4, kTabsTop, view.w - kPad, kTabsTop + kTabsHeight);
                SelectObject(dc, view.note.empty() ? tabFont : currentFont);
                SetTextColor(dc, view.note.empty() ? RGB(200, 200, 206) : RGB(255, 196, 92));
                DrawTextW(dc, placeText.c_str(), -1, &place, kLine | DT_RIGHT);
                GdiFlush();

                // The card's rounded shape, and premultiplied alpha.
                card->bgra.resize(size_t(w) * h * 4);
                const float radius = kRadius * scale;
                for (uint32_t y = 0; y < h; y++)
                    for (uint32_t px = 0; px < w; px++)
                    {
                        const float alpha = Coverage(float(px), float(y), float(w), float(h), radius) * kOpacity;
                        const uint8_t* source = reinterpret_cast<const uint8_t*>(&canvas.pixels[size_t(y) * w + px]);
                        uint8_t* target = &card->bgra[(size_t(y) * w + px) * 4];
                        for (int c = 0; c < 3; c++)
                            target[c] = uint8_t(std::lround(source[c] * alpha));
                        target[3] = uint8_t(std::lround(255.0f * alpha));
                    }
                SelectObject(dc, previous);
            }
            for (const HGDIOBJ object : { HGDIOBJ(bitmap), HGDIOBJ(tabFont), HGDIOBJ(currentFont), HGDIOBJ(nameFont), HGDIOBJ(highlightFont), HGDIOBJ(buttonFont),
                     HGDIOBJ(crossFont) })
                if (object)
                    DeleteObject(object);
            DeleteDC(dc);
            if (card->bgra.empty())
            {
                LOG_WARN("Picker: can't draw a %ux%u card", w, h);
                return nullptr;
            }
            return card;
        }

        // The thread: draws each picker up whose view (or frame height) changed since it was last drawn, the latest only.
        void Drawing()
        {
            std::unique_lock lock(g_lock);
            for (;;)
            {
                auto it = g_states->begin();
                for (; it != g_states->end(); ++it)
                    if (it->second.up && (it->second.version != it->second.drawn || it->second.height != it->second.drawnHeight))
                        break;
                if (it == g_states->end())
                {
                    g_wake.wait(lock);
                    continue;
                }
                const uint32_t id = it->first;
                const View view = it->second.view;
                const uint64_t version = it->second.version;
                const uint32_t height = it->second.height;
                lock.unlock();
                std::shared_ptr<const notices::Card> card = Draw(view, float(height) / 720.0f);
                lock.lock();
                State& s = (*g_states)[id];
                if (!s.up)
                    continue;
                s.card = std::move(card);
                s.drawn = version;
                s.drawnHeight = height;
                panels::Show(id, s.card, s.opacity);
            }
        }
    }

    size_t Columns(float w, float h)
    {
        const float tileW = std::max(h - kTilesTop - kNameHeight - kBottom, 1.0f) * kTileAspect;
        return size_t(std::max(1.0f, std::floor((w - 2 * kPad + kGap) / (tileW + kGap))));
    }

    size_t First(size_t count, size_t highlight, size_t columns)
    {
        if (count <= columns)
            return 0;
        return std::min(highlight > columns / 2 ? highlight - columns / 2 : 0, count - columns);
    }

    void Show(uint32_t id, const View& view, float opacity)
    {
        std::lock_guard lock(g_lock);
        if (!g_states)
            g_states = new std::map<uint32_t, State>;
        State& s = (*g_states)[id];
        const uint32_t height = HeightToDraw();
        if (!s.up || !(s.view == view) || s.height != height)
        {
            if (!s.up || !(s.view == view))
                s.version++;
            s.view = view;
            s.height = height;
            s.up = true;
            if (!g_started)
            {
                g_started = true;
                std::thread(Drawing).detach();
            }
            g_wake.notify_one();
        }
        s.opacity = opacity;
        // Renewed with the card drawn last (the new one follows when it's drawn).
        panels::Show(id, s.card, opacity);
    }

    void Hide(uint32_t id)
    {
        std::lock_guard lock(g_lock);
        if (g_states)
            if (const auto it = g_states->find(id); it != g_states->end())
            {
                it->second.up = false;
                it->second.card.reset();
            }
        panels::Hide(id);
    }
}
