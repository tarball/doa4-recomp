// The launcher's entry point (launcher.h): its window, or with --check, --achievements or --play the same work without
// it.
//
// Usage: "<GAME_PREFIX> Launcher.exe" [--disc <disc image>] [--data <folder>] [--check | --achievements | --play [--wait]]
//          [--netplay off|host:<port>|join:<address>:<port>] [--lockstep | --rollback] [--skip-intro on|off]
//          [--doax2-disc <disc image>] [--swimsuits on|off] [--show-hidden on|off] [--keys <control>=<keys>[;...]|default]
//   --disc     the disc image, checked and remembered as if chosen in the window
//   --data     the game's data directory (default: data, next to the launcher), e.g. for two instances on one PC
//   --check    checks the release and the disc image without the window: exit code 0 once they're right, 1 if
//              something's wrong, 3 without a disc image
//   --achievements the same, then lists the achievements, those earned with when (as the Achievements window shows them)
//   --show-hidden: whether secret achievements not yet earned are listed as the others are, remembered as the
//              Achievements window's check box
//   --play     the same, then starts the game; with --wait, waits for it and exits with its exit code, and ending the
//              launcher ends the game (for tests)
//   --netplay, --lockstep, --rollback: how to play, remembered as the window's choices
//   --skip-intro: whether the game starts at its title, without its intro, written into settings.ini as the Options
//              window writes it (GAME_SKIP_INTRO)
//   --doax2-disc: the Dead or Alive Xtreme 2 disc image the swimsuits are made from, checked and remembered as if chosen
//              in the Options window (GAME_SWIMSUITS); exit code 1 if it's not the one
//   --swimsuits: whether character select has Dead or Alive Xtreme 2's swimsuits menu, written into settings.ini as the
//              Options window writes it (its DOAX2 Costumes; on needs that disc image, given or remembered)
//   --keys     player 1's keys for the controller's inputs, written into settings.ini's [keyboard] as the Options window's
//              Keyboard tab writes them (keyboard.h): "a=G,H;start=F" (settings.ini's names; none for no key; a key
//              another input had is taken off it), or default for every input's defaults; a name it doesn't know is a
//              command line it doesn't take
// Without --check, --achievements or --play the window opens, with those options applied. Messages go to the standard output when there
// is one, or else to the console the launcher was started from. A command line it doesn't take (an option it doesn't
// know, a value that isn't one of an option's) shows the usage and exits with 4; --help shows it and exits with 0.
#include "launcher/launcher.h"
#include "launcher/window.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <utility>
#include <vector>

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

namespace
{
    using namespace launcher;

    // A game without netplay (GAME_NETPLAY 0, CMakeLists.txt) takes only --netplay off.
    const wchar_t kUsage[] = L"Usage: \"" GAME_PREFIX " Launcher.exe\" [--disc <disc image>] [--data <folder>]\n"
                             L"    [--check | --achievements | --play [--wait]]\n"
#if GAME_NETPLAY
                             L"    [--netplay off|host:<port>|join:<address>:<port>] [--lockstep | --rollback]\n"
#endif
#if GAME_SKIP_INTRO
                             L"    [--skip-intro on|off]\n"
#endif
#if GAME_SWIMSUITS
                             L"    [--doax2-disc <disc image>] [--swimsuits on|off]\n"
#endif
                             L"    [--show-hidden on|off] [--keys <control>=<keys>[;...]|default]\n"
                             L"\n"
                             L"--disc: the disc image to use (checked and remembered).\n"
                             L"--data: the game's data folder (default: data, next to the launcher).\n"
                             L"--check: checks game files and the disc image without opening the window.\n"
                             L"--achievements: checks files and disc without opening the window, then lists achievements.\n"
                             L"--show-hidden: whether secret achievements not yet unlocked are shown (remembered).\n"
                             L"--play: checks files and disc without opening the window, then starts the game (--wait waits for exit).\n"
                             L"--keys: Player 1's keys, e.g. \"a=G,H;start=F\" (none: unbind), or default (Options > Keyboard)."
#if GAME_NETPLAY
                             L"\n--netplay, --lockstep, --rollback: how to play, remembered."
#endif
#if GAME_SKIP_INTRO
                             L"\n--skip-intro: whether the game starts at its title, without its intro (an option)."
#endif
#if GAME_SWIMSUITS
                             L"\n--doax2-disc: the Dead or Alive Xtreme 2 (USA) disc image the swimsuits are made from, checked and remembered."
                             L"\n--swimsuits: whether character select has Dead or Alive Xtreme 2's swimsuits menu (Options' DOAX2 Costumes)."
#endif
        ;

