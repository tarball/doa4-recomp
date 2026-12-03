// Quit to Desktop on the title screen (DOA4-specific addresses; ANALYSIS.md, Phase 3, Quit to Desktop). At the title
// (PRESS START), the bottom right of the screen shows "(◀) Quit to Desktop" where the menus' help bar shows its buttons,
// in the bar's own look, and Back on any controller (Backspace on the keyboard by default, xam/input.cpp) ends the game
// as closing its window does. Always on, but in a netplay session, where nothing of it acts.
//
// The title is the mode task's phase 1 (menus.cpp). Its state at 0x8303B560: +0 nonzero while it runs; +1 2 once it has
// left for the menus; +4 the kind of screen it shows (its copy at 0x830366A6): 2 the title with PRESS START, 3 and 4
// the attract sequence's flyover and demo fights, in the sequence 2, 3, 2, 4, ... (0x82C7EDB4); +6 the countdown after
// a press, 31 down to 0 (sub_823864B0 stores 31), at whose end the title leaves; +7 what the press does (0 on to the
// menus, 1 back to the title). Kind 2 is the title at boot, between the attract's items and after B from mode select.
//
// The indicator. The title's text is UI object 2 (0x8303B5C0, +16 its fade, 0 to 1), which only kind 2's start
// (sub_823868C8) starts, with a 30-frame fade in, and which kind 2's update and end (sub_823869D8 as the attract comes,
// sub_82386AE8 after a press's countdown) end with a 30-frame fade out. After its frame, sub_823A7FB8 (the copyright
// band and the blinking PRESS START), the hook queues the help bar's draw (sub_823B3598, the callback the bar's own
// object, UI 20, queues each frame: sub_823BB3F8(callback, argument, layer 0)) with a stand-in for the bar's object, 20
// bytes of guest memory: +0 4, so that the draw takes its fade from +16, the indicator's opacity (UI 2's fade, but down
// to 0 over the 10 frames after a press, as the countdown goes from 30 to 20 (its first, 31, clamped), since Back no
// longer works then, and 0 while the text fades out once the title has left). The 2D flush runs it at the end of the
// frame's UI, as it does the bar's own; given the stand-in (help_bar.cpp), it draws "@D   Quit to Desktop" in place of
// the bar's buttons line, with no left text and the bar's squeeze at 1, then puts those back, and the 2D fade it set.
//
// The icon. Font 0 has the face and shoulder buttons and a stick (sprite set 0's glyphs 190-199: rects at 0x82C6DC28,
// 12 bytes a glyph, in its textures 12 and 13), but no Back or Start: the game names them in words ("Press START").
// Glyph 199 (escape @D) shows the stick's cell as glyph 198 (@C) does, and nothing of the game's uses it. Texture 13
// (256x128, 8888, tiled, one level) is empty (alpha 0) right of the stick, (206,51)-(256,102). So Back's icon is made
// there, in the texture's guest memory, from the stick's own picture with a dark triangle pointing left over it, Back's
// on the 360 controller, and glyph 199's rect points at it for the indicator's draw only. The texture is found through
// set 0's table, [0x82C6DBA8] (8 bytes a slot, +0 the texture's header, its fetch constant from +16), and checked each
// time (glyph 199's texture that slot, its fetch constant, the stick's cell opaque, the area empty or holding the
// icon); the icon is made again whenever it isn't there (the texture loaded again), and where anything isn't as
// expected the line names the button in words, "BACK", as the game's own prompts do.
//
// Back. The title's input, sub_82404B08, runs each frame of the title (phase 1). It returns at once below 59.9 Hz (never
// here, kernel/video_mode.h), during the countdown, and while a player's pad takes part (0x830B8C94: a pad a player, 255
// none; 0x830B8C84: a byte a pad). Otherwise, at kind 2, the first of pads 0-3 whose pressed word (0x831011E0 + 44 x pad
// + 8) has Start (0x100) or A (0x10) starts the countdown on to the menus. After it, at kind 2 and under the same gates
// (so that Start or A in the same frame wins), Back (0x200) on any of the pads quits: the log says so, the title takes
// no more input, and once no save or read of the player's profile is under way or queued, at most 10 s later, the window
// closes as its player would close it (ui::CloseGameWindow: main.cpp logs "Window closed", saves settings.ini and ends
// the process).
//
// The profile's saves and reads. A state machine, sub_8230DCD8, which the main thread runs each frame before the title's
// input (sub_82403200 through sub_82402FC8), does them: its step at 0x82FE0500 (1-10 while one runs, 0 idle), which when
// idle takes up the next of the operations queued at 0x8320C6E0 (8 bytes a ring, 0 an empty place, each cleared as it's
// taken up). A save writes ups.bak, then deletes ups.dat (XContentCreate, create always: at once, on the main thread),
// writes it again and deletes ups.bak, its writes on an operation's thread (sub_82731790, starting at 0x82731758), one
// step a frame; a start whose ups.dat is damaged takes ups.bak instead. So the quit waits while the machine's step isn't 0,
// while an operation is queued, and while an operation's thread runs (netplay_state.cpp's AsyncWorkRunning but for the
// loader's reads): waiting for the thread alone, it could end the game between the backup's write and the profile's,
// which the next start then reads without the save (review r8b, M1). All three are guest state, read only.
//
// Netplay. In a session (netplay::session::Configured, from boot) nothing of this acts: the hooks call the game's
// functions alone. Elsewhere every guest write here is a function of guest state alone (the opacity from UI 2's fade and
// the countdown, the icon from the texture's own stick, the bar's fields put back), so that a sync test's first run and
// its replay write alike; only the quit, a host action, is held back in a replay and in sync and rollback tests.
#include "game/help_bar.h"
#include "gpu/memory_watch.h"
#include "gpu/xenos.h"
#include "kernel/threads.h"
#include "log.h"
#include "netplay/replay.h"
#include "netplay/rollback_test.h"
#include "netplay/session.h"
#include "netplay/sync_test.h"
#include "ui/window.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <string>

