#pragma once

// settings.ini's text, as both of the programs that write it read and change it: the game (settings.cpp) and the
// launcher (launcher/files.cpp). One reader, so that the two agree on what a file says, and changes made to the file's
// lines, so that each changes only its own and keeps the rest as the file has them, its line breaks too. The launcher
// compiles this on its own: it has nothing of the runtime's but settings.h.
//
// What a file says:
// - name = value lines in [sections]; a line whose first character (after blanks) is ; is a comment.
// - Sections' and names' case doesn't matter ([Game] is [game]).
// - A setting's last line counts, wherever it is: files from before each name had its section still read the same.
// - An empty value is as no line: the setting's default.
// - [swimsuits]' lines that aren't settings are the game's choices there (each girl's swimsuit chosen last), and
//   [keyboard]'s are the keyboard's (keyboard.h). A name that's none of these is unknown, which the game logs.
#include "settings.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace settings::file
{
    // The file's first line, as the game, setup.ps1 and the launcher write it.
    extern const char kHeader[];

    // The file's lines without their line breaks (a UTF-8 byte order mark dropped), and its line break: CRLF unless its
    // first line ends with LF alone. A file that isn't there is no lines, with CRLF.
    struct Text
    {
        std::vector<std::string> lines;
        bool crlf = true;
    };
    Text Split(const std::string& bytes);
    std::string Join(const Text& text);

    struct Values
    {
        Graphics graphics;        // [graphics], in the renderer's ranges (Valid)
        std::string discImage;    // [game] disc_image
        bool skipIntro = false;   // [game] skip_intro
        bool swimsuits = false;   // [swimsuits] swimsuits
        std::string swimsuitDisc; // [swimsuits] doax2_disc_image
        std::map<std::string, std::string> choices;                 // [swimsuits]' other lines
        std::vector<std::pair<std::string, std::string>> keyboard; // [keyboard]'s lines, in their order
        std::vector<std::string> unknown;                          // names of nothing above, outside those two
    };
    Values Read(const std::vector<std::string>& lines);

    // A setting's value (`name` one of Values' settings, as the file names it: "fullscreen", "1"): every line of the name
    // set to it in place where it's another (its value differing, not as spelled), or where there's none, a line with the
    // setting's comment above it added at the end of its section, which is made, in the sections' order (game, graphics,
    // keyboard, swimsuits; others after), where the file has none. A file with no lines gets the header first. False if
    // `name` isn't a setting.
    bool Set(std::vector<std::string>& lines, const std::string& name, const std::string& value);

    // A section's lines that are one writer's: in [`section`], the lines whose names `owned` has and the line `comment`
    // taken out, then `entries` (name = value) put at the section's end after `comment` (none: nothing put). The section is
    // made as Set makes one if the file has none and there are entries, and taken out if that leaves it nothing but blank
    // lines.
    void ReplaceLines(std::vector<std::string>& lines, const std::string& section, const std::vector<std::string>& owned,
        const std::vector<std::pair<std::string, std::string>>& entries, const std::string& comment);

    // The graphics settings' names, in their order, and one's value as the file has it ("1", "4").
    extern const char* const kGraphicsNames[7];
    std::string GraphicsValue(const Graphics& graphics, const std::string& name);

    // Each writer writes only the values it changed, so that one doesn't put back what the other changed meanwhile (the
    // game runs while the launcher's Options window saves, and the other way round).
    //
    // The launcher's options (its Options window's and command line's), the swimsuits' disc image as the file has it.
    struct Options
    {
        Graphics graphics;
        bool skipIntro = false;
        bool swimsuits = false;
        std::string swimsuitDisc; // empty: none chosen, which isn't written
        std::vector<std::pair<std::string, std::string>> keyboard; // [keyboard]'s lines (keyboard::Lines)
    };
    // Sets each of `after`'s options that's another than `before`'s (Set; [keyboard]'s lines replaced, ReplaceLines):
    // what the launcher's Save writes.
    void SetChanged(std::vector<std::string>& lines, const Options& before, const Options& after);

    // Held by either writer around its read, change and write of the file, so that the other's write doesn't come
    // between: a lock file beside it (settings.ini.lock), open without sharing, which Windows deletes as it's closed. It
    // waits up to a second for the other, then goes on without it: a write is never dropped for it.
    class Lock
    {
    public:
        explicit Lock(const std::wstring& settingsPath);
        ~Lock();
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        void* m_file;
    };
}
