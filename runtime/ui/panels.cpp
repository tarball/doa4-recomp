#include "ui/panels.h"

#include <atomic>
#include <map>
#include <mutex>

namespace ui::panels
{
    namespace
    {
        struct Panel
        {
            std::shared_ptr<const notices::Card> card;
            float opacity = 0;
            uint32_t frames = 0; // left before it goes, unless it's renewed
        };
        std::mutex g_lock;
        // Made as a panel is first shown: nothing is allocated before (a map allocates as it's made).
        std::map<uint32_t, Panel>* g_panels = nullptr;
        std::atomic<uint32_t> g_pixelHeight{ 0 };
    }

    void Show(uint32_t id, std::shared_ptr<const notices::Card> card, float opacity, uint32_t frames)
    {
        std::lock_guard lock(g_lock);
        if (!g_panels)
            g_panels = new std::map<uint32_t, Panel>;
        Panel& panel = (*g_panels)[id];
        panel.card = std::move(card);
        panel.opacity = opacity;
        panel.frames = frames;
    }

    void Hide(uint32_t id)
    {
        std::lock_guard lock(g_lock);
        if (g_panels)
            g_panels->erase(id);
    }

    uint32_t PixelHeight()
    {
        return g_pixelHeight.load(std::memory_order_relaxed);
    }

    void Next(uint32_t pixelHeight, std::vector<notices::Frame>& out)
    {
        out.clear();
        std::lock_guard lock(g_lock);
        if (!g_panels || g_panels->empty())
            return;
        g_pixelHeight.store(pixelHeight, std::memory_order_relaxed);
        for (auto it = g_panels->begin(); it != g_panels->end();)
        {
            if (!it->second.frames)
            {
                it = g_panels->erase(it);
                continue;
            }
            it->second.frames--;
            if (it->second.card && it->second.opacity > 0)
                out.push_back({ it->second.card, it->second.opacity });
            ++it;
        }
    }
}
