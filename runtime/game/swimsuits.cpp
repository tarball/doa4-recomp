// DOAX2's swimsuits chosen in character select (DOA4-specific addresses; GAME_SWIMSUITS, swimsuit/swimsuits.h;
// analysis/doax2_swimsuits.md, Milestones 4 and 5). With the swimsuits on (settings.ini's [swimsuits]), the costumes are
// the game's own, and in character select's costume list of one of the nine girls left or right opens a swimsuits menu
// over the portrait grid (ui/picker.h; the help bar under the screen says so meanwhile, "⇐ ⇒ DOAX2 Costumes" before
// its (A) Select): the swimsuits that fit her, as thumbnails (swimsuits::WantThumbnails), in tabs by whose design they
// are, hers first. While it's open it has the player's input: left and right move its highlight
// (across tabs), LB and RB change tabs, A chooses the highlighted swimsuit, B goes back to the list. A swimsuit is worn
// on the girl's carrier (swimsuits::CarrierOf: the costume her swimsuits are converted into), which the menu selects as
// it opens, so that the preview shows the highlighted swimsuit on her once it rests (put on, converted, and the carrier's
// model loaded again); choosing one confirms the carrier as the player's costume, and the game goes on with it. Its
// girl's last swimsuit is remembered in settings.ini's [swimsuits] (kas = wertwo.afs:26) for her menu's next opening.
// Both sides can wear one girl's carrier in two different swimsuits: the other side's swimsuit on her leaves hers to
// choose but that one, and the other side in her carrier as her own costume leaves her swimsuits to browse only, as the
// game keeps the two sides off one costume (HoldersOf).
//
// The swimsuit goes on the fighter whose pick chose it, and on no one else (Milestone 6). The carrier's model is served
// load by load (swimsuits::ServeBy): a load gets the wearer wanted for the loader slot its bytes land in (each slot's
// body buffer, 0x83035D64 + 56 x slot, fixed at boot), else the disc's own model. A slot's wanted wearer is set where
// the game gives it a model: by the loader's request (sub_823FE870: the preview of a player's menu, else the disc's own,
// as for every computer opponent and preload), and by the fight's assignment of slots to fighters (sub_823E4748, from
// every mode's setup: each fighter's slot the wearer its own pick chose, by side and member). Where a slot holds a
// carrier in another wearer than the one wanted, its body is read again past the loader's checks. Once the picks are
// over, a slot still holding a swimsuit is put aside, so that nothing takes it by its content (game::UpdateSwimsuits).
//
// Every function replaced here does what the game's does, at once, unless the swimsuits are changeable (Active): with
// the option off, or in a netplay session, the game is the original, and nothing of the menu is made.
//
// Character select (the front end's screen 4, menus.cpp) keeps a record a player at 0x83103240, 140 bytes: +0 its state
// (1 the character grid, 2 the costume list, 3 chosen; handlers at 0x82C34704, the costume list's sub_82525200), +24 its
// input (a pad's: +0 the pad, +3 the directions held, +4 their repeat count), +29 the character under the cursor, +32
// the picks made, +40 its panel, +44 the costume highlighted, +48 the pick, +52 + pick each pick's costume, +112 +
// character the costume last shown for each character. A player's pad words are at 0x830366E0 + 44 x the pad (+0 held,
// +8 pressed this frame; the game's bits: 0x10 A, 0x20 B, 0x200 Back, 0x1000 LB, 0x2000 RB). The sides' picks are at
// 0x83103074 (the character) and 0x831030BC (the costume, as each is confirmed), 15 a side. A costume's preview is a
// request (sub_82526CF0(record, chosen): the preview index sub_825261B8(record), the model of the costume's first color,
// sub_82526B78(character, costume, 0); chosen 1 from the confirm, sub_82525848, which frames it as a chosen costume's,
// its display record's +11) that the preview task (sub_8252B248, its records at 0x831035D4, 8 bytes each: +0 the loader
// slot, +1 and +2 the character and model, +4 a request waiting, +5 the stage, +6 busy) serves through the loader slot's
// request, sub_823FE870(slot, character, model). That skips a model already loaded three times over: the preview
// record's (sub_8252BC40: the same model, its stage 2), the slot's (+3/+4, the character and model asked for) and the
// slot's file indices (sub_823FE150's state 0: +32, the model list entry loaded, whose body files equal the new one's).
// So a swimsuit put on forces the preview's slot's next request: its +3 cleared, and its +32 a copy of the entry loaded
// with the body's files none, so that the body alone is read again, then the preview record's stage cleared before the
// game's own request. The slot records are at 0x830ADBEC, 44 bytes each (+0 the state, 0xFF idle). A model's files:
// 0x82C5E738 + 8 x character, +4 the model list (8 bytes a model: the body's .tpr and .cat, the head's, as file
// indices), and 0x82C3B2E8 + 4 x file index: +0 the archive (CRI's partition: 3 chrone.afs, 4 chrtwo.afs, 5
// chrthree.afs), +2 the entry.
#include "game/fight.h"
#include "game/help_bar.h"
#include "guest_abi.h"
#include "log.h"
#include "netplay/frame.h"
#include "netplay/session.h"
#include "settings.h"
#include "swimsuit/swimsuits.h"
#include "ui/notices.h"
#include "ui/picker.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>

#if GAME_SWIMSUITS

extern "C" PPC_FUNC(__imp__sub_82525200);
extern "C" PPC_FUNC(__imp__sub_823FE870);
extern "C" PPC_FUNC(__imp__sub_823E4748);
extern "C" PPC_FUNC(__imp__sub_82528190);
extern "C" PPC_FUNC(__imp__sub_8252BED8);
extern "C" PPC_FUNC(__imp__sub_823B3598);

namespace
{
    constexpr uint32_t kSelectPlayers = 0x83103240, kSelectPlayerSize = 140;
    constexpr uint32_t kSelectActive = 0x830B8C84;           // a byte a player: nonzero while its record takes part
    constexpr uint32_t kPads = 0x830366E0, kPadSize = 44;    // the players' pad words: +0 held, +8 pressed
    constexpr uint32_t kButtonA = 0x10, kButtonB = 0x20, kButtonBack = 0x200, kButtonLB = 0x1000, kButtonRB = 0x2000;
    constexpr uint32_t kPickCharacters = 0x83103074, kPickCostumes = 0x831030BC; // 15 a side
    constexpr uint32_t kPreviews = 0x831035D4;               // the preview task's records, 8 bytes each
    constexpr uint32_t kSlots = 0x830ADBEC, kSlotSize = 44;  // the model loader's slots
    constexpr uint32_t kModels = 0x82C5E738, kFiles = 0x82C3B2E8;
    constexpr uint32_t kCostumeList = 2;                     // a player's state in the costume list
    constexpr uint32_t kCostumeCounts = 0x83103000;          // the costumes unlocked, 25 a player's group, by character
    // The help bar under the front end's screens (sub_823B3598): its buttons line, u16[128] in UTF-16BE (character
    // select's "@A   Select      @B   Back" in the game's language, set as the screen starts), the bar's type (0 a
    // menu's, 1 and 3 a message box's) and the screen shown (the scene manager's +0, a signed byte: 4 character select).
    constexpr uint32_t kBarLine = 0x831A5C98, kBarLineLength = 128, kBarType = 0x82C79B1C;
    constexpr uint32_t kScreen = 0x8310B618, kCharacterSelect = 4;
    // Where the line ends on the right (the bar's layout's x, a float, plus 1200), its scale (the bar's squeeze, from
    // its own measure, times 0.9 in Japanese, else 0.95), and the language (the profile's byte, or Japanese, 0, without
    // one).
    constexpr uint32_t kBarX = 0x82F69E5C, kBarRight = 0x822BE770, kBarSqueeze = 0x830404DC;
    constexpr uint32_t kBarScaleJapanese = 0x821612A0, kBarScale = 0x821B6DE0;
    constexpr uint32_t kProfileSettings = 0x83035CC8, kLanguage = 0x82FCC7AF;
    // The right end of the bar's DEAD OR ALIVE 4 logo in the 1280x720 frame (its band's art, fixed), and the room the
    // bar's hint keeps from it.
    constexpr float kLogoRight = 418, kLogoRoom = 16;
    constexpr uint32_t kDisplays = 0x82E762BC, kDisplaySize = 36; // the previews' display records, by panel
    constexpr uint32_t kSoundMove = 9, kSoundChoose = 60, kSoundBack = 5; // the costume list's sounds
    constexpr uint32_t kSlotBuffers = 0x83035D64, kSlotBufferStride = 56; // each loader slot's body buffer, set at boot
    constexpr uint32_t kLoadList = 0x830AD08C, kLoadListSize = 12;        // the fight's load list, 4 entries
    constexpr uint32_t kFighters = 0x830AD108, kFighterSide = 77, kFighterSize = 5; // the fight's fighter records
    constexpr uint32_t kPreviewGuard = 0x82E762B4; // nonzero while character select's previews are up
    constexpr uint32_t kGameMode = 0x83035CC0;     // the fight's game mode: 3 Story, 4 Time Attack, 6 Survival (one human)
    // The menu's place in a 1280x720 frame: the portrait grid's, under the panels; each player's half when two choose.
    constexpr float kPickerLeft = 72, kPickerRight = 1208, kPickerTop = 437, kPickerHeight = 205, kPickerGap = 16;
    // Frames the highlight rests on a swimsuit before the preview puts it on (so that moving fast converts nothing).
    constexpr uint32_t kRest = 8;

