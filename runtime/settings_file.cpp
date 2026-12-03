#include "settings_file.h"

#include "keyboard.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <iterator>

#include <windows.h>

namespace settings::file
{
    const char kHeader[] = "; " GAME_TITLE " recomp settings";

    namespace
    {
        // Each setting: its section, its name, and the comment written above a line of it the file didn't have.
        struct Setting
        {
            const char* section;
            const char* name;
            const char* comment;
        };
        constexpr Setting kSettings[] = {
            { "game", "disc_image", "; The disc image the game runs from." },
            { "game", "skip_intro", "; Starts at the title, without the intro (0 or 1)." },
            { "graphics", "fullscreen", "; A borderless window covering the screen instead of a window (0 or 1; Alt+Enter switches)." },
            { "graphics", "resolution_scale", "; Internal resolution multiplier over 1280x720 (1-4)." },
            { "graphics", "msaa", "; MSAA samples for multisampled surfaces (0: original 2x, 4, or 8)." },
            { "graphics", "alpha_to_coverage", "; Smooths foliage and other cut-out edges with MSAA (0 or 1)." },
            { "graphics", "anisotropy", "; Anisotropic texture filtering (0: off, or 2, 4, 8, 16)." },
            { "graphics", "sharp_text", "; Keeps text sharp at resolutions above 1x (0 or 1)." },
            { "graphics", "upscale_2d", "; Upscales icons, portraits, and menu art with sharper edges above 1x (0 or 1)." },
            { "swimsuits", "swimsuits", "; Dead or Alive Xtreme 2's swimsuits on the girls both games have (0 or 1; never in netplay)." },
            { "swimsuits", "doax2_disc_image", "; The Dead or Alive Xtreme 2 disc image they're made from." },
        };
        // The sections in the order a new one goes in; others after them.
        constexpr const char* kOrder[] = { "game", "graphics", "keyboard", "swimsuits" };

        std::string Trim(const std::string& s)
        {
            const size_t first = s.find_first_not_of(" \t\r\n"), last = s.find_last_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
        }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return s;
        }

        // A line's parts.
        struct Line
        {
            enum Kind
            {
                kOther, // blank, a comment, or text that's neither of these
                kSection,
                kValue,
            };
            Kind kind = kOther;
            std::string section; // a section's name, in lower case
            std::string name;    // a value's name, in lower case
            std::string value;   // trimmed
        };

        Line Parse(const std::string& line)
        {
            Line parsed;
            const std::string text = Trim(line);
            if (text.empty() || text[0] == ';')
                return parsed;
            if (text[0] == '[')
            {
                if (text.size() >= 2 && text.back() == ']')
                {
                    parsed.kind = Line::kSection;
                    parsed.section = Lower(Trim(text.substr(1, text.size() - 2)));
                }
                return parsed;
            }
            const size_t equals = text.find('=');
            if (equals == std::string::npos)
                return parsed;
            parsed.name = Lower(Trim(text.substr(0, equals)));
            if (parsed.name.empty())
                return parsed;
            parsed.kind = Line::kValue;
            parsed.value = Trim(text.substr(equals + 1));
            return parsed;
        }

        bool IsSection(const std::string& line, const std::string& section)
        {
            const Line parsed = Parse(line);
            return parsed.kind == Line::kSection && parsed.section == section;
        }

        const Setting* Find(const std::string& name)
        {
            for (const Setting& setting : kSettings)
            {
                if (name == setting.name)
                    return &setting;
            }
            return nullptr;
        }

        int Rank(const std::string& section)
        {
            return int(std::find_if(std::begin(kOrder), std::end(kOrder), [&](const char* s) { return section == s; }) - std::begin(kOrder));
        }

        // A number as the game takes one: negative as 0.
        uint32_t Number(const std::string& value)
        {
            const long number = std::strtol(value.c_str(), nullptr, 10);
            return number <= 0 ? 0 : uint32_t(std::min<long>(number, INT_MAX));
        }

        // Where the section that starts at `header` ends: the next section's line, or the file's end.
        size_t EndOf(const std::vector<std::string>& lines, size_t header)
        {
            size_t end = header + 1;
            while (end < lines.size() && Parse(lines[end]).kind != Line::kSection)
                end++;
            return end;
        }