#include <windows.h>

extern "C" PPC_FUNC(__imp__sub_82404B08);
extern "C" PPC_FUNC(__imp__sub_823A7FB8);
extern "C" PPC_FUNC(__imp__sub_823B3598);

namespace
{
    // The title's state (+0 nonzero while it runs, +1 2 once it has left for the menus, +6 the countdown after a press),
    // the kind shown, and the title's.
    constexpr uint32_t kTitle = 0x8303B560, kTitleRunning = kTitle, kTitleLeaving = kTitle + 1, kLeaving = 2;
    constexpr uint32_t kCountdown = kTitle + 6, kKind = 0x830366A6, kTitleKind = 2;
    // The pads' records the title reads, their buttons pressed this frame (the game's bits), and the players' pads.
    constexpr uint32_t kPadRecords = 0x831011E0, kPadRecordSize = 44, kPadPressed = 8, kPadCount = 4;
    constexpr uint32_t kButtonBack = 0x200;
    constexpr uint32_t kPlayerPads = 0x830B8C94, kPadTakesPart = 0x830B8C84;
    // The help bar's draw, and what it reads: its buttons line and left text (u16[128] each, UTF-16BE) and its squeeze;
    // and the 2D fade it sets. The bar object's state whose fade the draw takes from the object's +16.
    constexpr uint32_t kBarDraw = 0x823B3598;
    constexpr uint32_t kBarLine = 0x831A5C98, kBarLeft = 0x831A5B98, kBarTextBytes = 256, kBarSqueeze = 0x830404DC;
    constexpr uint32_t kFade2D = 0x8309A2BC;
    constexpr uint32_t kClosing = 4, kStandInSize = 20;
    // Font 0's glyph 199 (escape @D): its rect in sprite set 0 (u16 x0, y0, x1, y1; then the texture's set and slot).
    constexpr uint32_t kBackGlyph = 0x82C6E57C;
    // Sprite set 0's textures: [kSetTextures] its table, 8 bytes a slot, +0 the texture's header, a D3D texture whose
    // fetch constant's six words start at +16. Slot 13's, as the disc has it: 256x128, 8888 with 8-in-32 endian (format
    // 6), tiled, its pitch 256 texels, one level (no mip address), 2D.
    constexpr uint32_t kSetTextures = 0x82C6DBA8, kIconSlot = 13, kFetch = 16;
    constexpr uint32_t kIconPitch = 256, kIconHeight = 128;
    // The stick's cell, the empty area right of it, and the icon's cell in that: 46x46 as the stick's, 2 texels clear of
    // the stick's on the left and of the texture's edge on the right, so that filtering at either cell's edge reads
    // nothing of the other's.
    constexpr uint32_t kCell = 46, kStickX = 160, kStickY = 51;
    constexpr uint32_t kAreaX0 = 206, kAreaY0 = 51, kAreaX1 = 256, kAreaY1 = 102;
    constexpr uint32_t kIconX = 208, kIconY = 51;
    // The guest function an asynchronous operation's thread starts at (sub_827315F8's; a save's among them).
    constexpr uint32_t kOperationThread = 0x82731758;
    // The profile's state machine (sub_8230DCD8): its step (0 idle), and its queue of operations (8 bytes, 0 empty).
    constexpr uint32_t kProfileStep = 0x82FE0500, kProfileQueue = 0x8320C6E0, kProfileQueueSize = 8;
    // How long the quit waits for them to end.
    constexpr auto kOperationWait = std::chrono::seconds(10);