    // Whether the swimsuits can be chosen: the option composed them changeable, which it never does in a netplay session
    // (runtime/main.cpp), checked again here.
    bool Active()
    {
        return swimsuits::Changeable() && !netplay::session::Configured();
    }

    uint8_t LoadU8(uint32_t address)
    {
        return *guest::ToHost(address);
    }

    uint16_t LoadU16(uint32_t address)
    {
        const uint8_t* bytes = guest::ToHost(address);
        return uint16_t(bytes[0] << 8 | bytes[1]);
    }

    void StoreU8(uint32_t address, uint8_t value)
    {
        guest::BeforeHostWrite(address, 1);
        *guest::ToHost(address) = value;
    }

    void StoreU16(uint32_t address, uint16_t value)
    {
        guest::BeforeHostWrite(address, 2);
        uint8_t* bytes = guest::ToHost(address);
        bytes[0] = uint8_t(value >> 8);
        bytes[1] = uint8_t(value);
    }

    float LoadF32(uint32_t address)
    {
        return std::bit_cast<float>(guest::LoadU32(address));
    }

    // Calls guest code with integer arguments from r3; returns r3.
    uint32_t Call(PPCContext& ctx, uint8_t* base, void (*function)(PPCContext&, uint8_t*), std::initializer_list<uint64_t> arguments = {})
    {
        PPCRegister* const registers[] = { &ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10 };
        size_t i = 0;
        for (const uint64_t argument : arguments)
            registers[i++]->u64 = argument;
        function(ctx, base);
        return ctx.r3.u32;
    }

    // Where the help bar's buttons line, as its buffer has it now, begins on the left in the 1280x720 frame: its right
    // end less its width (font 0's measure, sub_823BE2C0, at size 1, as the bar's own measure takes it, sub_823B2EF0's:
    // a text item of 12 bytes, +0 the font, +4 the text, +8 to +11 1, 0, 1, 0, with the 2D text's scale globals at 1, as
    // the bar's measure and draw set them) at its scale.
    float BarLineLeft(PPCContext& ctx, uint8_t* base)
    {
        constexpr uint32_t kTextScale = 0x82C68CEC; // x and y, floats
        static const uint32_t item = guest::SystemAlloc(16);
        if (!item)
            return LoadF32(kBarX) + LoadF32(kBarRight); // (unmeasured: as if it fit)
        guest::StoreU32(item, 0);
        guest::StoreU32(item + 4, kBarLine);
        guest::StoreU32(item + 8, 0x01000100);
        const uint32_t scaleX = guest::LoadU32(kTextScale), scaleY = guest::LoadU32(kTextScale + 4);
        guest::StoreU32(kTextScale, std::bit_cast<uint32_t>(1.0f));
        guest::StoreU32(kTextScale + 4, std::bit_cast<uint32_t>(1.0f));
        ctx.f1.f64 = 1.0;
        Call(ctx, base, sub_823BE2C0, { item });
        const float width = float(ctx.f1.f64);
        guest::StoreU32(kTextScale, scaleX);
        guest::StoreU32(kTextScale + 4, scaleY);
        const bool japanese = guest::LoadU32(kProfileSettings) == 0 || LoadU8(kLanguage) == 0;
        const float scale = LoadF32(kBarSqueeze) * LoadF32(japanese ? kBarScaleJapanese : kBarScale);
        return LoadF32(kBarX) + LoadF32(kBarRight) - width * scale;
    }

    void PlaySound(PPCContext& ctx, uint8_t* base, uint32_t sound)
    {
        ctx.f1.f64 = 1.0;
        Call(ctx, base, sub_82543010, { sound });
    }

    uint32_t g_entries = 0; // 4 model list entries of 8 bytes, in guest memory: a slot's loaded entry without its body

    // --- serving the carriers' models, load by load ---------------------------------------------------------------------

    // What a load of a carrier into a loader slot gets: the carrier (kas02) and its swimsuit (empty: the disc's own model).
    struct Wearer
    {
        std::string carrier, swimsuit;
        bool operator==(const Wearer&) const = default;
    };
    // Per loader slot, under g_wear (the game's read thread asks for them): the wearer its next load of a carrier gets,
    // and the one its body was last read for.
    std::mutex g_wear;
    Wearer g_slotWanted[4], g_slotServed[4];
    // Per loader slot, on the main thread: the swimsuit a player's menu shows on its preview, for the pick it was shown
    // for (the slot is the preview's panel; side = panel % 2, and the pick, the record's +48), whether its pick's confirm
    // left the preview a request still to come (A before the preview showed the swimsuit: the request comes after the
    // confirm), and the frame its preview was last loaded again to take one off (the list's check, below).
    struct Previewed
    {
        Wearer wearer;
        uint32_t pick = 0;
        bool confirmed = false;
    };
    Previewed g_preview[4];
    uint64_t g_takenOff[4] = {};

    // The loader slot whose body buffer a model's first byte lands in, or -1 (logged once: a load the slots don't know).
    int SlotAt(const uint8_t* destination)
    {
        const uint64_t at = uint64_t(destination - guest::ToHost(0));
        for (uint32_t slot = 0; slot < 4; slot++)
            if (guest::LoadU32(kSlotBuffers + kSlotBufferStride * slot) == at)
                return int(slot);
        static std::atomic<bool> logged{ false };
        if (!logged.exchange(true))
            LOG_WARN("Swimsuits: a carrier's model loaded at %08llX, in no loader slot's body buffer: its disc's own model", (unsigned long long)at);
        return -1;
    }

    // The loader slot whose catalog buffer a catalog's first byte lands in (each slot's, set at boot beside its body
    // buffer: 0x83035D68 + 56 x slot), or -1.
    int CatalogSlotAt(const uint8_t* destination)
    {
        const uint64_t at = uint64_t(destination - guest::ToHost(0));
        for (uint32_t slot = 0; slot < 4; slot++)
            if (guest::LoadU32(kSlotBuffers + 4 + kSlotBufferStride * slot) == at)
                return int(slot);
        static std::atomic<bool> logged{ false };
        if (!logged.exchange(true))
            LOG_WARN("Swimsuits: a carrier's catalog loaded at %08llX, in no loader slot's catalog buffer: its disc's own", (unsigned long long)at);
        return -1;
    }

    // Has the runtime serve the carriers' models by the slots' wanted wearers (once), and each one's catalog with the
    // model its slot was served (the catalog of the model whose bytes landed in the same slot's body buffer last, which
    // the game's loader reads right before it: never the wanted wearer's, which may have changed since).
    void ServeBySlots()
    {
        static bool serving = false;
        if (serving)
            return;
        serving = true;
        swimsuits::ServeBy(
            [](const std::string& carrier, const uint8_t* destination) {
                const int slot = SlotAt(destination);
                std::lock_guard lock(g_wear);
                return slot >= 0 && g_slotWanted[slot].carrier == carrier ? g_slotWanted[slot].swimsuit : std::string();
            },
            [](const std::string& carrier, const uint8_t* destination, const std::string& swimsuit) {
                const int slot = SlotAt(destination);
                LOG_INFO("Swimsuits: slot %d's model: %s in %s", slot, carrier.c_str(), swimsuit.empty() ? "its own" : swimsuit.c_str());
                if (slot < 0)
                    return;
                std::lock_guard lock(g_wear);
                g_slotServed[slot] = { carrier, swimsuit };
            },
            [](const uint8_t* catalogDestination) -> const uint8_t* {
                const int slot = CatalogSlotAt(catalogDestination);
                return slot < 0 ? nullptr : guest::ToHost(guest::LoadU32(kSlotBuffers + kSlotBufferStride * uint32_t(slot)));
            },
            [](const std::string& carrier, const uint8_t* destination, const std::string& swimsuit, bool own) {
                LOG_INFO("Swimsuits: slot %d's catalog: %s%s%s, %s", CatalogSlotAt(destination), carrier.c_str(), swimsuit.empty() ? "" : " in ",
                    swimsuit.c_str(),
                    own                ? (swimsuit.empty() ? "its own" : "the swimsuit's")
                    : swimsuit.empty() ? "the disc's (no load of its model there)"
                                       : "the disc's (the swimsuit has none)");
            });
    }