    struct Options
    {
        std::wstring disc, data;
        bool check = false, achievements = false, play = false, wait = false, help = false;
        std::wstring netplay; // off, host:<port> or join:<address>:<port>
        int rollback = -1;    // -1: as remembered
        int skipIntro = -1;   // -1: as settings.ini has it
        std::wstring doax2Disc;
        int swimsuits = -1;   // -1: as settings.ini has it
        int showHidden = -1;  // -1: as remembered
        // --keys: the inputs given keys, in order, or all their defaults first.
        bool keysGiven = false, keysDefault = false;
        std::vector<std::pair<keyboard::Control, std::vector<uint8_t>>> keys;
        std::wstring error;
    };

    // --keys' value into `options` ("a=G,H;start=F", "b=none", "default"), or what's wrong with it.
    std::wstring ParseKeys(const std::wstring& text, Options& options)
    {
        options.keysGiven = true;
        const std::string value(text.begin(), text.end());
        if (std::any_of(text.begin(), text.end(), [](wchar_t c) { return c > 0x7F; }))
            return L"--keys: invalid non-ASCII value '" + text + L"' (use settings.ini control and key names).";
        if (value == "default")
        {
            options.keysDefault = true;
            return {};
        }
        for (size_t at = 0; at <= value.size();)
        {
            const size_t end = std::min(value.find(';', at), value.size());
            const std::string pair = value.substr(at, end - at);
            at = end + 1;
            if (pair.find_first_not_of(" \t") == std::string::npos)
                continue;
            const size_t equals = pair.find('=');
            const keyboard::Control control = equals == std::string::npos ? keyboard::kControls : keyboard::ControlNamed(pair.substr(0, equals));
            if (control == keyboard::kControls || !keyboard::Offered(control))
                return L"--keys: unknown control '" + std::wstring(pair.begin(), pair.begin() + ptrdiff_t(std::min(equals, pair.size()))) +
                    L"' (use settings.ini names such as a, lb, start, or dpad_up).";
            bool ok = false;
            std::vector<std::string> unknown;
            std::vector<uint8_t> keys = keyboard::Parse(pair.substr(equals + 1), ok, &unknown);
            if (!unknown.empty())
                return L"--keys: unknown or unsupported key '" + std::wstring(unknown[0].begin(), unknown[0].end()) + L"'.";
            if (!ok && !keys.empty())
                return L"--keys: missing key for '" + std::wstring(pair.begin(), pair.end()) + L"'.";
            if (!ok)
                return L"--keys: missing key for '" + std::wstring(pair.begin(), pair.end()) + L"' (use 'none' to unbind).";
            options.keys.emplace_back(control, std::move(keys));
        }
        return {};
    }

