#include "xam/achievement_file.h"

#include "xam/title.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace achievements
{
    std::filesystem::path FileIn(const std::filesystem::path& dataDirectory)
    {
        char xuid[17], title[9];
        snprintf(xuid, sizeof(xuid), "%016llX", (unsigned long long)xam::kLocalXuid);
        snprintf(title, sizeof(title), "%08X", xam::kTitleId);
        return dataDirectory / "content" / xuid / title / "achievements.txt";
    }

    std::map<uint32_t, std::string> Read(const std::filesystem::path& file)
    {
        std::map<uint32_t, std::string> earned;
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == ';')
                continue;
            char* end = nullptr;
            const unsigned long id = strtoul(line.c_str(), &end, 10);
            if (end == line.c_str() || id > 0xFFFF)
                continue;
            while (*end == ' ' || *end == '\t')
                end++;
            std::string when;
            while (*end && *end != ' ' && *end != '\t' && *end != '\r')
                when += *end++;
            earned.emplace(uint32_t(id), when);
        }
        return earned;
    }
}