    using Cell = std::array<uint32_t, kCell * kCell>; // texels as the texture holds them: 0xAARRGGBB

    uint32_t g_standIn = 0; // the stand-in for the help bar's object, allocated at its first use
    bool g_icon = false;    // this frame's indicator shows the icon (else "BACK")

    struct Quit
    {
        bool taken = false, closing = false, waitLogged = false;
        std::chrono::steady_clock::time_point at;
    };
    Quit g_quit;

    // Whether a pad takes part (a player's), which keeps the title's input from taking presses.
    bool PadTakesPart()
    {
        for (uint32_t player = 0; player < kPadCount; player++)
        {
            const uint8_t pad = *guest::ToHost(kPlayerPads + player);
            if (pad != 0xFF && *guest::ToHost(kPadTakesPart + pad) != 0)
                return true;
        }
        return false;
    }

    // The indicator's opacity: the title's text's fade (UI 2's +16) while the title takes presses: down to 0 over the
    // 10 frames after a press, as the countdown goes from 30 to 20 (its first, 31, clamped), and 0 once the title has
    // left (+0 0, +1 2: the countdown over, its text fading out for 30 frames more).
    float Opacity(uint32_t object)
    {
        if (!*guest::ToHost(kTitleRunning) || *guest::ToHost(kTitleLeaving) == kLeaving)
            return 0.0f;
        float opacity = std::clamp(std::bit_cast<float>(guest::LoadU32(object + 16)), 0.0f, 1.0f);
        if (const uint8_t countdown = *guest::ToHost(kCountdown))
            opacity *= std::clamp((float(countdown) - 20.0f) / 10.0f, 0.0f, 1.0f);
        return opacity;
    }

    // --- the icon -------------------------------------------------------------------------------------------------

    // Texture 13's base level in guest memory (its physical view's address), or 0 where the texture isn't as the disc
    // has it (not loaded yet, or another).
    uint32_t IconTexture()
    {
        const uint32_t table = guest::LoadU32(kSetTextures);
        const uint32_t header = table ? guest::LoadU32(table + 8 * kIconSlot) : 0;
        if (!header)
            return 0;
        uint32_t words[6];
        for (uint32_t i = 0; i < 6; i++)
            words[i] = guest::LoadU32(header + kFetch + 4 * i);
        if (words[0] != 0x82000002 || (words[1] & 0xFFF) != 0x086 || words[2] != 0x000FE0FF || words[5] != 0x00000200)
            return 0;
        const uint32_t physical = words[1] & 0xFFFFF000;
        return physical ? guest::PhysicalToGuest(physical) : 0;
    }

    uint32_t TexelAddress(uint32_t texture, uint32_t x, uint32_t y)
    {
        return texture + gpu::xenos::TiledOffset2D(x, y, kIconPitch, 4);
    }