    Options Parse(int count, wchar_t** arguments)
    {
        Options options;
        for (int i = 1; i < count; i++)
        {
            const std::wstring argument = arguments[i];
            const auto value = [&](std::wstring& into) {
                if (i + 1 < count)
                    into = arguments[++i];
                else
                    options.error = argument + L" needs a value.";
            };
            if (argument == L"--disc")
                value(options.disc);
            else if (argument == L"--data")
                value(options.data);
            else if (argument == L"--check")
                options.check = true;
            else if (argument == L"--achievements")
                options.achievements = true;
            else if (argument == L"--play")
                options.play = true;
            else if (argument == L"--wait")
                options.wait = true;
            else if (argument == L"--netplay")
                value(options.netplay);
            else if (argument == L"--lockstep")
                options.rollback = 0;
            else if (argument == L"--rollback")
                options.rollback = 1;
            else if (argument == L"--skip-intro")
            {
                std::wstring choice;
                value(choice);
                if (!GAME_SKIP_INTRO)
                    options.error = L"" GAME_TITLE " has no intro to skip: --skip-intro isn't an option.";
                else if (choice == L"on" || choice == L"off")
                    options.skipIntro = choice == L"on";
                else if (options.error.empty())
                    options.error = L"--skip-intro is on or off, not " + choice;
            }
            else if (argument == L"--doax2-disc" || argument == L"--swimsuits")
            {
                std::wstring choice;
                value(choice);
                if (!GAME_SWIMSUITS)
                    options.error = L"" GAME_TITLE " has no swimsuits option: " + argument + L" isn't an option.";
                else if (argument == L"--doax2-disc")
                    options.doax2Disc = choice;
                else if (choice == L"on" || choice == L"off")
                    options.swimsuits = choice == L"on";
                else if (options.error.empty())
                    options.error = L"--swimsuits is on or off, not " + choice;
            }
            else if (argument == L"--keys")
            {
                std::wstring choice;
                value(choice);
                if (options.error.empty())
                    options.error = ParseKeys(choice, options);
            }
            else if (argument == L"--show-hidden")
            {
                std::wstring choice;
                value(choice);
                if (choice == L"on" || choice == L"off")
                    options.showHidden = choice == L"on";
                else if (options.error.empty())
                    options.error = L"--show-hidden is on or off, not " + choice;
            }
            else if (argument == L"--help" || argument == L"-h" || argument == L"/?")
                options.help = true;
            else
                options.error = L"Unknown option: " + argument;
        }
        return options;
    }

    // The choices the options change. False if --netplay isn't right.
    bool Apply(const Options& options, Choices& choices)
    {
        if (options.rollback >= 0)
            choices.rollback = options.rollback != 0;
        if (options.showHidden >= 0)
            choices.showHidden = options.showHidden != 0;
        const std::wstring& netplay = options.netplay;
        if (netplay.empty())
            return true;
        if (!GAME_NETPLAY && netplay != L"off")
            return false;
        const auto port = [](const std::wstring& text) {
            const long number = wcstol(text.c_str(), nullptr, 10);
            return number >= 1 && number <= 65535 ? uint16_t(number) : uint16_t(0);
        };
        if (netplay == L"off")
            choices.netplay = false;
        else if (netplay.rfind(L"host:", 0) == 0 && port(netplay.substr(5)))
        {
            choices.netplay = true;
            choices.host = true;
            choices.hostPort = port(netplay.substr(5));
        }
        else if (netplay.rfind(L"join:", 0) == 0 && netplay.rfind(L':') > 5 && port(netplay.substr(netplay.rfind(L':') + 1)))
        {
            const size_t colon = netplay.rfind(L':');
            choices.netplay = true;
            choices.host = false;
            choices.address = netplay.substr(5, colon - 5);
            choices.joinPort = port(netplay.substr(colon + 1));
        }
        else
            return false;
        return true;
    }

    // The standard output, or the console the launcher was started from (it has none of its own).
    class Output
    {
    public:
        Output()
        {
            m_handle = GetStdHandle(STD_OUTPUT_HANDLE);
            if (!Usable(m_handle) && AttachConsole(ATTACH_PARENT_PROCESS))
                m_handle = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            DWORD mode = 0;
            m_console = Usable(m_handle) && GetConsoleMode(m_handle, &mode);
        }