    void Want(uint32_t slot, const Wearer& wearer)
    {
        std::lock_guard lock(g_wear);
        g_slotWanted[slot] = wearer;
    }

    // The swimsuit a slot's body was last read in, if it was the carrier's (else the disc's own model, empty).
    std::string ServedIn(uint32_t slot, const std::string& carrier)
    {
        std::lock_guard lock(g_wear);
        return g_slotServed[slot].carrier == carrier ? g_slotServed[slot].swimsuit : std::string();
    }

    // The carrier (kas02) whose model a file is (a body's .tpr, by its index), or empty.
    std::string CarrierOfFile(uint16_t file)
    {
        const uint8_t partition = file == 0xFFFF ? 0 : LoadU8(kFiles + 4 * file);
        const char* const archives[] = { "chrone.afs", "chrtwo.afs", "chrthree.afs" };
        if (partition < 3 || partition > 5)
            return {};
        return swimsuits::CostumeAt(archives[partition - 3], LoadU16(kFiles + 4 * file + 2));
    }

    // The carrier (kas02) a character's model is, or empty (memory only: no guest code).
    std::string CarrierOfModel(uint8_t character, uint32_t model)
    {
        if (character > 24 || model > 0xFF)
            return {};
        const uint32_t list = guest::LoadU32(kModels + 8 * character + 4);
        return list ? CarrierOfFile(LoadU16(list + 8 * model)) : std::string();
    }

    // Whether a request for a carrier would leave a slot's body as it is: the slot holds, or is loading, the same model
    // (the request returns at once), or the body it last loaded is the carrier's (another color of the costume, whose
    // state 0 skips the body: same files).
    bool KeepsBody(uint32_t slot, uint8_t character, uint8_t model, const std::string& carrier)
    {
        const uint32_t record = kSlots + kSlotSize * slot;
        if (LoadU8(record) == 0xFF ? LoadU8(record + 5) == character && LoadU8(record + 6) == model
                                   : LoadU8(record + 3) == character && LoadU8(record + 4) == model)
            return true;
        const uint32_t loaded = guest::LoadU32(record + 32);
        return loaded && CarrierOfFile(LoadU16(loaded)) == carrier;
    }

    // Makes a slot's next state 0 read its body again: its loaded entry (+32) a copy without the body's files, so that
    // only the body is read; with `asked`, its asked-for character (+3) cleared too, so that a request isn't skipped.
    void ForceBody(uint32_t slot, bool asked)
    {
        const uint32_t record = kSlots + kSlotSize * slot;
        if (asked)
            StoreU8(record + 3, 0xFF);
        const uint32_t loaded = guest::LoadU32(record + 32);
        if (!loaded || (LoadU8(record) != 0xFF && LoadU8(record) != 0))
            return; // nothing loaded, or a load under way (a request cancels it and clears +32 itself)
        if (!g_entries)
            g_entries = guest::SystemAlloc(4 * 8);
        if (!g_entries)
        {
            guest::StoreU32(record + 32, 0);
            return;
        }
        const uint32_t entry = g_entries + 8 * slot;
        if (loaded != entry)
        {
            StoreU16(entry, 0xFFFF);
            StoreU16(entry + 2, 0xFFFF);
            StoreU16(entry + 4, LoadU16(loaded + 4));
            StoreU16(entry + 6, LoadU16(loaded + 6));
            guest::StoreU32(record + 32, entry);
        }
    }

    // The swimsuits chosen, by pick: (side, pick within it) as character select confirmed them, with the pick's character
    // and model. Main thread.
    struct Pick
    {
        uint8_t character = 0, model = 0;
        Wearer wearer;
    };
    std::map<std::pair<uint32_t, uint32_t>, Pick> g_picks;
    // The menu screen (its number, netplay::MenuFrame) of the character select visit the picks were made in, and whether
    // a fight was set up since. The picks are for the fights started from it until the game leaves the mode (the title
    // or mode select comes: not the attract sequence's fights, nor another mode's), and a later visit takes them up
    // again only if it came back from stage select: no fight since, and no other screen between.
    uint32_t g_picksScreen = ~0u;
    bool g_fightSince = false;
    // Menu screens (menus.cpp): the title, the front end's 0, its 4 and its 5.
    constexpr uint32_t kTitle = 0x100, kModeSelect = 0x300, kCharacterSelectScreen = 0x304, kStageSelectScreen = 0x305;

    // Whether the game left the mode between two menu screens, by their numbers: the title or mode select came between
    // (or they're too far apart to tell).
    bool LeftSince(uint32_t from, uint32_t to)
    {
        for (uint32_t number = from + 1; number < to; number++)
        {
            const auto screen = netplay::MenuScreenId(number);
            if (!screen || *screen == kTitle || *screen == kModeSelect)
                return true;
        }
        return false;
    }

    // Whether character select came back from stage select between two of its visits, by their menu screens' numbers:
    // every screen between them was stage select (B there). Any other screen between, such as Versus's entry or menu (B
    // from character select, then A), enters character select afresh (review r8b, L2), and so does a gap too long to
    // tell.
    bool BackFromStageSelect(uint32_t from, uint32_t to)
    {
        for (uint32_t number = from + 1; number < to; number++)
        {
            const auto screen = netplay::MenuScreenId(number);
            if (!screen || *screen != kStageSelectScreen)
                return false;
        }
        return true;
    }

    // The picks, if they're for a fight being set up now (on the main thread).
    bool PicksCurrent()
    {
        return g_picksScreen != ~0u && !LeftSince(g_picksScreen, netplay::MenuScreens());
    }

    // Each player's preview panel as its list last had it (sub_825261B8: a tag partner's is side + 2), or 4.
    uint32_t g_listPanel[4] = { 4, 4, 4, 4 };

    // A visit of character select, by its menu screen's number: a new one has nothing chosen and nothing previewed,
    // unless it takes up the same choosing again (back from stage select: no fight since, and no other screen between),
    // where the picks still confirmed stay. Taken up by the costume lists and at each frame boundary on character select, since a
    // visit where every pick is RANDOM never opens a list (the grid's handler confirms it: sub_82524D78), and the picks
    // of the visit before would dress the fighters a draw gave their characters and models.
    void Visit(uint32_t number)
    {
        if (number == g_picksScreen)
            return;
        const bool kept = g_picksScreen != ~0u && !g_fightSince && BackFromStageSelect(g_picksScreen, number);
        if (!kept)
        {
            if (!g_picks.empty())
                LOG_INFO("Swimsuits: character select (menu screen %u): the %zu swimsuits picked before put aside", number, g_picks.size());
            g_picks.clear();
            for (Previewed& w : g_preview)
                w = {};
            for (uint32_t& panel : g_listPanel)
                panel = 4;
        }
        g_picksScreen = number;
        g_fightSince = false;
    }

    // The select record whose list's preview is on a panel, or 0.
    uint32_t RecordOn(uint32_t panel)
    {
        for (uint32_t player = 0; player < 4; player++)
            if (g_listPanel[player] == panel && LoadU8(kSelectActive + player))
                return kSelectPlayers + kSelectPlayerSize * player;
        return 0;
    }

    // Places a panel's preview again (its camera and pose: sub_8252BB30, as the game does when a request finds the model
    // loaded), if it's shown and loaded; a preview still loading is placed as its load ends.
    void Replace(PPCContext& ctx, uint8_t* base, uint32_t panel)
    {
        if (panel > 3)
            return;
        const uint32_t display = kDisplays + kDisplaySize * panel, preview = kPreviews + 8 * panel;
        if (LoadU8(display + 12) && !LoadU8(preview + 6) && LoadU8(preview + 5) == 2)
            Call(ctx, base, sub_8252BB30, { display, panel });
    }

    // The carrier (kas02) a character's costume is, or empty if it isn't one.
    std::string CostumeAt(PPCContext& ctx, uint8_t* base, uint8_t character, uint8_t costume)
    {
        return CarrierOfModel(character, Call(ctx, base, sub_82526B78, { character, costume, 0 }));
    }

    // Which of the nine girls (kas) a character is, or empty: the one whose carrier is her costume of its number. Found
    // once a character.
    const std::string& GirlOf(PPCContext& ctx, uint8_t* base, uint8_t character)
    {
        static std::array<std::string, 25> girls;
        static std::array<bool, 25> found{};
        static const std::string none;
        if (character > 24)
            return none;
        if (!found[character])
        {
            found[character] = true;
            for (const swimsuits::Girl& g : swimsuits::Girls())
            {
                const swimsuits::Carrier carrier = swimsuits::CarrierOf(g.prefix);
                if (carrier.number > 0 && CostumeAt(ctx, base, character, uint8_t(carrier.number - 1)) == carrier.costume)
                    girls[character] = g.prefix;
            }
        }
        return girls[character];
    }