    Cell ReadCell(uint32_t texture, uint32_t x0, uint32_t y0)
    {
        Cell cell;
        for (uint32_t y = 0; y < kCell; y++)
            for (uint32_t x = 0; x < kCell; x++)
                cell[y * kCell + x] = guest::LoadU32(TexelAddress(texture, x0 + x, y0 + y));
        return cell;
    }

    // Back's icon from the stick's: a dark triangle pointing left over the disc, centered on its opaque part, its edges
    // covered by 4x4 samples a texel. Empty where the stick has nothing opaque.
    Cell MakeIcon(const Cell& stick)
    {
        int x0 = kCell, y0 = kCell, x1 = -1, y1 = -1;
        for (int y = 0; y < int(kCell); y++)
            for (int x = 0; x < int(kCell); x++)
                if ((stick[y * kCell + x] >> 24) > 128)
                {
                    x0 = std::min(x0, x), x1 = std::max(x1, x);
                    y0 = std::min(y0, y), y1 = std::max(y1, y);
                }
        if (x1 < 0)
            return {};
        const float cx = (x0 + x1 + 1) / 2.0f, cy = (y0 + y1 + 1) / 2.0f, r = (x1 - x0 + 1) / 2.0f * 0.42f;
        const float tip[2] = { cx - r, cy }, top[2] = { cx + r * 0.7f, cy - r * 0.95f }, bottom[2] = { cx + r * 0.7f, cy + r * 0.95f };
        const auto inside = [&](float px, float py) {
            const auto side = [&](const float* a, const float* b) { return (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]); };
            const float s1 = side(tip, top), s2 = side(top, bottom), s3 = side(bottom, tip);
            return (s1 >= 0 && s2 >= 0 && s3 >= 0) || (s1 <= 0 && s2 <= 0 && s3 <= 0);
        };
        constexpr uint32_t kDark = 32;
        Cell icon = stick;
        for (uint32_t y = 0; y < kCell; y++)
            for (uint32_t x = 0; x < kCell; x++)
            {
                uint32_t& texel = icon[y * kCell + x];
                int covered = 0;
                for (int j = 0; j < 4; j++)
                    for (int i = 0; i < 4; i++)
                        covered += inside(x + (i + 0.5f) / 4, y + (j + 0.5f) / 4);
                if (!covered || !(texel >> 24))
                    continue;
                uint32_t out = texel & 0xFF000000;
                for (int shift = 16; shift >= 0; shift -= 8)
                {
                    const uint32_t c = (texel >> shift) & 0xFF;
                    out |= uint32_t((c * (16 - covered) + kDark * covered + 8) / 16) << shift;
                }
                texel = out;
            }
        return icon;
    }

    // Whether Back's icon is in texture 13 now, made there if it isn't and its place is still empty.
    bool IconReady()
    {
        static bool logged = false;
        const auto fail = [&](const char* why) {
            if (!logged)
                LOG_WARN("Quit to Desktop: font 0's icon texture %s: the indicator says BACK in words", why);
            logged = true;
            return false;
        };
        // Glyph 199's texture: set 0's slot 13, which the icon's rect is in (else the rect written for the draw would
        // show another texture's texels: review r8b, N7).
        const uint8_t* glyph = guest::ToHost(kBackGlyph);
        if ((glyph[8] << 8 | glyph[9]) != 0 || (glyph[10] << 8 | glyph[11]) != kIconSlot)
            return fail("isn't glyph 199's");
        const uint32_t texture = IconTexture();
        if (!texture)
            return fail("isn't as the disc has it");
        const Cell icon = MakeIcon(ReadCell(texture, kStickX, kStickY));
        if (!(icon[(kCell / 2) * kCell + kCell / 2] >> 24))
            return fail("has no stick to make Back's from");
        // The area right of the stick: empty but for the icon's cell, which is empty or holds the icon.
        bool empty = true, made = true;
        for (uint32_t y = kAreaY0; y < kAreaY1; y++)
            for (uint32_t x = kAreaX0; x < kAreaX1; x++)
            {
                const uint32_t texel = guest::LoadU32(TexelAddress(texture, x, y));
                const bool inCell = x >= kIconX && x < kIconX + kCell && y >= kIconY && y < kIconY + kCell;
                if (!inCell && (texel >> 24))
                    return fail("isn't empty right of the stick");
                if (inCell)
                {
                    empty = empty && !(texel >> 24);
                    made = made && texel == icon[(y - kIconY) * kCell + (x - kIconX)];
                }
            }
        if (made)
            return true;
        if (!empty)
            return fail("holds something else right of the stick");
        // Written as the guest would (the netplay page log's store map), and the renderer's copy of the pages dropped.
        const uint32_t levelBytes = kIconPitch * kIconHeight * 4;
        guest::BeforeHostWrite(texture, levelBytes);
        gpu::watch::PrepareHostWrite(texture, levelBytes);
        for (uint32_t y = 0; y < kCell; y++)
            for (uint32_t x = 0; x < kCell; x++)
                guest::StoreU32(TexelAddress(texture, kIconX + x, kIconY + y), icon[y * kCell + x]);
        LOG_INFO("Quit to Desktop: Back's icon made in font 0's icon texture (%08X, cell %u,%u)", texture, kIconX, kIconY);
        return true;
    }

    // --- quitting -------------------------------------------------------------------------------------------------

    // Whether one of the game's asynchronous operations runs: its thread not finished and not blocked in a wait.
    bool OperationRunning()
    {
        bool running = false;
        kernel::ForEachThread([&](kernel::GuestThread& thread) {
            if (!running && thread.StartAddress() == kOperationThread && thread.waits.load(std::memory_order_acquire) == 0 &&
                thread.NativeHandle() && WaitForSingleObject(thread.NativeHandle(), 0) == WAIT_TIMEOUT)
                running = true;
        });
        return running;
    }

    // What the quit waits for, as the log names it, or empty: the profile's state machine between its steps (a save or
    // read under way), an operation queued for it, or an operation's thread running (guest state and the thread list,
    // read only).
    std::string Waiting()
    {
        if (const uint32_t step = guest::LoadU32(kProfileStep))
            return "the profile's save or read (its step " + std::to_string(step) + ")";
        for (uint32_t i = 0; i < kProfileQueueSize; i++)
            if (*guest::ToHost(kProfileQueue + i))
                return "the profile's queued save or read";
        return OperationRunning() ? "the game's file operation" : std::string();
    }

    // Each frame of the title once Back was taken: the window closed once nothing's waited for, or 10 s on.
    void Close()
    {
        if (g_quit.closing)
            return;
        const std::string waiting = Waiting();
        if (!waiting.empty() && std::chrono::steady_clock::now() - g_quit.at < kOperationWait)
        {
            if (!g_quit.waitLogged)
                LOG_INFO("Title: waiting for %s to end before quitting", waiting.c_str());
            g_quit.waitLogged = true;
            return;
        }
        if (!waiting.empty())
            LOG_WARN("Title: %s still runs after 10 s: quitting anyway", waiting.c_str());
        else if (g_quit.waitLogged)
            LOG_INFO("Title: waited %.2f s: quitting",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - g_quit.at).count());
        g_quit.closing = true;
        if (!ui::CloseGameWindow())
        {
            LOG_WARN("Title: no window to close (HEADLESS): the game goes on");
            g_quit = {};
        }
    }

    // Whether the quit can act: not in a replay or a test that replays (sync, rollback).
    bool QuitHeldBack()
    {
        return netplay::replay::Active() || netplay::synctest::Active() || netplay::rollbacktest::Enabled();
    }
}