        void Line(const std::wstring& text)
        {
            if (!Usable(m_handle))
                return;
            const std::wstring line = text + L"\r\n";
            DWORD written = 0;
            if (m_console)
                WriteConsoleW(m_handle, line.c_str(), DWORD(line.size()), &written, nullptr);
            else
            {
                const std::string bytes = Utf8(line);
                WriteFile(m_handle, bytes.data(), DWORD(bytes.size()), &written, nullptr);
            }
        }

    private:
        static bool Usable(HANDLE handle)
        {
            return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
        }

        HANDLE m_handle = nullptr;
        bool m_console = false;
    };

    // --check and --play: the window's work, reported as lines.
    int RunCommand(const Folder& folder, const Options& options, const Choices& choices)
    {
        Output output;
        std::wstring lastText;
        const Reporter report = [&](const std::wstring& text) {
            if (text != lastText)
                output.Line(text);
            lastText = text;
        };
        std::wstring message;
        Disc disc;
        switch (Prepare(folder, options.disc, report, message, disc))
        {
        case Readiness::kReady:
            output.Line(L"Ready: the disc image is " + disc.path + L".");
            break;
        case Readiness::kNeedDisc:
            output.Line(message.empty() ? L"No disc image: give one with --disc <path>." : message);
            return 3;
        case Readiness::kFailed:
            output.Line(message);
            return 1;
        }
        if (options.achievements)
        {
            // As the window shows them: the earned ones' time in this PC's format.
            const AchievementList list = ListAchievements(folder, disc.spa, choices.showHidden);
            output.Line(L"Achievements: " + Number(list.earned) + L" of " + Number(uint32_t(list.achievements.size())) + L" unlocked, " +
                Number(list.gamerscore) + L" of " + Number(list.totalGamerscore) + L" Gamerscore (" + list.file + L")");
            for (const Achievement& achievement : list.achievements)
            {
                std::wstring line = (achievement.earned ? L"[x] " : L"[ ] ") + std::to_wstring(achievement.id) + L" " + achievement.name + L", " +
                    Number(achievement.gamerscore) + L"G";
                if (achievement.earned)
                    line += L": unlocked " + achievement.shown;
                else if (achievement.online)
                    line += L": requires Xbox Live";
                output.Line(line);
            }
        }
        if (!options.play)
            return 0;
        std::wstring problem;
        const std::string netplay = NetplaySetting(choices, problem);
        if (!problem.empty())
        {
            output.Line(problem);
            return 1;
        }
        output.Line(L"Starting the game" + (netplay.empty() ? std::wstring() : L" (" GAME_PREFIX "_NETPLAY=" + FromUtf8(netplay) +
            L", " GAME_PREFIX "_NETPLAY_ROLLBACK=" + (choices.rollback ? L"1" : L"0") + L")") + L", its data in " + folder.data);
        unsigned long exitCode = 0;
        if (const std::wstring failure = StartGame(folder, choices, options.wait, &exitCode); !failure.empty())
        {
            output.Line(failure);
            return 1;
        }
        if (options.wait)
        {
            output.Line(L"The game exited with " + std::to_wstring(exitCode));
            return int(exitCode);
        }
        return 0;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // The manifest's, in case it's missing: sizes in pixels at each monitor's scale.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // No dialogs for critical errors (a disc image on a drive that isn't ready is reported as the checks find it); the
    // game gets Windows' default (StartGame).
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    int count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    const Options options = arguments ? Parse(count, arguments) : Options{};
    if (arguments)
        LocalFree(arguments);
    if (options.help || !options.error.empty())
    {
        const std::wstring text = options.error.empty() ? kUsage : options.error + L"\n\n" + kUsage;
        const int code = options.error.empty() ? 0 : 4; // --help alone: what was asked for
        Output().Line(text);
        if (options.check || options.achievements || options.play)
            return code;
        MessageBoxW(nullptr, text.c_str(), L"" GAME_TITLE " Launcher", options.error.empty() ? MB_ICONINFORMATION : MB_ICONWARNING);
        return code;
    }

    const Folder folder = FindFolder(options.data);
    Choices choices = LoadChoices(folder);
    if (!Apply(options, choices))
    {
        const std::wstring text = GAME_NETPLAY ? L"--netplay is off, host:<port> or join:<address>:<port>, not " + options.netplay
                                               : L"" GAME_TITLE " has no netplay: --netplay is only off, not " + options.netplay;
        Output().Line(text);
        if (!options.check && !options.achievements && !options.play)
            MessageBoxW(nullptr, text.c_str(), L"" GAME_TITLE " Launcher", MB_ICONWARNING);
        return 4;
    }
    if (!options.netplay.empty() || options.rollback >= 0 || options.showHidden >= 0)
    {
        if (const std::wstring problem = SaveChoices(folder, choices); !problem.empty())
        {
            Output().Line(problem);
            if (!options.check && !options.achievements && !options.play)
                MessageBoxW(nullptr, problem.c_str(), L"" GAME_TITLE " Launcher", MB_ICONWARNING);
            return 1;
        }
    }
    // The game's options the command line sets, written as the Options window writes them: the DOAX2 disc image only once
    // it's checked, and the swimsuits on only with one.
    if (options.skipIntro >= 0 || !options.doax2Disc.empty() || options.swimsuits >= 0 || options.keysGiven)
    {
        GameOptions game = LoadGameOptions(folder);
        const GameOptions loaded = game;
        std::wstring problem;
        if (options.skipIntro >= 0)
            game.skipIntro = options.skipIntro != 0;
        if (!options.doax2Disc.empty())
        {
            problem = CheckSwimsuitDisc(folder, options.doax2Disc);
            if (problem.empty())
                game.swimsuitDisc = FullPath(options.doax2Disc);
        }
        if (problem.empty() && options.swimsuits >= 0)
        {
            game.swimsuits = options.swimsuits != 0;
            if (game.swimsuits && game.swimsuitDisc.empty()) // ("... is missing.")
                problem = CheckSwimsuitDisc(folder, {}) + L" Give it with --doax2-disc <disc image>.";
            else if (game.swimsuits && options.doax2Disc.empty())
                problem = CheckSwimsuitDisc(folder, game.swimsuitDisc);
        }
        if (options.keysDefault)
            game.keys = keyboard::Defaults();
        for (const auto& [control, keys] : options.keys)
        {
            // As the Keyboard tab gives them: the first in place of the input's keys, the others after it, each taken off
            // another input that had it.
            game.keys[size_t(control)].clear();
            for (const uint8_t key : keys)
                keyboard::Assign(game.keys, control, key, true);
        }
        if (problem.empty())
            problem = SaveGameOptions(folder, loaded, game);
        if (!problem.empty())
        {
            Output().Line(problem);
            if (!options.check && !options.achievements && !options.play)
                MessageBoxW(nullptr, problem.c_str(), L"" GAME_TITLE " Launcher", MB_ICONWARNING);
            return 1;
        }
        if (options.keysGiven)
        {
            std::wstring keys;
            for (const auto& [name, value] : keyboard::Lines(game.keys))
                keys += (keys.empty() ? L"" : L"; ") + std::wstring(name.begin(), name.end()) + L" = " + std::wstring(value.begin(), value.end());
            Output().Line(keys.empty() ? L"Keyboard: the default keys." : L"Keyboard: " + keys + L" (the others their defaults).");
        }
        if (!options.doax2Disc.empty() || options.swimsuits >= 0)
            Output().Line(L"Swimsuits: " + std::wstring(game.swimsuits ? L"on" : L"off") +
                (game.swimsuitDisc.empty() ? L"" : L", from the Dead or Alive Xtreme 2 disc image " + game.swimsuitDisc) + L".");
    }
    if (options.check || options.achievements || options.play)
        return RunCommand(folder, options, choices);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const int code = RunWindow(folder, options.disc, choices);
    CoUninitialize();
    return code;
}