    // Selects a costume in a player's list as up and down do (sub_825265E0, without its wrapping, so that a costume not
    // unlocked can be the carrier): the character's costume cursor, the highlighted costume, the pick's costume and the
    // panel's model.
    void SelectCostume(PPCContext& ctx, uint8_t* base, uint32_t record, uint8_t costume)
    {
        const uint8_t character = LoadU8(record + 29);
        StoreU8(record + 112 + character, costume);
        guest::StoreU32(record + 44, costume);
        StoreU8(record + 52 + std::min<uint32_t>(guest::LoadU32(record + 32), 14), costume);
        const uint32_t model = Call(ctx, base, sub_82526B78, { character, costume, 0 });
        Call(ctx, base, sub_82521230, { guest::LoadU32(record + 40) % 2, guest::LoadU32(record + 48), character, model });
    }

    // The loader slot of a player's list's preview, or 4.
    uint32_t PreviewSlot(PPCContext& ctx, uint8_t* base, uint32_t record)
    {
        const uint32_t preview = Call(ctx, base, sub_825261B8, { record });
        const uint32_t slot = preview <= 3 ? LoadU8(kPreviews + 8 * preview) : 4;
        return slot < 4 ? slot : 4;
    }

    // Has the preview of a player's list load its costume again (the loader's request decides the carrier's wearer and
    // whether its body must be read again: sub_823FE870 below).
    void Reload(PPCContext& ctx, uint8_t* base, uint32_t record)
    {
        const uint32_t preview = Call(ctx, base, sub_825261B8, { record });
        if (preview <= 3)
            StoreU8(kPreviews + 8 * preview + 5, 0);
        Call(ctx, base, sub_82526CF0, { record, 0 });
    }

