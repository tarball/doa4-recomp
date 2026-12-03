#include "settings.h"

#include "config.h"
#include "log.h"
#include "settings_file.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace settings
{
    namespace
    {
        std::mutex g_lock;
        Graphics g_graphics;
        std::string g_discImage;
        bool g_skipIntro = false;    // [game] skip_intro as the file has it, which Save writes back
        bool g_skipIntroRun = false; // and as this run has it, SKIP_INTRO overriding the file
        Swimsuits g_swimsuits;
        keyboard::Mapping g_keys = keyboard::Defaults(); // set by Load alone, before the game polls input
        // [swimsuits]' choices as the game changed them (SetSwimsuitChoices), which Save writes, in their order, in place
        // of the lines of the names the game owns there.
        bool g_choicesChanged = false;
        // The graphics settings SetGraphics changed since the file was read or written: Save writes these alone, so that
        // the others stay as the launcher's Options window may have saved them meanwhile.
        std::vector<std::string> g_graphicsChanged;
        // The file as the game read it last (Load) or wrote it, which Save starts from if it's gone by then, so that the
        // lines the game doesn't write (the launcher's) aren't lost with it.
        file::Text g_text;
        std::vector<std::pair<std::string, std::string>> g_choices;
        std::vector<std::string> g_owned;
        constexpr char kChoices[] = "; Each girl's swimsuit chosen last in the game (her file prefix = a swimsuit of the disc image).";
        uint32_t g_version = 0;
        bool g_changed = false; // since the file was read or written (the environment's overrides aren't changes)

        std::string Path()
        {
            return config::DataDirectory() + "/settings.ini";
        }

        // A graphics setting from the environment (Load's overrides): a number, negative as 0.
        void Set(Graphics& graphics, const char* name, const char* value)
        {
            const uint32_t number = uint32_t(std::max(std::atoi(value), 0));
            if (!strcmp(name, "fullscreen"))
                graphics.fullscreen = number != 0;
            else if (!strcmp(name, "resolution_scale"))
                graphics.resolutionScale = number;
            else if (!strcmp(name, "msaa"))
                graphics.msaaSamples = number;
            else if (!strcmp(name, "alpha_to_coverage"))
                graphics.alphaToCoverage = number != 0;
            else if (!strcmp(name, "anisotropy"))
                graphics.anisotropy = number;
            else if (!strcmp(name, "sharp_text"))
                graphics.sharpText = number != 0;
            else if (!strcmp(name, "upscale_2d"))
                graphics.upscale2d = number != 0;
        }

        // The file's bytes; false if there's no file.
        bool ReadFile(std::string& bytes)
        {
            bytes.clear();
            FILE* file = fopen(Path().c_str(), "rb");
            if (!file)
                return false;
            char buffer[4096];
            for (size_t read; (read = fread(buffer, 1, sizeof(buffer), file)) > 0;)
                bytes.append(buffer, read);
            fclose(file);
            return true;
        }

        // The file's text and values (settings_file.h), its unknown names logged; false if there's no file.
        bool Read(file::Text& text, file::Values& values)
        {
            std::string bytes;
            if (!ReadFile(bytes))
                return false;
            text = file::Split(bytes);
            values = file::Read(text.lines);
            for (const std::string& name : values.unknown)
                LOG_WARN("settings: unknown setting %s", name.c_str());
            return true;
        }
    }

    void Load()
    {
        file::Text text;
        file::Values values;
        Read(text, values);
        Graphics graphics = values.graphics;
        std::lock_guard lock(g_lock);
        g_text = text;
        g_discImage = values.discImage;
        g_skipIntro = values.skipIntro;
        g_swimsuits = { values.swimsuits, values.swimsuitDisc, values.choices };
        std::vector<std::string> problems;
        g_keys = keyboard::Read(values.keyboard, &problems);
        for (const std::string& problem : problems)
            LOG_WARN("keyboard: %s", problem.c_str());
        std::string keys;
        for (const auto& [name, value] : keyboard::Lines(g_keys))
            keys += (keys.empty() ? "" : "; ") + name + " = " + value;
        if (keys.empty())
            LOG_INFO("keyboard: the default keys");
        else
            LOG_INFO("keyboard: %s (the others their defaults)", keys.c_str());
        // Nothing changed since the file was read.
        g_changed = false;
        g_choicesChanged = false;
        g_graphicsChanged.clear();
        const char* skip = std::getenv(GAME_PREFIX "_SKIP_INTRO");
        g_skipIntroRun = skip ? std::atoi(skip) != 0 : values.skipIntro;
        const std::pair<const char*, const char*> overrides[] = {
            { GAME_PREFIX "_FULLSCREEN", "fullscreen" },
            { GAME_PREFIX "_RESOLUTION_SCALE", "resolution_scale" },
            { GAME_PREFIX "_MSAA", "msaa" },
            { GAME_PREFIX "_ALPHA_TO_COVERAGE", "alpha_to_coverage" },
            { GAME_PREFIX "_ANISOTROPY", "anisotropy" },
            { GAME_PREFIX "_SHARP_TEXT", "sharp_text" },
            { GAME_PREFIX "_UPSCALE_2D", "upscale_2d" },
        };
        for (const auto& [variable, name] : overrides)
            if (const char* value = std::getenv(variable))
                Set(graphics, name, value);
        g_graphics = Valid(graphics);
        LOG_INFO("settings: %s, resolution scale %u, MSAA %u, alpha to coverage %s, anisotropy %u, sharp text %s, upscaled 2D art %s, skip intro %s",
            g_graphics.fullscreen ? "fullscreen" : "windowed", g_graphics.resolutionScale, g_graphics.msaaSamples,
            g_graphics.alphaToCoverage ? "on" : "off", g_graphics.anisotropy, g_graphics.sharpText ? "on" : "off", g_graphics.upscale2d ? "on" : "off",
            g_skipIntroRun ? "on" : "off");
    }

    void Save()
    {
        std::lock_guard lock(g_lock);
        if (!g_changed)
            return;
        // The file as it is now, which the launcher's Options window may have changed while the game ran, with only what
        // this run changed set in it (settings_file.h): the graphics SetGraphics changed, the latest chosen (not the
        // environment's overrides), and the swimsuits' choices. The lock keeps the launcher's write from coming between.
        const file::Lock fileLock(std::filesystem::path(Path()).wstring());
        std::string bytes;
        const bool read = ReadFile(bytes);
        // The file gone (deleted while the game ran: review r8, L10): as the game read it last or wrote it, its [game]
        // values and the launcher's lines with it.
        file::Text text = read ? file::Split(bytes) : g_text;
        const file::Values values = file::Read(text.lines);
        g_discImage = values.discImage;
        g_skipIntro = values.skipIntro;
        for (const std::string& name : g_graphicsChanged)
            file::Set(text.lines, name, file::GraphicsValue(g_graphics, name));
        if (g_choicesChanged)
            file::ReplaceLines(text.lines, "swimsuits", g_owned, g_choices, kChoices);
        const std::string written = file::Join(text);
        if (read && written == bytes)
        {
            // Nothing to change (the values chosen are the file's).
            g_changed = false;
            g_choicesChanged = false;
            g_graphicsChanged.clear();
            return;
        }
        // Through a temporary file, so that the launcher never reads half of one (its own is settings.ini.new).
        const std::string temporary = Path() + ".tmp";
        FILE* file = fopen(temporary.c_str(), "wb");
        if (!file)
        {
            LOG_WARN("settings: can't write %s", Path().c_str());
            return;
        }
        const bool wrote = fwrite(written.data(), 1, written.size(), file) == written.size() && !ferror(file);
        std::error_code error;
        if (fclose(file) != 0 || !wrote)
            error = std::make_error_code(std::errc::io_error);
        else
            std::filesystem::rename(temporary, Path(), error); // replacing it
        if (error)
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            LOG_WARN("settings: can't write %s", Path().c_str());
            return;
        }
        g_text = text;
        g_changed = false;
        g_choicesChanged = false;
        g_graphicsChanged.clear();
        LOG_INFO("settings: saved %s", Path().c_str());
    }

    const keyboard::Mapping& Keys()
    {
        return g_keys;
    }

    std::string DiscImage()
    {
        std::lock_guard lock(g_lock);
        return g_discImage;
    }

    bool SkipIntro()
    {
        std::lock_guard lock(g_lock);
        return g_skipIntroRun;
    }

    Swimsuits GetSwimsuits()
    {
        std::lock_guard lock(g_lock);
        return g_swimsuits;
    }

    void SetSwimsuitChoices(const std::vector<std::pair<std::string, std::string>>& choices, const std::vector<std::string>& owned)
    {
        std::lock_guard lock(g_lock);
        g_owned = owned;
        std::map<std::string, std::string> chosen(choices.begin(), choices.end());
        if (chosen == g_swimsuits.choices)
            return;
        g_swimsuits.choices = std::move(chosen);
        g_choices = choices;
        g_choicesChanged = true;
        g_changed = true;
    }

    Graphics GetGraphics()
    {
        std::lock_guard lock(g_lock);
        return g_graphics;
    }

    uint32_t GraphicsVersion()
    {
        std::lock_guard lock(g_lock);
        return g_version;
    }

    void SetGraphics(const Graphics& graphics)
    {
        std::lock_guard lock(g_lock);
        const Graphics valid = Valid(graphics);
        if (valid == g_graphics)
            return;
        for (const char* name : file::kGraphicsNames)
        {
            if (file::GraphicsValue(valid, name) != file::GraphicsValue(g_graphics, name) &&
                std::find(g_graphicsChanged.begin(), g_graphicsChanged.end(), name) == g_graphicsChanged.end())
                g_graphicsChanged.push_back(name);
        }
        g_graphics = valid;
        g_version++;
        g_changed = true;
    }
}