// The title's text's frame (r3: UI object 2; r4: its argument). Returns 1. After it, while the text shows, the
// indicator's draw queued (above).
PPC_FUNC(sub_823A7FB8)
{
    const uint32_t object = ctx.r3.u32;
    __imp__sub_823A7FB8(ctx, base);
    if (netplay::session::Configured())
        return;
    const uint64_t result = ctx.r3.u64;
    const float opacity = Opacity(object);
    if (opacity > 0.0f)
    {
        if (!g_standIn)
            g_standIn = guest::SystemAlloc(kStandInSize);
        if (g_standIn)
        {
            g_icon = IconReady();
            guest::StoreU32(g_standIn, kClosing);
            guest::StoreU32(g_standIn + 16, std::bit_cast<uint32_t>(opacity));
            ctx.r3.u64 = kBarDraw;
            ctx.r4.u64 = g_standIn;
            ctx.r5.u64 = 0;
            sub_823BB3F8(ctx, base);
        }
    }
    ctx.r3.u64 = result;
}

// The help bar's draw given the title's stand-in (help_bar.cpp): the indicator's line in place of the bar's, the icon's
// rect in glyph 199's, then the bar's fields, the rect and the 2D fade put back.
bool game::DrawQuitToDesktop(PPCContext& ctx, uint8_t* base)
{
    if (!g_standIn || ctx.r3.u32 != g_standIn)
        return false;
    const std::u16string line = g_icon ? u"@D   Quit to Desktop" : u"BACK   Quit to Desktop";
    uint8_t savedLine[kBarTextBytes], savedLeft[2], savedRect[8];
    std::memcpy(savedLine, guest::ToHost(kBarLine), sizeof(savedLine));
    std::memcpy(savedLeft, guest::ToHost(kBarLeft), sizeof(savedLeft));
    std::memcpy(savedRect, guest::ToHost(kBackGlyph), sizeof(savedRect));
    const uint32_t squeeze = guest::LoadU32(kBarSqueeze), fade = guest::LoadU32(kFade2D);
    const auto storeU16 = [](uint32_t address, uint16_t value) {
        guest::BeforeHostWrite(address, 2);
        uint8_t* bytes = guest::ToHost(address);
        bytes[0] = uint8_t(value >> 8);
        bytes[1] = uint8_t(value);
    };
    for (size_t i = 0; i <= line.size(); i++)
        storeU16(kBarLine + 2 * uint32_t(i), i < line.size() ? uint16_t(line[i]) : 0);
    storeU16(kBarLeft, 0);
    guest::StoreU32(kBarSqueeze, std::bit_cast<uint32_t>(1.0f));
    if (g_icon)
    {
        storeU16(kBackGlyph, uint16_t(kIconX));
        storeU16(kBackGlyph + 2, uint16_t(kIconY));
        storeU16(kBackGlyph + 4, uint16_t(kIconX + kCell));
        storeU16(kBackGlyph + 6, uint16_t(kIconY + kCell));
    }
    __imp__sub_823B3598(ctx, base);
    guest::BeforeHostWrite(kBarLine, sizeof(savedLine));
    std::memcpy(guest::ToHost(kBarLine), savedLine, sizeof(savedLine));
    guest::BeforeHostWrite(kBarLeft, sizeof(savedLeft));
    std::memcpy(guest::ToHost(kBarLeft), savedLeft, sizeof(savedLeft));
    guest::BeforeHostWrite(kBackGlyph, sizeof(savedRect));
    std::memcpy(guest::ToHost(kBackGlyph), savedRect, sizeof(savedRect));
    guest::StoreU32(kBarSqueeze, squeeze);
    guest::StoreU32(kFade2D, fade);
    return true;
}

// The title's input, each frame of the title (r3 unused). After the game's, at the title and under its gates, Back on any
// pad quits; once it has, the title takes no more input.
PPC_FUNC(sub_82404B08)
{
    if (netplay::session::Configured() || QuitHeldBack())
    {
        __imp__sub_82404B08(ctx, base);
        return;
    }
    if (g_quit.taken)
    {
        Close();
        return;
    }
    __imp__sub_82404B08(ctx, base);
    if (*guest::ToHost(kCountdown) != 0 || *guest::ToHost(kKind) != kTitleKind || PadTakesPart())
        return;
    for (uint32_t pad = 0; pad < kPadCount; pad++)
    {
        if (guest::LoadU32(kPadRecords + kPadRecordSize * pad + kPadPressed) & kButtonBack)
        {
            LOG_INFO("Title: Back pressed on pad %u: quitting to the desktop", pad);
            g_quit.taken = true;
            g_quit.at = std::chrono::steady_clock::now();
            Close();
            return;
        }
    }
}