        // Puts `added` at the end of `section` (before its blank lines at the end), making the section where the file has
        // none, before the first section that follows it in the order, else at the file's end (before its blank lines).
        void Add(std::vector<std::string>& lines, const std::string& section, const std::vector<std::string>& added)
        {
            if (lines.empty())
                lines.push_back(kHeader);
            for (size_t i = 0; i < lines.size(); i++)
            {
                if (!IsSection(lines[i], section))
                    continue;
                size_t end = EndOf(lines, i);
                while (end - 1 > i && Trim(lines[end - 1]).empty())
                    end--;
                lines.insert(lines.begin() + ptrdiff_t(end), added.begin(), added.end());
                return;
            }
            size_t at = lines.size();
            for (size_t i = 0; i < lines.size(); i++)
            {
                if (const Line parsed = Parse(lines[i]); parsed.kind == Line::kSection && Rank(parsed.section) > Rank(section))
                {
                    at = i;
                    break;
                }
            }
            if (at == lines.size())
            {
                while (at > 0 && Trim(lines[at - 1]).empty())
                    at--;
            }
            std::vector<std::string> block{ "[" + section + "]" };
            block.insert(block.end(), added.begin(), added.end());
            lines.insert(lines.begin() + ptrdiff_t(at), block.begin(), block.end());
        }
    }

    Text Split(const std::string& bytes)
    {
        Text text;
        const size_t start = bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
        const size_t firstBreak = bytes.find('\n', start);
        text.crlf = firstBreak == std::string::npos || (firstBreak > start && bytes[firstBreak - 1] == '\r');
        for (size_t at = start; at < bytes.size();)
        {
            const size_t end = std::min(bytes.find('\n', at), bytes.size());
            std::string line = bytes.substr(at, end - at);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            text.lines.push_back(std::move(line));
            at = end + 1;
        }
        return text;
    }

    std::string Join(const Text& text)
    {
        std::string bytes;
        for (const std::string& line : text.lines)
        {
            bytes += line;
            bytes += text.crlf ? "\r\n" : "\n";
        }
        return bytes;
    }

    Values Read(const std::vector<std::string>& lines)
    {
        Values values;
        std::map<std::string, std::string> found; // each setting's last value
        std::string section;
        for (const std::string& line : lines)
        {
            const Line parsed = Parse(line);
            if (parsed.kind == Line::kSection)
                section = parsed.section;
            if (parsed.kind != Line::kValue)
                continue;
            if (Find(parsed.name))
                found[parsed.name] = parsed.value;
            else if (section == "swimsuits")
            {
                if (parsed.value.empty())
                    values.choices.erase(parsed.name);
                else
                    values.choices[parsed.name] = parsed.value;
            }
            else if (section == "keyboard")
                values.keyboard.emplace_back(parsed.name, parsed.value);
            else
                values.unknown.push_back(parsed.name);
        }
        const auto text = [&](const char* name) {
            const auto it = found.find(name);
            return it == found.end() ? std::string() : it->second;
        };
        const auto number = [&](const char* name, uint32_t fallback) {
            const std::string value = text(name);
            return value.empty() ? fallback : Number(value);
        };
        Graphics& g = values.graphics;
        g.fullscreen = number("fullscreen", g.fullscreen) != 0;
        g.resolutionScale = number("resolution_scale", g.resolutionScale);
        g.msaaSamples = number("msaa", g.msaaSamples);
        g.alphaToCoverage = number("alpha_to_coverage", g.alphaToCoverage) != 0;
        g.anisotropy = number("anisotropy", g.anisotropy);
        g.sharpText = number("sharp_text", g.sharpText) != 0;
        g.upscale2d = number("upscale_2d", g.upscale2d) != 0;
        g = Valid(g);
        values.discImage = text("disc_image");
        values.skipIntro = number("skip_intro", 0) != 0;
        values.swimsuits = number("swimsuits", 0) != 0;
        values.swimsuitDisc = text("doax2_disc_image");
        return values;
    }

    bool Set(std::vector<std::string>& lines, const std::string& name, const std::string& value)
    {
        const Setting* setting = Find(name);
        if (!setting)
            return false;
        bool found = false;
        for (std::string& line : lines)
        {
            const Line parsed = Parse(line);
            if (parsed.kind == Line::kValue && parsed.name == name)
            {
                found = true;
                if (parsed.value != value)
                    line = name + " = " + value;
            }
        }
        if (!found)
            Add(lines, setting->section, { setting->comment, name + " = " + value });
        return true;
    }

    void ReplaceLines(std::vector<std::string>& lines, const std::string& section, const std::vector<std::string>& owned,
        const std::vector<std::pair<std::string, std::string>>& entries, const std::string& comment)
    {
        std::vector<std::string> added;
        if (!entries.empty())
        {
            added.push_back(comment);
            for (const auto& [name, value] : entries)
                added.push_back(name + " = " + value);
        }
        // Every section of that name (a file edited by hand may have two): the owned lines and the comment out, the
        // entries into the first.
        bool put = false;
        for (size_t header = 0; header < lines.size(); header++)
        {
            if (!IsSection(lines[header], section))
                continue;
            const size_t end = EndOf(lines, header);
            std::vector<std::string> kept;
            for (size_t i = header + 1; i < end; i++)
            {
                const Line parsed = Parse(lines[i]);
                if (Trim(lines[i]) == comment || (parsed.kind == Line::kValue && std::find(owned.begin(), owned.end(), parsed.name) != owned.end()))
                    continue;
                kept.push_back(lines[i]);
            }
            if (!put)
            {
                size_t at = kept.size();
                while (at > 0 && Trim(kept[at - 1]).empty())
                    at--;
                kept.insert(kept.begin() + ptrdiff_t(at), added.begin(), added.end());
                put = true;
            }
            const bool empty = std::all_of(kept.begin(), kept.end(), [](const std::string& line) { return Trim(line).empty(); });
            lines.erase(lines.begin() + ptrdiff_t(header) + (empty ? 0 : 1), lines.begin() + ptrdiff_t(end));
            if (empty)
                header--; // the next line is where the section was (header wraps to the loop's ++ when it's 0)
            else
                lines.insert(lines.begin() + ptrdiff_t(header) + 1, kept.begin(), kept.end());
        }
        if (!put && !added.empty())
            Add(lines, section, added);
    }

    const char* const kGraphicsNames[7] = { "fullscreen", "resolution_scale", "msaa", "alpha_to_coverage", "anisotropy", "sharp_text", "upscale_2d" };

    std::string GraphicsValue(const Graphics& graphics, const std::string& name)
    {
        const auto flag = [](bool on) { return std::string(on ? "1" : "0"); };
        if (name == "fullscreen")
            return flag(graphics.fullscreen);
        if (name == "resolution_scale")
            return std::to_string(graphics.resolutionScale);
        if (name == "msaa")
            return std::to_string(graphics.msaaSamples);
        if (name == "alpha_to_coverage")
            return flag(graphics.alphaToCoverage);
        if (name == "anisotropy")
            return std::to_string(graphics.anisotropy);
        if (name == "sharp_text")
            return flag(graphics.sharpText);
        if (name == "upscale_2d")
            return flag(graphics.upscale2d);
        return {};
    }

    void SetChanged(std::vector<std::string>& lines, const Options& before, const Options& after)
    {
        const auto flag = [](bool on) { return std::string(on ? "1" : "0"); };
        if (after.skipIntro != before.skipIntro)
            Set(lines, "skip_intro", flag(after.skipIntro));
        const Graphics was = Valid(before.graphics), is = Valid(after.graphics);
        for (const char* name : kGraphicsNames)
        {
            if (GraphicsValue(is, name) != GraphicsValue(was, name))
                Set(lines, name, GraphicsValue(is, name));
        }
        if (after.swimsuits != before.swimsuits)
            Set(lines, "swimsuits", flag(after.swimsuits));
        if (after.swimsuitDisc != before.swimsuitDisc && !after.swimsuitDisc.empty())
            Set(lines, "doax2_disc_image", after.swimsuitDisc);
        if (after.keyboard != before.keyboard)
            ReplaceLines(lines, "keyboard", keyboard::LineNames(), after.keyboard, keyboard::kComment);
    }

    Lock::Lock(const std::wstring& settingsPath)
        : m_file(INVALID_HANDLE_VALUE)
    {
        const std::wstring path = settingsPath + L".lock";
        for (int tries = 0; tries < 100; tries++)
        {
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (file != INVALID_HANDLE_VALUE)
            {
                m_file = file;
                return;
            }
            // Held (a sharing violation), or being deleted as its holder closes it (access denied while it's still
            // there): again in a moment. Anything else (no folder, one that can't be written) is the write's to report.
            const DWORD error = GetLastError();
            if (error != ERROR_SHARING_VIOLATION && (error != ERROR_ACCESS_DENIED || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES))
                return;
            Sleep(10);
        }
    }

    Lock::~Lock()
    {
        if (m_file != INVALID_HANDLE_VALUE)
            CloseHandle(m_file);
    }
}