    // Gets a swimsuit ready for a carrier (converted off the game's thread, or kept from before): a load of the carrier
    // that chooses it waits for it on the read thread. False if it can't be (an earlier try failed).
    bool Prepare(const std::string& carrier, const std::string& entry)
    {
        std::string problem;
        const auto start = std::chrono::steady_clock::now();
        if (!swimsuits::Prepare(carrier, entry, problem))
        {
            LOG_WARN("Swimsuits: %s can't wear %s: %s", carrier.c_str(), entry.c_str(), problem.c_str());
            return false;
        }
        // (On the game's thread: the time is the frame's.)
        LOG_INFO("Swimsuits: %s in %s asked for (%.2f ms on the game's thread)", carrier.c_str(), entry.c_str(),
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        return true;
    }

    // The preview of a player's menu shows a swimsuit (or with an empty entry, none): got ready, and the preview loaded
    // again. False if it can't be got ready.
    bool Preview(PPCContext& ctx, uint8_t* base, uint32_t record, const std::string& carrier, const std::string& entry)
    {
        const uint32_t slot = PreviewSlot(ctx, base, record);
        if (!entry.empty() && !Prepare(carrier, entry))
            return false;
        if (slot < 4)
            g_preview[slot] = { entry.empty() ? Wearer{} : Wearer{ carrier, entry }, guest::LoadU32(record + 48) };
        Reload(ctx, base, record);
        return true;
    }

    // --- the menu -----------------------------------------------------------------------------------------------------

    // Each girl's last swimsuit chosen (kas, wertwo.afs:26), from settings.ini's [swimsuits] as the game first needs it.
    std::map<std::string, std::string>& Chosen()
    {
        static std::map<std::string, std::string>* chosen = nullptr;
        if (!chosen)
        {
            chosen = new std::map<std::string, std::string>;
            for (const auto& [key, entry] : settings::GetSwimsuits().choices)
                for (const swimsuits::Girl& g : swimsuits::Girls())
                    if (key == g.prefix)
                        (*chosen)[key] = entry;
        }
        return *chosen;
    }

    // Whether a girl's carrier is the other side's (TakenFor).
    enum class Taken
    {
        kNo,
        kOtherSide,
    };

    // A player's menu: the swimsuits that fit the girl, in tabs by whose design they are (hers first, then the others in
    // DOA4's order of the girls, then any whose designer isn't known), each tab in the wear archives' order (a design's
    // variants side by side).
    struct Picker
    {
        bool open = false;
        uint32_t record = 0;
        uint64_t seen = 0; // the frame its list was last handled
        std::string girl;  // kas
        swimsuits::Carrier carrier;
        uint8_t character = 0;
        uint8_t listed = 0;  // the costume the list had as it opened, which B selects again
        std::string chosen;  // her last swimsuit chosen, marked
        Taken taken = Taken::kNo; // her carrier is another pick's: browsing only
        std::vector<const swimsuits::Swimsuit*> order; // the swimsuits, tab after tab (Fitting's, never changed once listed)
        struct Tab
        {
            std::string name;
            size_t first = 0, count = 0; // in order
        };
        std::vector<Tab> tabs;
        size_t at = 0;     // the highlighted, in order
        uint32_t rest = 0; // frames it has rested there
    };
    Picker g_pickers[4];
    std::vector<std::pair<std::string, std::string>> g_wanted; // the thumbnails last wanted
    // The frame a player's costume list of one of the nine girls last showed with her menu closed: the help bar's line
    // says that frame that left and right open it (sub_823B3598). Main thread.
    uint64_t g_barHint = ~0ull;

    // Who of the other side holds a girl's carrier, by character select's rule (sub_825267D0, which keeps the two sides
    // off one costume): the other side's picks confirmed in it, and the other side's records on the same cell of the grid
    // showing it (in its list, or the costume last shown for her). Each holds it in a swimsuit (a pick's chosen, an open
    // menu's highlighted; a menu that only browses holds nothing) or plain, as her own costume. The game's rule never
    // sees a swimsuits menu's record (the list's moves and the re-checks of a record's next pick run it on the record
    // moving, in its grid or list), and its confirm doesn't check the other side, so the menu keeps it itself: the other
    // side's plain carrier leaves her swimsuits to browse only, its swimsuits leave hers to choose but theirs.
    struct Holders
    {
        bool plain = false;
        std::set<std::string> swimsuits;
    };
    Holders HoldersOf(uint32_t record, uint8_t character, uint8_t costume, const std::string& carrier)
    {
        Holders h;
        const uint32_t other = (guest::LoadU32(record + 40) + 1) % 2;
        const auto chose = [&](uint32_t pick) {
            const auto it = g_picks.find({ other, pick });
            if (it != g_picks.end() && it->second.character == character && it->second.wearer.carrier == carrier)
                h.swimsuits.insert(it->second.wearer.swimsuit);
            else
                h.plain = true;
        };
        for (uint32_t pick = 0; pick < 15; pick++)
            if (LoadU8(kPickCharacters + 15 * other + pick) == character && LoadU8(kPickCostumes + 15 * other + pick) == costume)
                chose(pick);
        for (uint32_t player = 0; player < 4; player++)
        {
            const uint32_t r = kSelectPlayers + kSelectPlayerSize * player;
            if (r == record || !LoadU8(kSelectActive + player) || guest::LoadU32(r + 40) % 2 != other || LoadU8(r + 28) != LoadU8(record + 28) ||
                LoadU8(r + 29) != character || LoadU8(r + 112 + character) != costume)
                continue;
            const Picker& p = g_pickers[player];
            if (p.open && p.record == r && p.carrier.costume == carrier)
            {
                if (p.taken == Taken::kNo)
                    h.swimsuits.insert(p.order[p.at]->entry);
            }
            else if (guest::LoadU32(r) != 3) // (a record that has confirmed its picks holds them as picks, above)
                h.plain = true;
        }
        return h;
    }

    // Whether a girl's carrier is taken for a player's record (her swimsuits then browsing only): by the other side, as
    // her own costume (HoldersOf). The other side's swimsuits leave hers to choose but theirs (Milestone 6); her own
    // side's picks share her carrier freely, each fighter's load getting its own pick's swimsuit.
    Taken TakenFor(uint32_t record, uint8_t character, uint8_t costume, const std::string& carrier)
    {
        return HoldersOf(record, character, costume, carrier).plain ? Taken::kOtherSide : Taken::kNo;
    }

    // Whether another player is choosing too (another record in the grid, a costume list or done), so that each menu
    // takes its player's half. (Sparring's one player picks both sides, one at a time.)
    bool Shared(const Picker& p)
    {
        for (uint32_t player = 0; player < 4; player++)
        {
            const uint32_t record = kSelectPlayers + kSelectPlayerSize * player;
            const uint32_t state = guest::LoadU32(record);
            if (record != p.record && (g_pickers[player].open || state == 1 || state == kCostumeList || state == 3))
                return true;
        }
        return false;
    }

    size_t TabOf(const Picker& p, size_t at)
    {
        for (size_t t = 0; t < p.tabs.size(); t++)
            if (at >= p.tabs[t].first && at < p.tabs[t].first + p.tabs[t].count)
                return t;
        return 0;
    }

    // The frame the notice that the swimsuits can't be listed last showed (Open), so that it shows once in its 5 s.
    uint64_t g_unlistedNotice = 0;

    // Opens a player's menu on the girl's last swimsuit (or her first own), selecting her carrier so that the preview shows
    // it on her; false if her swimsuits aren't listed yet, or can't be (then a notice says so: the help bar still offers
    // DOAX2 Costumes, and the player is told why nothing opens).
    bool Open(PPCContext& ctx, uint8_t* base, Picker& p, uint32_t record, const std::string& girl)
    {
        const swimsuits::Carrier carrier = swimsuits::CarrierOf(girl);
        const std::vector<swimsuits::Swimsuit>& fitting = swimsuits::Fitting(carrier.costume);
        if (fitting.empty())
        {
            const std::string problem = swimsuits::ListingProblem();
            if (problem.empty())
                LOG_INFO("Swimsuits: the swimsuits that fit %s aren't listed yet", girl.c_str());
            else if (const uint64_t frame = netplay::Frame(); !g_unlistedNotice || frame >= g_unlistedNotice + 300)
            {
                g_unlistedNotice = frame;
                LOG_WARN("Swimsuits: no swimsuits to show for %s: they couldn't be listed (%s)", girl.c_str(), problem.c_str());
                ui::notices::Notice notice;
                notice.heading = "DOAX2 Costumes";
                notice.text = "Couldn't read swimsuits from the DOAX2 disc image";
                ui::notices::Show(std::move(notice));
            }
            return false;
        }
        p = Picker{};
        p.record = record;
        p.girl = girl;
        p.carrier = carrier;
        p.character = LoadU8(record + 29);
        p.listed = LoadU8(record + 112 + p.character);
        const auto chosen = Chosen().find(girl);
        p.chosen = chosen == Chosen().end() ? std::string() : chosen->second;
        std::vector<std::pair<std::string, std::string>> designers = { { girl, "" } };
        for (const swimsuits::Girl& g : swimsuits::Girls())
        {
            if (girl == g.prefix)
                designers[0].second = g.name;
            else
                designers.emplace_back(g.prefix, g.name);
        }
        designers.emplace_back("", "Others");
        for (const auto& [prefix, name] : designers)
        {
            Picker::Tab tab{ name, p.order.size(), 0 };
            for (const swimsuits::Swimsuit& s : fitting)
            {
                const bool known = std::any_of(designers.begin(), designers.end() - 1, [&](const auto& d) { return d.first == s.designer; });
                if (prefix.empty() ? !known : s.designer == prefix)
                {
                    p.order.push_back(&s);
                    if (s.entry == p.chosen)
                        p.at = p.order.size() - 1;
                }
            }
            tab.count = p.order.size() - tab.first;
            if (tab.count)
                p.tabs.push_back(std::move(tab));
        }
        if (p.order.empty())
            return false;
        p.open = true;
        p.taken = TakenFor(record, p.character, uint8_t(carrier.number - 1), carrier.costume);
        if (p.taken == Taken::kNo)
        {
            // The carrier selected, wearing the highlighted swimsuit at once.
            SelectCostume(ctx, base, record, uint8_t(carrier.number - 1));
            Preview(ctx, base, record, carrier.costume, p.order[p.at]->entry);
            p.rest = kRest;
        }
        return true;
    }

    void Close(Picker& p, uint32_t player)
    {
        p.open = false;
        ui::picker::Hide(player);
    }

    // Closes a menu whose list ended while it was open (the screen left): its preview's swimsuit no longer wanted (its
    // slot's next load of the carrier gets the disc's own model).
    void Abandon(Picker& p, uint32_t player)
    {
        for (Previewed& w : g_preview)
            if (w.wearer.carrier == p.carrier.costume)
                w = {};
        Close(p, player);
    }

    // Remembers the girl's swimsuit chosen, in settings.ini's [swimsuits] (with the launcher's option).
    void Remember(const std::string& girl, const std::string& entry)
    {
        Chosen()[girl] = entry;
        std::vector<std::pair<std::string, std::string>> choices;
        std::vector<std::string> girls; // the names the game owns in [swimsuits]
        for (const swimsuits::Girl& g : swimsuits::Girls())
        {
            girls.push_back(g.prefix);
            if (const auto it = Chosen().find(g.prefix); it != Chosen().end())
                choices.emplace_back(g.prefix, it->second);
        }
        if (settings::GetSwimsuits().on)
        {
            settings::SetSwimsuitChoices(choices, girls);
            settings::Save();
        }
    }

    // The menu's input, while it's open, in place of the costume list's (`screen`: the list's handler's r4, which its
    // confirm takes).
    void HandlePicker(PPCContext& ctx, uint8_t* base, Picker& p, uint32_t player, uint64_t screen)
    {
        const uint32_t input = guest::LoadU32(p.record + 24);
        const uint32_t pressed = input ? guest::LoadU32(kPads + kPadSize * LoadU8(input) + 8) : 0;
        const size_t count = p.order.size();
        const int step = input ? int32_t(Call(ctx, base, sub_825372E0, { input })) : 0;
        if (pressed & (kButtonB | kButtonBack))
        {
            // Back to the list, on the costume it had (the carrier in its own model, if that's it).
            if (p.taken == Taken::kNo)
            {
                SelectCostume(ctx, base, p.record, p.listed);
                Preview(ctx, base, p.record, p.carrier.costume, {});
            }
            PlaySound(ctx, base, kSoundBack);
            Close(p, player);
            return;
        }
        if (pressed & kButtonA)
        {
            // Browsing only, the other side's swimsuit on her, or one that can't be worn (its conversion failed: its pick
            // would give her the carrier's own model): not chosen.
            if (p.taken != Taken::kNo ||
                HoldersOf(p.record, p.character, uint8_t(p.carrier.number - 1), p.carrier.costume).swimsuits.count(p.order[p.at]->entry) ||
                swimsuits::Failed(p.carrier.costume, p.order[p.at]->entry))
            {
                PlaySound(ctx, base, kSoundBack);
                return;
            }
            // Chosen: worn on the carrier, which is confirmed as the player's costume, in its first color; the pick's
            // fighter wears it.
            const swimsuits::Swimsuit& s = *p.order[p.at];
            const Wearer wearer{ p.carrier.costume, s.entry };
            const uint32_t slot = PreviewSlot(ctx, base, p.record);
            if (slot < 4 && g_preview[slot].wearer != wearer)
                Preview(ctx, base, p.record, p.carrier.costume, s.entry); // A before the highlight rested
            Pick pick;
            pick.character = p.character;
            pick.model = uint8_t(Call(ctx, base, sub_82526B78, { p.character, uint32_t(p.carrier.number - 1), 0 }));
            pick.wearer = wearer;
            g_picks[{ guest::LoadU32(p.record + 40) % 2, guest::LoadU32(p.record + 48) }] = pick;
            Close(p, player);
            Remember(p.girl, s.entry);
            LOG_INFO("Swimsuits: player %u chose %s \"%s\" for %s (on %s)", player + 1, s.entry.c_str(), s.name.c_str(), p.girl.c_str(),
                p.carrier.costume.c_str());
            Call(ctx, base, sub_82525848, { screen, p.record, 0 });
            // The confirm asks the preview for her costume again, as a chosen one's (sub_82526CF0(record, 1)), unless it
            // shows it already (stage 2). That request waits until the preview task gets to it: after the preview's load
            // under way, if any (a swimsuit still converting), and after the game has moved the record on. So it's
            // marked, to get the swimsuit (sub_823FE870).
            const uint32_t preview = kPreviews + 8 * slot;
            if (slot < 4 && g_preview[slot].wearer == wearer && LoadU8(preview + 4) && LoadU8(preview + 1) == pick.character &&
                LoadU8(preview + 2) == pick.model)
                g_preview[slot].confirmed = true;
            if (logging::TraceEnabled() && slot < 4)
            {
                const auto menu = netplay::MenuFrame();
                LOG_TRACE("Swimsuits: confirm at frame %llu (S%u.%u): slot %u, its preview %u/%u, waiting %u stage %u busy %u "
                          "chosen %u; the record state %u panel %u pick %u; %s",
                    (unsigned long long)netplay::Frame(), menu ? menu->first : 0, menu ? menu->second : 0, slot, LoadU8(preview + 1),
                    LoadU8(preview + 2), LoadU8(preview + 4), LoadU8(preview + 5), LoadU8(preview + 6),
                    LoadU8(kDisplays + kDisplaySize * slot + 11), guest::LoadU32(p.record), guest::LoadU32(p.record + 40),
                    guest::LoadU32(p.record + 48), g_preview[slot].confirmed ? "its request marked" : "no request marked");
            }
            PlaySound(ctx, base, kSoundChoose);
            return;
        }
        const size_t before = p.at;
        if (pressed & (kButtonLB | kButtonRB))
        {
            const size_t tab = TabOf(p, p.at), tabs = p.tabs.size();
            p.at = p.tabs[(pressed & kButtonRB) ? (tab + 1) % tabs : (tab + tabs - 1) % tabs].first;
        }
        else if (step)
            p.at = (p.at + (step > 0 ? 1 : count - 1)) % count;
        if (p.at != before)
        {
            p.rest = 0;
            PlaySound(ctx, base, kSoundMove);
        }
        // The preview follows the highlight once it rests.
        if (p.taken == Taken::kNo && ++p.rest == kRest)
            Preview(ctx, base, p.record, p.carrier.costume, p.order[p.at]->entry);
    }

    float PickerWidth(bool shared)
    {
        return shared ? (kPickerRight - kPickerLeft - kPickerGap) * 0.5f : kPickerRight - kPickerLeft;
    }

    // A player's menu's view: in the portrait grid's place, in its player's half when it shares the screen.
    ui::picker::View ViewOf(const Picker& p, bool shared)
    {
        ui::picker::View view;
        const bool right = shared && guest::LoadU32(p.record + 40) % 2 == 1;
        view.w = PickerWidth(shared);
        view.x = right ? kPickerRight - view.w : kPickerLeft;
        view.y = kPickerTop;
        view.h = kPickerHeight;
        view.tab = TabOf(p, p.at);
        for (const Picker::Tab& t : p.tabs)
            view.tabs.push_back({ t.name, uint32_t(t.count) });
        if (p.taken == Taken::kOtherSide)
            view.note = "Other player is using her swimsuit slot";
        else if (HoldersOf(p.record, p.character, uint8_t(p.carrier.number - 1), p.carrier.costume).swimsuits.count(p.order[p.at]->entry))
            view.note = "In use by the other player";
        else if (swimsuits::Failed(p.carrier.costume, p.order[p.at]->entry))
            view.note = "Unavailable (conversion failed)";
        const Picker::Tab& t = p.tabs[view.tab];
        view.highlight = p.at - t.first;
        for (size_t i = 0; i < t.count; i++)
        {
            const swimsuits::Swimsuit& s = *p.order[t.first + i];
            ui::picker::Tile tile;
            tile.name = s.name.empty() ? s.code : s.name;
            tile.picture = swimsuits::GetThumbnail(p.girl, s.entry);
            tile.missing = !tile.picture && swimsuits::ThumbnailFailed(p.girl, s.entry);
            tile.marked = s.entry == p.chosen;
            tile.unavailable = swimsuits::Failed(p.carrier.costume, s.entry); // a conversion that failed (Prepare's)
            view.tiles.push_back(std::move(tile));
        }
        return view;
    }

    // Shows a player's menu this frame, and asks for the thumbnails the menus open want: each one's row first, then the
    // rest of each one's tab, then the rest of their swimsuits.
    void ShowPicker(uint32_t player, float fade)
    {
        ui::picker::Show(player, ViewOf(g_pickers[player], Shared(g_pickers[player])), fade);

        std::vector<std::pair<std::string, std::string>> wanted;
        std::set<std::pair<std::string, std::string>> listed;
        const auto want = [&](const Picker& p, size_t at) {
            std::pair<std::string, std::string> w{ p.girl, p.order[at]->entry };
            if (listed.insert(w).second)
                wanted.push_back(std::move(w));
        };
        for (int pass = 0; pass < 3; pass++)
            for (const Picker& p : g_pickers)
            {
                if (!p.open)
                    continue;
                const Picker::Tab& t = p.tabs[TabOf(p, p.at)];
                const size_t columns = ui::picker::Columns(PickerWidth(Shared(p)), kPickerHeight);
                const size_t first = t.first + ui::picker::First(t.count, p.at - t.first, columns);
                const size_t from = pass == 0 ? first : pass == 1 ? t.first : 0;
                const size_t to = pass == 0 ? std::min(first + columns, t.first + t.count) : pass == 1 ? t.first + t.count : p.order.size();
                for (size_t at = from; at < to; at++)
                    want(p, at);
            }
        if (wanted != g_wanted)
        {
            g_wanted = wanted;
            swimsuits::WantThumbnails(std::move(wanted));
        }
    }
}

// At each frame boundary (main_loop.cpp): on character select, a new visit is taken up (Visit); and once the picks are
// over (the title or mode select came since the character select they were made in, or none were), a loader slot whose
// body was last read in a swimsuit is put aside: its wanted wearer and served swimsuit cleared, and if it's idle and
// still holds that carrier, the (character, model) it was asked for and holds cleared and its body to be read again
// (ForceBody), so that nothing takes it by its content without a request: the attract sequence's event VM shares any
// slot that holds its fighter's model (sub_823FEF10, sub_823FEFD8, as Story's preloads and cutscenes do), and a fight's
// assignment claims one without a read. Without it,
// a girl in her carrier in the attract sequence wore the swimsuit last picked for her (analysis/doax2_swimsuits.md,
// Milestone 6, the checks after it).
void game::UpdateSwimsuits()
{
    if (!Active())
        return;
    // A new visit of character select, whether or not its costume lists open.
    if (const auto menu = netplay::MenuFrame(); menu && netplay::MenuScreenId(menu->first) == kCharacterSelectScreen)
        Visit(menu->first);
    if (PicksCurrent())
        return;
    for (uint32_t slot = 0; slot < 4; slot++)
    {
        Wearer served;
        {
            std::lock_guard lock(g_wear);
            if (!g_slotWanted[slot].swimsuit.empty())
                g_slotWanted[slot] = {};
            if (g_slotServed[slot].swimsuit.empty())
                continue;
            served = std::exchange(g_slotServed[slot], {});
        }
        const uint32_t record = kSlots + kSlotSize * slot;
        if (LoadU8(record) != 0xFF || CarrierOfModel(LoadU8(record + 5), LoadU8(record + 6)) != served.carrier)
            continue; // a load under way (its reads still to come get the disc's own model) or another model since
        ForceBody(slot, true);
        StoreU8(record + 4, 0xFF);
        StoreU8(record + 5, 0xFF);
        StoreU8(record + 6, 0xFF);
        LOG_INFO("Swimsuits: slot %u: %s in %s put aside (the picks are over)", slot, served.carrier.c_str(), served.swimsuit.c_str());
    }
}

// Character select's costume list, a player's state 2, each frame (r3: the scene, r4: the screen, r5: the player's
// record): up and down move it, a button chooses the costume's color. With the swimsuits on, left or right on one of the
// nine girls opens the swimsuits menu, which then has the player's input in the list's place until it closes.
PPC_FUNC(sub_82525200)
{
    if (!Active())
    {
        __imp__sub_82525200(ctx, base);
        return;
    }
    const uint64_t screen = ctx.r4.u64;
    const uint32_t record = ctx.r5.u32;
    const uint32_t player = (record - kSelectPlayers) / kSelectPlayerSize % 4;
    Picker& picker = g_pickers[player];
    // A menu left open by a list that stopped being handled (the screen ended) is closed.
    const uint64_t frame = netplay::Frame();
    if (picker.open && (picker.record != record || picker.seen + 2 < frame))
        Abandon(picker, player);
    picker.seen = frame;
    if (picker.open)
    {
        g_listPanel[player] = PreviewSlot(ctx, base, record);
        HandlePicker(ctx, base, picker, player, screen);
        return;
    }
    // A new visit of character select (Visit).
    if (const auto menu = netplay::MenuFrame())
        Visit(menu->first);
    // This pick is being chosen again: whatever it chose before is no longer its.
    g_picks.erase({ guest::LoadU32(record + 40) % 2, guest::LoadU32(record + 48) });
    const uint32_t costume = guest::LoadU32(record + 44);
    __imp__sub_82525200(ctx, base);
    const uint32_t saved = ctx.r3.u32;
    g_listPanel[player] = PreviewSlot(ctx, base, record);
    const uint32_t input = guest::LoadU32(record + 24);
    if (guest::LoadU32(record) != kCostumeList || guest::LoadU32(record + 44) != costume || !input)
    {
        ctx.r3.u64 = saved;
        return; // left the list, or moved it (a diagonal: the list first)
    }
    const uint8_t character = LoadU8(record + 29);
    const std::string& girl = GirlOf(ctx, base, character);
    if (!girl.empty())
    {
        // Her carrier shown from the list (not from the menu) is her own costume: its own model, if its preview's slot
        // holds a swimsuit (a choice backed out of, or a teammate's).
        const swimsuits::Carrier carrier = swimsuits::CarrierOf(girl);
        const uint8_t index = uint8_t(carrier.number - 1);
        const uint32_t slot = PreviewSlot(ctx, base, record);
        if (LoadU8(record + 112 + character) == index)
        {
            // Her carrier shown from the list while the other side holds it (her list taken up again: back from stage
            // select, or from a pick confirmed, which no move brought there): moved off it by the game's own re-check
            // (sub_825265E0 with no step, which skips a costume the other side holds), as the list does after a move.
            const Holders others = HoldersOf(record, character, index, carrier.costume);
            if ((others.plain || !others.swimsuits.empty()) && Call(ctx, base, sub_825265E0, { record, 0 }) == 1)
            {
                PlaySound(ctx, base, kSoundMove);
                Call(ctx, base, sub_82526CF0, { record, 0 });
                guest::StoreU32(record + 20, 0);
                guest::StoreU32(record + 44, LoadU8(record + 112 + character));
                ctx.r3.u64 = saved;
                return;
            }
        }
        if (LoadU8(record + 112 + character) == index && slot < 4 && !ServedIn(slot, carrier.costume).empty() &&
            g_takenOff[slot] + 60 < frame)
        {
            LOG_TRACE("Swimsuits: slot %u: her carrier shown from the list in %s at frame %llu: taken off", slot,
                ServedIn(slot, carrier.costume).c_str(), (unsigned long long)frame);
            g_preview[slot] = {};
            g_takenOff[slot] = frame; // (once a second at most, while the load that takes it off starts)
            if (index >= LoadU8(kCostumeCounts + 25 * LoadU8(record + 8) + character))
                SelectCostume(ctx, base, record, 0); // not unlocked: the list's first costume instead
            Reload(ctx, base, record);
        }
        else if (Call(ctx, base, sub_825372E0, { input }) && Open(ctx, base, picker, record, girl))
        {
            picker.seen = frame;
            Replace(ctx, base, guest::LoadU32(record + 40));
            PlaySound(ctx, base, kSoundMove);
        }
    }
    ctx.r3.u64 = saved;
}

// A preview's camera and pose, as it's placed (r3: its display record, +11 0 for a browsed costume, 1 for a chosen one, +13
// the character; r4: its panel): a browsed costume's is a close-up of the face, a chosen one's the upper body, posed. With
// the swimsuits on, a player's swimsuits menu frames its preview as a chosen costume's, so that the swimsuit shows.
PPC_FUNC(sub_8252BED8)
{
    const uint32_t display = ctx.r3.u32, panel = ctx.r4.u32;
    if (!Active() || LoadU8(display + 11) != 0)
    {
        __imp__sub_8252BED8(ctx, base);
        return;
    }
    bool menu = false;
    for (const Picker& p : g_pickers)
        menu = menu || (p.open && p.taken == Taken::kNo && guest::LoadU32(p.record) == kCostumeList && guest::LoadU32(p.record + 40) == panel);
    if (!menu)
    {
        __imp__sub_8252BED8(ctx, base);
        return;
    }
    StoreU8(display + 11, 1);
    __imp__sub_8252BED8(ctx, base);
    StoreU8(display + 11, 0);
}

// The costume list's draw, each frame while it shows (r3: its animation object, +16 its fade; r4: the player's record),
// in 1280x720: a row a costume, at the panel's x and from y 131, 25 apart. Returns 1. With the swimsuits on, the open
// menus are shown (each renewed only while its list is drawn), and while the list of one of the nine girls shows with
// her menu closed, the help bar says that left and right open it (sub_823B3598, below, drawn after the lists).
PPC_FUNC(sub_82528190)
{
    if (!Active())
    {
        __imp__sub_82528190(ctx, base);
        return;
    }
    const uint32_t object = ctx.r3.u32, record = ctx.r4.u32;
    __imp__sub_82528190(ctx, base);
    const uint32_t result = ctx.r3.u32;
    const uint32_t player = (record - kSelectPlayers) / kSelectPlayerSize % 4;
    const float fade = LoadF32(object + 16);
    Picker& picker = g_pickers[player];
    if (picker.open && (picker.record != record || picker.seen + 2 < netplay::Frame()))
        Abandon(picker, player); // its list no longer handled: the screen is ending
    if (picker.open)
    {
        ShowPicker(player, std::clamp(fade, 0.0f, 1.0f));
        ctx.r3.u64 = result;
        return;
    }
    if (guest::LoadU32(record) == kCostumeList && !GirlOf(ctx, base, LoadU8(record + 29)).empty()) // not as the list fades out after a choice
        g_barHint = netplay::Frame();
    ctx.r3.u64 = result;
}

// The help bar's buttons line, each frame (from the bar's draw, sub_823B3598, in help_bar.cpp; r3: the bar's UI object,
// UI id 20): drawn at the end of the UI frame, after the screen's draw (the costume lists', above). With the
// swimsuits on, while a player's costume list of one of the nine girls shows with her menu closed (in any of character
// select's layouts; with two players, either's), the line has "⇐ ⇒   DOAX2 Costumes" in front, for this draw only: left
// and right as the game writes them in its own prompts ("@X + ⇐ ⇒"), and the line's own spaces, so that the label is as
// far from (A) as Select is from (B). Where the line is longer than that leaves room for (some languages' labels are),
// within kLogoRoom of the logo, "DOAX2" alone. Returns false, having done nothing, everywhere else.
bool game::DrawSwimsuitsBarHint(PPCContext& ctx, uint8_t* base)
{
    if (g_barHint != netplay::Frame() || !Active() || int8_t(LoadU8(kScreen)) != kCharacterSelect || guest::LoadU32(kBarType) != 0)
        return false;
    const uint64_t bar = ctx.r3.u64;
    uint8_t saved[2 * kBarLineLength];
    std::memcpy(saved, guest::ToHost(kBarLine), sizeof(saved));
    std::u16string line;
    for (uint32_t i = 0; i < kBarLineLength - 1; i++)
    {
        if (const uint16_t c = LoadU16(kBarLine + 2 * i))
            line += char16_t(c);
        else
            break;
    }
    const auto write = [&](const char16_t* hint) {
        std::u16string text = hint + line;
        text.resize(std::min<size_t>(text.size(), kBarLineLength - 1));
        guest::BeforeHostWrite(kBarLine, sizeof(saved));
        for (size_t i = 0; i <= text.size(); i++)
            StoreU16(kBarLine + 2 * uint32_t(i), i < text.size() ? uint16_t(text[i]) : 0);
    };
    write(u"\u21D0 \u21D2   DOAX2 Costumes      ");
    const float left = BarLineLeft(ctx, base);
    const bool shorter = left < kLogoRight + kLogoRoom;
    if (static int last = -1; int(shorter) != last)
    {
        last = int(shorter);
        LOG_TRACE("Swimsuits: the help bar's line with the hint begins at x %.1f: %s", left, shorter ? "DOAX2 alone" : "DOAX2 Costumes");
    }
    if (shorter)
        write(u"\u21D0 \u21D2   DOAX2      ");
    ctx.r3.u64 = bar;
    __imp__sub_823B3598(ctx, base);
    guest::BeforeHostWrite(kBarLine, sizeof(saved));
    std::memcpy(guest::ToHost(kBarLine), saved, sizeof(saved));
    return true;
}

// The model loader's request for a slot (r3: the slot, r4: the character, r5: the model): returns at once if the slot
// has (or is loading) it. With the swimsuits on, a request for a carrier decides the wearer the slot's next load of it
// gets: the preview task's, the swimsuit its player's menu shows on that slot's preview; anything else (a computer
// opponent, a preload, a cutscene), the disc's own model, unless the fight's assignment (sub_823E4748 below) decides
// otherwise after it. Where the slot holds the carrier in another wearer, its body is read again past the loader's
// checks. The preview task (sub_8252B248) serves its four previews' requests one at a time, each once the load before
// it has ended, so a preview asked for again while its load waits for a conversion makes its one request after it.
PPC_FUNC(sub_823FE870)
{
    const uint32_t slot = ctx.r3.u32;
    if (!Active() || slot >= 4)
    {
        __imp__sub_823FE870(ctx, base);
        return;
    }
    ServeBySlots();
    const bool confirmed = std::exchange(g_preview[slot].confirmed, false); // any request on the slot ends it
    const uint8_t character = uint8_t(ctx.r4.u32), model = uint8_t(ctx.r5.u32);
    const std::string carrier = CarrierOfModel(character, model);
    const uint32_t preview = kPreviews + 8 * slot, record = RecordOn(slot);
    const std::string served = carrier.empty() ? std::string() : ServedIn(slot, carrier);
    Wearer wanted;
    bool forced = false;
    if (!carrier.empty())
    {
        // The preview of panel `slot` (whose loader slot is its panel), for the pick its player is choosing or has chosen;
        // or the one request a confirm marked (HandlePicker), as long as the game still frames the preview as the chosen
        // costume's (its display record's +11, which the confirm's request sets and any browsing request clears) and no
        // record on the panel is choosing another pick. It comes once the game has moved the record on: to the grid for
        // the next pick (Sparring's COM, Tag's partner, Team's next member), or to that pick's list, on another panel
        // (Sparring, Tag: no record left on this one) or this one (Team: another pick, +48, whose views get her own model).
        const uint32_t state = record ? guest::LoadU32(record) : 0;
        const bool samePick = record && guest::LoadU32(record + 48) == g_preview[slot].pick;
        const bool chosen = confirmed && LoadU8(kDisplays + kDisplaySize * slot + 11) == 1 && (!record || samePick);
        const bool previewing = guest::LoadU32(kPreviewGuard) != 0 && LoadU8(preview + 1) == character && LoadU8(preview + 2) == model &&
                                (chosen || (samePick && (state == kCostumeList || state == 3)));
        wanted = previewing && g_preview[slot].wearer.carrier == carrier ? g_preview[slot].wearer : Wearer{ carrier, "" };
        if (served != wanted.swimsuit && KeepsBody(slot, character, model, carrier))
        {
            ForceBody(slot, true);
            forced = true;
        }
    }
    Want(slot, wanted);
    const bool trace = logging::TraceEnabled();
    const uint32_t slotRecord = kSlots + kSlotSize * slot, caller = uint32_t(ctx.lr);
    const uint64_t asked = trace ? guest::LoadU32(slotRecord) | uint64_t(guest::LoadU32(slotRecord + 4)) << 32 : 0;
    __imp__sub_823FE870(ctx, base);
    if (trace)
    {
        // The request (TRACE): who asked (the caller's return address; 8252B408 the preview task), the preview record of
        // the slot's panel (+1 the character, +2 the model, +4 a request waiting, +5 the stage, +6 busy) and the record
        // on its panel, what the menu showed there (its pick, and whether a confirm marked the request), the wearer
        // wanted, and whether the game's request returned at once (the slot's record unchanged by it).
        const uint64_t after = guest::LoadU32(slotRecord) | uint64_t(guest::LoadU32(slotRecord + 4)) << 32;
        const auto menu = netplay::MenuFrame();
        const Previewed& shown = g_preview[slot];
        LOG_TRACE("Swimsuits: request at frame %llu (S%u.%u) from %08X: slot %u, character %u model %u (%s); preview %u/%u, "
                  "waiting %u stage %u busy %u chosen %u; record %s state %u panel %u pick %u; menu's %s for pick %u%s; served %s; "
                  "wants %s%s; the game's request %s",
            (unsigned long long)netplay::Frame(), menu ? menu->first : 0, menu ? menu->second : 0, caller, slot, character, model,
            carrier.empty() ? "-" : carrier.c_str(), LoadU8(preview + 1), LoadU8(preview + 2), LoadU8(preview + 4), LoadU8(preview + 5),
            LoadU8(preview + 6), LoadU8(kDisplays + kDisplaySize * slot + 11),
            record ? std::to_string((record - kSelectPlayers) / kSelectPlayerSize).c_str() : "none",
            record ? guest::LoadU32(record) : 0, record ? guest::LoadU32(record + 40) : 0, record ? guest::LoadU32(record + 48) : 0,
            shown.wearer.swimsuit.empty() ? "none" : shown.wearer.swimsuit.c_str(), shown.pick, confirmed ? ", confirmed" : "",
            carrier.empty() ? "-" : served.empty() ? "its own" : served.c_str(),
            carrier.empty() ? "-" : wanted.swimsuit.empty() ? "its own" : wanted.swimsuit.c_str(), forced ? ", its body read again" : "",
            after == asked ? "returned at once" : "asked for it");
    }
}

// The fight's assignment of loader slots to its fighters, from every mode's setup and round-start re-setup
// (sub_823E45F8): pass 1 claims for each fighter of the load list (0x830AD08C, 12 bytes an entry: +0 the character, +1
// the model, +3 assigned, +6 the side, +8 the fighter record, 0x830AD108 + 77 x side + 5 x member, whose +3 is its slot)
// the first unclaimed slot holding its (character, model), pass 2 requests one for the others. With the swimsuits on,
// after it each claimed slot's carrier gets the wearer its fighter's own pick chose (by side and member; in Story, Time
// Attack and Survival, the one human's pick, by character and model, since events cast the human on either side), and
// the disc's own model for anyone else; slots not claimed want nothing. Where a slot holds the carrier in another
// wearer, its body is read again.
PPC_FUNC(sub_823E4748)
{
    __imp__sub_823E4748(ctx, base);
    if (!Active())
        return;
    ServeBySlots();
    const uint64_t result = ctx.r3.u64;
    const uint8_t mode = LoadU8(kGameMode);
    const bool alone = mode == 3 || mode == 4 || mode == 6;
    if (!PicksCurrent())
        g_picks.clear(); // made for fights before this one's (another mode's, or before the attract sequence)
    g_fightSince = true;
    // A fighter of the load list with a slot: its side and member, slot, character and model.
    struct Assigned
    {
        uint32_t side = 0, member = 0;
        uint8_t slot = 0, character = 0, model = 0;
    };
    const auto assigned = [](uint32_t i) -> std::optional<Assigned> {
        const uint32_t entry = kLoadList + kLoadListSize * i;
        const uint8_t character = LoadU8(entry), model = LoadU8(entry + 1);
        const uint32_t fighter = guest::LoadU32(entry + 8);
        if (character == 0xFF || !LoadU8(entry + 3) || fighter < kFighters || fighter >= kFighters + 2 * kFighterSide)
            return std::nullopt;
        const uint32_t side = (fighter - kFighters) / kFighterSide, member = (fighter - kFighters - kFighterSide * side) / kFighterSize;
        const uint8_t slot = LoadU8(fighter + 3);
        if (slot >= 4)
            return std::nullopt;
        return Assigned{ side, member, slot, character, model };
    };
    // A pick dresses one fighter: the one at its own side and member, or in Story, Time Attack and Survival, where
    // nobody has it there (an event cast the human on the other side), the first with its character and model. The
    // game keeps computer fighters off the human's costume and color (sub_823E5C58, sub_823F4688), and a fighter that
    // had them anyway won't wear the human's swimsuit too.
    std::set<std::pair<uint32_t, uint32_t>> taken;
    for (uint32_t i = 0; i < 4; i++)
        if (const auto a = assigned(i))
            if (const auto pick = g_picks.find({ a->side, a->member }); pick != g_picks.end() && pick->second.character == a->character && pick->second.model == a->model)
                taken.insert(pick->first);
    bool claimed[4] = {};
    for (uint32_t i = 0; i < 4; i++)
    {
        const auto a = assigned(i);
        if (!a)
            continue;
        const uint32_t side = a->side, member = a->member;
        const uint8_t slot = a->slot, character = a->character, model = a->model;
        claimed[slot] = true;
        const std::string carrier = CarrierOfModel(character, model);
        if (carrier.empty())
        {
            Want(slot, {});
            continue;
        }
        Wearer wanted{ carrier, "" };
        if (const auto pick = g_picks.find({ side, member }); pick != g_picks.end() && pick->second.character == character && pick->second.model == model)
            wanted = pick->second.wearer;
        else if (alone)
            for (const auto& [key, pick] : g_picks)
                if (!taken.count(key) && pick.character == character && pick.model == model)
                {
                    wanted = pick.wearer;
                    taken.insert(key);
                    break;
                }
        if (!wanted.swimsuit.empty() && !Prepare(carrier, wanted.swimsuit))
            wanted.swimsuit.clear();
        Want(slot, wanted);
        const std::string served = ServedIn(slot, carrier);
        if (served != wanted.swimsuit && KeepsBody(slot, character, model, carrier))
        {
            const uint32_t record = kSlots + kSlotSize * slot;
            LOG_INFO("Swimsuits: slot %u, side %u member %u: %s read again in %s (it held %s)", slot, side, member, carrier.c_str(),
                wanted.swimsuit.empty() ? "its own model" : wanted.swimsuit.c_str(), served.empty() ? "its own model" : served.c_str());
            if (LoadU8(record) == 0xFF)
            {
                // Idle (claimed in pass 1): asked for again (the game's own request, past the hook above: the wearer
                // stays the one wanted), its body read.
                ForceBody(slot, true);
                Call(ctx, base, __imp__sub_823FE870, { slot, character, model, 0 });
            }
            else
                ForceBody(slot, false); // requested in pass 2: its state 0 reads the body
        }
        else if (!wanted.swimsuit.empty() || !served.empty())
            LOG_INFO("Swimsuits: slot %u, side %u member %u: %s in %s", slot, side, member, carrier.c_str(),
                wanted.swimsuit.empty() ? "its own model" : wanted.swimsuit.c_str());
    }
    for (uint32_t slot = 0; slot < 4; slot++)
        if (!claimed[slot])
            Want(slot, {});
    ctx.r3.u64 = result;
}

#endif
