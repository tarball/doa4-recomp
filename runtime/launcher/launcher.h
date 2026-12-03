#pragma once

// The launcher, "<GAME_PREFIX> Launcher.exe" (ANALYSIS.md, Phase 5, Packaging, The launcher): what a player starts. It
// runs from the release folder tools\package.ps1 makes, which holds the game's executable and the game's code,
// recompiled (<executable>_ppc.dll), but none of the game's data, and the version patches that play the game's other
// versions' discs (disc_image.h). It asks for the player's disc image and checks it as the game does, remembers it in the
// game's settings, and starts the game, on this PC or in a netplay session. It also shows the achievements the game has
// recorded, and the game's options that settings.ini keeps.
//
// Paths are wide strings throughout, so the release folder can be anywhere. The game gets its data directory relative
// to the release folder and the disc image in the narrow code page its paths use (NarrowPath).
#include "keyboard.h"
#include "settings.h"
#include "vfs/iso_device.h"
#include "xam/spa.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace launcher
{
    // --- Text and files ---
    std::string Utf8(const std::wstring& text);
    std::wstring FromUtf8(const std::string& text);
    std::wstring FromNarrow(const std::string& text); // the ANSI code page's, as the runtime's paths are
    // `path` as the runtime's narrow paths take it (the ANSI code page): itself, or else its short (8.3) form, if one
    // converts there and back unchanged; empty if neither does.
    std::string NarrowPath(const std::wstring& path);
    // Windows' text for an error code, without the line break; `insert` in place of its %1, if it has one.
    std::wstring SystemMessage(unsigned long error, const std::wstring& insert = L"");
    std::wstring Join(const std::wstring& directory, const std::wstring& name);
    std::wstring FileNameOf(const std::wstring& path);
    std::wstring ParentOf(const std::wstring& path);
    std::wstring FullPath(const std::wstring& path);
    bool IsFile(const std::wstring& path);
    bool IsDirectory(const std::wstring& path);
    // Makes the folder and the ones above it. True if it's there.
    bool MakeDirectories(const std::wstring& path);
    bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& bytes);
    // Writes the file through a temporary one beside it, so a reader never sees half of it. 0, or the error.
    unsigned long WriteFileAtomically(const std::wstring& path, const void* data, size_t size);
    // One argument for a command line, quoted as CommandLineToArgvW and the C runtime read it.
    std::wstring Quote(const std::wstring& argument);
    // This process's environment, as name=value strings, and an environment block for CreateProcessW made of some
    // (sorted by name, as Windows keeps them).
    std::vector<std::wstring> EnvironmentEntries();
    std::wstring EnvironmentBlock(std::vector<std::wstring> entries);

    // --- The release folder ---
    struct Folder
    {
        std::wstring root; // the folder the launcher is in
        std::wstring data; // the game's data directory: data\ there, unless --data names another

        std::wstring Executable() const { return Join(root, L"" GAME_EXECUTABLE ".exe"); }
        std::wstring Module() const { return Join(root, L"" GAME_EXECUTABLE "_ppc.dll"); }
    };
    // The launcher's folder, with `data` (empty: data\ there) as its data directory.
    Folder FindFolder(const std::wstring& data);
    // What's missing from the release folder (a file a release ships, relative to it), or empty.
    std::wstring MissingFile(const Folder& folder);

    // --- The disc image ---
    struct Disc
    {
        std::wstring path;        // as chosen, full
        std::string narrow;       // as the game opens it (NarrowPath)
        std::vector<uint8_t> xex; // the executable the game runs: its default.xex, or a version patch's XEX header
        spa::Data spa;            // the title's SPA data, from the executable's image: its achievements
        vfs::ComposedFiles files; // the disc's files the game is served composed (a version patch's), for checks of them as served
    };
    // Checks a disc image as the game does (disc::Prepare: the supported version's default.xex, or another version's with
    // its version patch from the release folder, its files checked once and remembered in the data folder), into `disc`.
    // Empty if it's one the game plays, else what's wrong, for the player; `releaseBroken` set if that's the release's
    // (its version patch damaged, or one this PC can't read), not the disc image's.
    std::wstring CheckDisc(const Folder& folder, const std::wstring& path, Disc& disc, bool* releaseBroken = nullptr);
    // The disc image settings.ini names (disc_image, the game's own setting), or empty.
    std::wstring RememberedDisc(const Folder& folder);
    // The .iso files next to the launcher and in the data directory, where the game also looks for one.
    std::vector<std::wstring> DiscsNearby(const Folder& folder);
    // Writes disc_image into settings.ini, keeping everything else there. Empty, or what's wrong.
    std::wstring RememberDisc(const Folder& folder, const Disc& disc);

    // --- The game's options: settings.ini's, which the game reads as it starts (settings.h) and writes when its own video
    // settings change. The Options window's (window.h), --skip-intro's, --swimsuits' and --keys' ---
    struct GameOptions
    {
        bool skipIntro = false; // [game] skip_intro (GAME_SKIP_INTRO)
        settings::Graphics graphics;
        // [swimsuits] (GAME_SWIMSUITS): Dead or Alive Xtreme 2's swimsuits menu in character select (swimsuits), from its
        // disc image (doax2_disc_image; empty: none chosen). The section's other lines are the game's (each girl's last
        // swimsuit chosen), kept as they are.
        bool swimsuits = false;
        std::wstring swimsuitDisc;
        // [keyboard]: player 1's keys (keyboard.h), the Keyboard tab's; the game's defaults where the file has none.
        keyboard::Mapping keys = keyboard::Defaults();
    };
    // As the game reads them, its defaults for those the file doesn't have, each in the range the game takes.
    GameOptions LoadGameOptions(const Folder& folder);
    // Writes the options `after` has that are others than `before`'s (as loaded, before the player changed them) into
    // settings.ini: each line that has one changed in place, those it lacks added to their sections, everything else as
    // the file has it then (the game may have saved others meanwhile), nothing if none changed. Empty, or what's wrong.
    std::wstring SaveGameOptions(const Folder& folder, const GameOptions& before, const GameOptions& after);

    // --- DOAX2's swimsuits (GAME_SWIMSUITS: swimsuit/swimsuits.h) ---
    // Checks a Dead or Alive Xtreme 2 disc image for the swimsuits as the game does (swimsuits::CheckDisc, kept in the data
    // folder once it's read). Empty if it's the one they're made from, else what's wrong, for the player, as
    // swimsuits::Problem says it ("DOAX2 Costumes can't be enabled: the Dead or Alive Xtreme 2 disc image is missing.", for
    // an empty path too).
    std::wstring CheckSwimsuitDisc(const Folder& folder, const std::wstring& path);
    // The checks of the disc images the swimsuits are made from that the game's start would make the first time (2.5 GB
    // of the DOAX2 disc image and 1.7 GB of DOA4's, read whole), made by the launcher's windows on a thread of their own
    // as an image is chosen, so that the game's start finds them made: the Options window's (CheckSwimsuitDiscs) and its
    // own window's (CheckCostumes). `progress` is told what's being checked ("the DOAX2 disc image", then "Dead or Alive 4's
    // costume files") and how far it's got, `done` of `total` bytes, and false from it stops the checks.
    using CheckProgress = std::function<bool(const std::wstring& what, uint64_t done, uint64_t total)>;
    enum class Checked
    {
        kPassed,
        kDoax2Failed, // the DOAX2 disc image isn't the one they're made from, or can't be read: `problem` says why
        kDoa4Failed,  // the DOAX2 disc image passed, but DOA4's costume archives aren't the disc's, or can't be read
        kStopped,     // `progress` stopped them: nothing kept, nothing to say
    };
    // The DOAX2 disc image `doax2` (as CheckSwimsuitDisc checks it), then DOA4's costume archives (swimsuits::CheckCostumes)
    // of `doa4` as the game is served it (none for a Disc without a path: the game's start checks them then), each kept
    // in the data folder, as the game keeps it, once it passes and neither is stopped. `problem`: for the player, the
    // problem as the game says it ("DOAX2 Costumes can't be enabled: the Dead or Alive 4 disc image is corrupted."), but
    // for the game's line on where to turn the costumes off.
    Checked CheckSwimsuitDiscs(const Folder& folder, const std::wstring& doax2, const Disc& doa4, const CheckProgress& progress, std::wstring& problem);
    // DOA4's costume archives alone, as CheckSwimsuitDiscs checks them (kPassed, kDoa4Failed or kStopped).
    Checked CheckCostumes(const Folder& folder, const Disc& disc, const CheckProgress& progress, std::wstring& problem);

    // --- How to play: the player's choices, kept in <data>\launcher.ini ---
    struct Choices
    {
        bool netplay = false;
        bool host = true;
        uint16_t hostPort = 7000;
        std::wstring address;
        uint16_t joinPort = 7000;
        bool rollback = true; // unless the player chooses lockstep
        bool showHidden = false; // the Achievements window's: secret achievements shown before they're earned
    };
    Choices LoadChoices(const Folder& folder);
    // Empty, or what's wrong.
    std::wstring SaveChoices(const Folder& folder, const Choices& choices);
    // The game's NETPLAY setting for the choices (host:<port> or join:<IPv4 address>:<port>; a name is looked up), or
    // empty for this PC. Sets `problem` to what's wrong with them, if anything.
    std::string NetplaySetting(const Choices& choices, std::wstring& problem);
    // Starts the game from the release folder with its data directory, as the choices say (NETPLAY, NETPLAY_ROLLBACK).
    // With `wait`, waits for it to exit (ending it if the launcher ends first) and gives its exit code. Empty, or what's
    // wrong.
    std::wstring StartGame(const Folder& folder, const Choices& choices, bool wait, unsigned long* exitCode);
    // What Play says when DOAX2's costumes can't be enabled (StartGame's check, or the launcher's window with a failure
    // its worker found): the problem, then where to turn the costumes off.
    std::wstring SwimsuitsRefused(const std::wstring& problem);

    // --- Getting ready to play ---
    // What the checks are doing, for the player.
    using Reporter = std::function<void(const std::wstring& text)>;

    enum class Readiness
    {
        kReady,    // the release is whole and the disc image is right
        kNeedDisc, // no disc image, or not the right one: ask for one
        kFailed,   // something else is wrong: the message says what
    };
    // Checks the release and the disc image (`chosen`, else the remembered one, else an .iso nearby), and remembers the
    // disc image. `message` says what's wrong, if anything; `disc` is the disc image found. Runs on any thread.
    Readiness Prepare(const Folder& folder, const std::wstring& chosen, const Reporter& report, std::wstring& message, Disc& disc);

    // --- Achievements: the title's (its SPA data), with those the game recorded as earned with its profile, and when
    // (xam/achievement_file.h, in the data folder). The window's (window.h) and --achievements' ---
    struct Achievement
    {
        uint32_t id = 0;
        // A secret one's hidden until it's earned, unless the list shows hidden ones; until then the description says how
        // to earn it (the SPA data's text for before, as the console showed), then what earned it.
        std::wstring name, description;
        uint32_t gamerscore = 0;
        uint32_t imageId = 0; // its picture in the SPA data
        bool earned = false;
        bool secret = false; // not shown before it's earned
        bool hidden = false; // a secret one, not earned, shown as "Secret achievement" with a question mark
        bool online = false; // earned on Xbox Live alone, which the port doesn't have (GAME_ONLINE_ACHIEVEMENTS)
        std::string when;    // when it was earned, as the file says (UTC, ISO 8601), or empty
        std::wstring shown;  // that in this PC's time zone and date and time format
    };
    struct AchievementList
    {
        std::vector<Achievement> achievements; // in the title's order
        uint32_t earned = 0, gamerscore = 0;   // the earned ones' count and gamerscore
        uint32_t totalGamerscore = 0;
        std::wstring file;                     // the file the earned ones are from
    };
    // With `showHidden`, secret ones not yet earned are listed as the others are (Choices::showHidden).
    AchievementList ListAchievements(const Folder& folder, const spa::Data& spa, bool showHidden = false);
    // A number for the player, its digits grouped as this PC's settings say (1,000).
    std::wstring Number(uint32_t value);
}
