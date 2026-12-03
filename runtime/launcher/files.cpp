// The release folder's files, the disc image and the settings the launcher keeps (launcher.h).
#include "launcher/launcher.h"

#include "disc_image.h"
#include "settings_file.h"
#include "swimsuit/swimsuits.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <iterator>

#include <windows.h>

namespace launcher
{
    namespace
    {
        std::wstring Widen(const std::string& text, UINT codePage)
        {
            if (text.empty())
                return {};
            const int size = MultiByteToWideChar(codePage, 0, text.data(), int(text.size()), nullptr, 0);
            std::wstring wide(size_t(std::max(size, 0)), L'\0');
            if (size > 0)
                MultiByteToWideChar(codePage, 0, text.data(), int(text.size()), wide.data(), size);
            return wide;
        }

        std::string Trim(const std::string& text)
        {
            const size_t first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
        }

        // The file's lines, without their line breaks.
        std::vector<std::string> ReadLines(const std::wstring& path)
        {
            std::vector<std::string> lines;
            std::vector<uint8_t> bytes;
            if (!ReadFileBytes(path, bytes))
                return lines;
            std::string text(bytes.begin(), bytes.end());
            if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0)
                text.erase(0, 3); // a UTF-8 byte order mark (PowerShell's)
            size_t start = 0;
            while (start < text.size())
            {
                size_t end = text.find('\n', start);
                if (end == std::string::npos)
                    end = text.size();
                std::string line = text.substr(start, end - start);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                lines.push_back(std::move(line));
                start = end + 1;
            }
            return lines;
        }

        // launcher.ini's "name = value" lines: [sections] and ; comments are skipped, the last of a name counts.
        std::string Setting(const std::vector<std::string>& lines, const char* wanted)
        {
            std::string value;
            for (const std::string& line : lines)
            {
                const size_t equals = line.find('=');
                if (line.empty() || line[0] == ';' || line[0] == '[' || equals == std::string::npos)
                    continue;
                if (Trim(line.substr(0, equals)) == wanted)
                    value = Trim(line.substr(equals + 1));
            }
            return value;
        }

        std::wstring CannotWrite(const std::wstring& path, DWORD error)
        {
            return L"Can't write " + path + L": " + SystemMessage(error) +
                L"\n\nMove the game to a writable folder, such as Documents.";
        }

        // A disc image the game can't open for its path's length, `length` characters as the game opens it: the launcher
        // is long-path aware and the game isn't, so a path of MAX_PATH characters or more, which Windows lets the launcher
        // open where LongPathsEnabled is set, the game can't open (review r8, L21). Empty if it fits.
        std::wstring TooLong(const std::wstring& path, size_t length)
        {
            if (length < MAX_PATH)
                return {};
            return L"The game can't open " + path + L" because the path is too long (" + std::to_wstring(length) +
                L" characters; maximum is " + std::to_wstring(MAX_PATH - 1) +
                L"). Move it to a shorter path (such as C:\\Games) or rename it.";
        }

        // settings.ini's text, as the game reads it (settings_file.h): no lines where there's no file.
        settings::file::Text ReadSettings(const Folder& folder)
        {
            std::vector<uint8_t> bytes;
            if (!ReadFileBytes(Join(folder.data, L"settings.ini"), bytes))
                return {};
            return settings::file::Split(std::string(bytes.begin(), bytes.end()));
        }

        // Writes settings.ini's text. Empty, or what's wrong.
        std::wstring WriteSettings(const Folder& folder, const settings::file::Text& text)
        {
            if (!MakeDirectories(folder.data))
                return CannotWrite(folder.data, GetLastError());
            const std::wstring path = Join(folder.data, L"settings.ini");
            const std::string bytes = settings::file::Join(text);
            if (const DWORD error = WriteFileAtomically(path, bytes.data(), bytes.size()))
                return CannotWrite(path, error);
            return {};
        }
    }

    std::string Utf8(const std::wstring& text)
    {
        if (text.empty())
            return {};
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
        std::string narrow(size_t(std::max(size, 0)), '\0');
        if (size > 0)
            WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), narrow.data(), size, nullptr, nullptr);
        return narrow;
    }

    std::wstring FromUtf8(const std::string& text)
    {
        return Widen(text, CP_UTF8);
    }

    std::wstring FromNarrow(const std::string& text)
    {
        return Widen(text, CP_ACP);
    }

    std::string NarrowPath(const std::wstring& path)
    {
        // Without loss only if it converts back to the same text: a character the code page lacks becomes another
        // (best fit) or '?'.
        const auto convert = [](const std::wstring& text) -> std::string {
            if (text.empty())
                return {};
            const int size = WideCharToMultiByte(CP_ACP, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
            if (size <= 0)
                return {};
            std::string narrow(size_t(size), '\0');
            WideCharToMultiByte(CP_ACP, 0, text.data(), int(text.size()), narrow.data(), size, nullptr, nullptr);
            return Widen(narrow, CP_ACP) == text ? narrow : std::string();
        };
        if (std::string narrow = convert(path); !narrow.empty())
            return narrow;
        // The short form has only ASCII, where the volume keeps 8.3 names.
        const DWORD length = GetShortPathNameW(path.c_str(), nullptr, 0);
        if (!length)
            return {};
        std::wstring shortPath(length, L'\0');
        const DWORD written = GetShortPathNameW(path.c_str(), shortPath.data(), length);
        if (!written || written >= length)
            return {};
        shortPath.resize(written);
        return convert(shortPath);
    }

    std::wstring SystemMessage(unsigned long error, const std::wstring& insert)
    {
        wchar_t* text = nullptr;
        const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_ALLOCATE_BUFFER,
            nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
        std::wstring message = length && text ? std::wstring(text, length) : L"error " + std::to_wstring(error) + L".";
        if (text)
            LocalFree(text);
        while (!message.empty() && (message.back() == L'\n' || message.back() == L'\r' || message.back() == L' '))
            message.pop_back();
        if (const size_t at = message.find(L"%1"); at != std::wstring::npos)
            message.replace(at, 2, insert.empty() ? L"the program" : insert);
        return message;
    }

    std::wstring Join(const std::wstring& directory, const std::wstring& name)
    {
        if (directory.empty())
            return name;
        if (directory.back() == L'\\' || directory.back() == L'/')
            return directory + name;
        return directory + L"\\" + name;
    }

    std::wstring FileNameOf(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        return slash == std::wstring::npos ? path : path.substr(slash + 1);
    }

    std::wstring ParentOf(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return {};
        // A drive's root keeps its backslash (C:\).
        if (slash == 2 && path.size() > 1 && path[1] == L':')
            return path.substr(0, 3);
        return path.substr(0, slash);
    }

    std::wstring FullPath(const std::wstring& path)
    {
        if (path.empty())
            return {};
        const DWORD length = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (!length)
            return path;
        std::wstring full(length, L'\0');
        const DWORD written = GetFullPathNameW(path.c_str(), length, full.data(), nullptr);
        if (!written || written >= length)
            return path;
        full.resize(written);
        // Without a trailing backslash, but for a drive's root.
        while (full.size() > 3 && (full.back() == L'\\' || full.back() == L'/'))
            full.pop_back();
        return full;
    }

    bool IsFile(const std::wstring& path)
    {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    }

    bool IsDirectory(const std::wstring& path)
    {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
    }

    bool MakeDirectories(const std::wstring& path)
    {
        if (path.empty() || IsDirectory(path))
            return true;
        const std::wstring parent = ParentOf(path);
        if (!parent.empty() && parent != path && !MakeDirectories(parent))
            return false;
        return CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
    }

    bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& bytes)
    {
        bytes.clear();
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER size{};
        bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart < (1ll << 31);
        if (ok)
        {
            bytes.resize(size_t(size.QuadPart));
            DWORD read = 0;
            ok = bytes.empty() || (ReadFile(file, bytes.data(), DWORD(bytes.size()), &read, nullptr) && read == bytes.size());
        }
        CloseHandle(file);
        return ok;
    }

    unsigned long WriteFileAtomically(const std::wstring& path, const void* data, size_t size)
    {
        const std::wstring temporary = path + L".new";
        const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return GetLastError();
        DWORD error = 0;
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t done = 0; done < size && !error;)
        {
            const DWORD chunk = DWORD(std::min<size_t>(size - done, 1u << 24));
            DWORD written = 0;
            if (!WriteFile(file, bytes + done, chunk, &written, nullptr) || written != chunk)
                error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
            done += written;
        }
        CloseHandle(file);
        if (!error && !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            error = GetLastError();
        if (error)
            DeleteFileW(temporary.c_str());
        return error;
    }

    std::wstring Quote(const std::wstring& argument)
    {
        if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            return argument;
        // Backslashes are literal but before a quote, where each is doubled and the quote escaped; those before the
        // closing quote are doubled too.
        std::wstring quoted = L"\"";
        for (size_t i = 0;; i++)
        {
            size_t backslashes = 0;
            while (i < argument.size() && argument[i] == L'\\')
                i++, backslashes++;
            if (i == argument.size())
            {
                quoted.append(backslashes * 2, L'\\');
                break;
            }
            if (argument[i] == L'"')
                quoted.append(backslashes * 2 + 1, L'\\');
            else
                quoted.append(backslashes, L'\\');
            quoted.push_back(argument[i]);
        }
        quoted.push_back(L'"');
        return quoted;
    }

    std::vector<std::wstring> EnvironmentEntries()
    {
        std::vector<std::wstring> entries;
        wchar_t* block = GetEnvironmentStringsW();
        if (!block)
            return entries;
        for (const wchar_t* entry = block; *entry; entry += wcslen(entry) + 1)
            entries.push_back(entry);
        FreeEnvironmentStringsW(block);
        return entries;
    }

    std::wstring EnvironmentBlock(std::vector<std::wstring> entries)
    {
        // By name, ignoring case, as Windows sorts them (the hidden =C: entries, which begin with '=', first).
        const auto name = [](const std::wstring& entry) {
            const size_t equals = entry.find(L'=', 1);
            return entry.substr(0, equals);
        };
        std::stable_sort(entries.begin(), entries.end(), [&](const std::wstring& a, const std::wstring& b) {
            const std::wstring x = name(a), y = name(b);
            return CompareStringOrdinal(x.c_str(), int(x.size()), y.c_str(), int(y.size()), TRUE) == CSTR_LESS_THAN;
        });
        std::wstring block;
        for (const std::wstring& entry : entries)
        {
            block += entry;
            block.push_back(L'\0');
        }
        block.push_back(L'\0');
        return block;
    }

    Folder FindFolder(const std::wstring& data)
    {
        Folder folder;
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
            if (length && length < path.size())
            {
                path.resize(length);
                break;
            }
            if (!length || path.size() > 32768)
            {
                path.clear();
                break;
            }
            path.resize(path.size() * 2);
        }
        folder.root = ParentOf(path);
        folder.data = data.empty() ? Join(folder.root, L"data") : FullPath(data);
        return folder;
    }

    std::wstring MissingFile(const Folder& folder)
    {
        for (const wchar_t* file : { L"" GAME_EXECUTABLE ".exe", L"" GAME_EXECUTABLE "_ppc.dll" })
        {
            if (!IsFile(Join(folder.root, file)))
                return file;
        }
        return {};
    }

    std::wstring CheckDisc(const Folder& folder, const std::wstring& chosen, Disc& disc, bool* releaseBroken)
    {
        disc = {};
        if (releaseBroken)
            *releaseBroken = false;
        const std::wstring path = FullPath(chosen);
        const std::wstring name = FileNameOf(path);
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            // Without LongPathsEnabled, Windows finds nothing by a path that long.
            if (const std::wstring tooLong = TooLong(path, path.size()); !tooLong.empty())
                return tooLong;
            return L"The disc image " + path + L" was not found.";
        }
        if (attributes & FILE_ATTRIBUTE_DIRECTORY)
            return path + L" is a folder, not a disc image.";
        // Opened as the game opens it: for reading, others may read it too.
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return L"Can't open " + name + L": " + SystemMessage(GetLastError());
        CloseHandle(file);
        // The game's paths are narrow strings, in this PC's code page for programs that aren't Unicode.
        const std::string narrow = NarrowPath(path);
        if (narrow.empty())
            return L"The game can't open " + path + L" because its path contains unsupported characters. Move the disc image to a folder "
                L"such as C:\\Games, or rename it.";
        if (const std::wstring tooLong = TooLong(path, FromNarrow(narrow).size()); !tooLong.empty())
            return tooLong;
        // Its version patch is the release's; its check is remembered in the data folder, if the game can use its path.
        disc::Options options;
        options.patchDirectory = folder.root;
        options.dataDirectory = NarrowPath(folder.data);
        disc::Game game;
        std::string problem;
        switch (disc::Prepare(narrow, options, game, problem))
        {
        case disc::Check::kOk:
            break;
        case disc::Check::kUnreadable:
        case disc::Check::kOtherGame:
            return name + L" doesn't appear to be a valid " GAME_ANY_DISC " disc image.";
        case disc::Check::kOtherVersion:
            return FromNarrow(problem);
        case disc::Check::kDamaged:
            return name + L": " + FromNarrow(problem);
        case disc::Check::kBroken:
            if (releaseBroken)
                *releaseBroken = true;
            return name + L": " + FromNarrow(problem);
        }
        disc.path = path;
        disc.narrow = narrow;
        // The achievements' names and pictures, for the Achievements window (none if they can't be read: the game plays
        // without them).
        disc.spa.Load(game.xex, game.image);
        disc.xex = std::move(game.xex);
        disc.files = std::move(game.files);
        return {};
    }

    namespace
    {
        // A DOAX2 disc image's path as the game opens it (settings.ini's doax2_disc_image), in the narrow code page, into
        // `narrow`. Empty, or what's wrong with it, said as swimsuits::Problem says what CheckDisc finds ("DOAX2 Costumes
        // can't be enabled: the Dead or Alive Xtreme 2 disc image is missing.", none chosen too), without the path (the
        // user's words, 2026-11-29). DOA4's own disc image's texts (TooLong's, ...) are as they were.
        std::wstring SwimsuitDiscPath(const std::wstring& chosen, std::string& narrow)
        {
            const std::wstring missing = FromNarrow(swimsuits::Problem(swimsuits::DiscCheck::kMissing, {}));
            if (chosen.empty())
                return missing;
            const std::wstring path = FullPath(chosen), image = L"DOAX2 Costumes can't be enabled: the Dead or Alive Xtreme 2 disc image";
            const std::wstring tooLong = L"DOAX2 Costumes can't be enabled: the path to the Dead or Alive Xtreme 2 disc image exceeds " +
                std::to_wstring(MAX_PATH - 1) + L" characters.";
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES)
                return path.size() >= MAX_PATH ? tooLong : missing;
            if (attributes & FILE_ATTRIBUTE_DIRECTORY)
                return image + L" is a folder, not a file.";
            narrow = NarrowPath(path);
            if (narrow.empty())
                return L"DOAX2 Costumes can't be enabled: the path to the Dead or Alive Xtreme 2 disc image contains unsupported characters.";
            if (FromNarrow(narrow).size() >= MAX_PATH)
                return tooLong;
            return {};
        }

        // DOA4's costume archives of `disc` as the game is served them, `progress` told as "<title>'s costume files": the
        // launcher's window has checked the disc image by its executable, and these are the files the swimsuits read. What's
        // wrong as the game says it too ("DOAX2 Costumes can't be enabled: the Dead or Alive 4 disc image is corrupted."),
        // without the game's line on where to turn the costumes off, the player being where they're turned off.
        Checked CostumesOf(const Folder& folder, const Disc& disc, const CheckProgress& progress, std::wstring& problem)
        {
            const std::wstring what = L"" GAME_TITLE "'s costume files";
            std::string text;
            switch (swimsuits::CheckCostumes(disc.narrow, NarrowPath(folder.data), disc.files, text,
                progress ? swimsuits::Progress([&](uint64_t done, uint64_t total) { return progress(what, done, total); }) : swimsuits::Progress()))
            {
            case swimsuits::CostumeCheck::kOk:
                return Checked::kPassed;
            case swimsuits::CostumeCheck::kStopped:
                return Checked::kStopped;
            // The Options window shows it, and the launcher's window keeps it for Play (window.cpp's SwimsuitFailure).
            case swimsuits::CostumeCheck::kDamaged:
            case swimsuits::CostumeCheck::kUnreadable:
                problem = FromNarrow(text);
                return Checked::kDoa4Failed;
            }
            return Checked::kDoa4Failed;
        }
    }

    std::wstring CheckSwimsuitDisc(const Folder& folder, const std::wstring& chosen)
    {
        std::string narrow;
        if (const std::wstring problem = SwimsuitDiscPath(chosen, narrow); !problem.empty())
            return problem;
        return FromNarrow(swimsuits::Problem(swimsuits::CheckDisc(narrow, NarrowPath(folder.data)), narrow));
    }

    Checked CheckSwimsuitDiscs(const Folder& folder, const std::wstring& doax2, const Disc& doa4, const CheckProgress& progress, std::wstring& problem)
    {
        problem.clear();
        std::string narrow;
        if (problem = SwimsuitDiscPath(doax2, narrow); !problem.empty())
            return Checked::kDoax2Failed;
        // DOAX2's kept only once DOA4's costume archives are checked too (or found wrong): a check stopped in either keeps
        // nothing.
        const std::string data = NarrowPath(folder.data);
        const std::wstring what = L"the DOAX2 disc image";
        const swimsuits::DiscCheck check = swimsuits::CheckDisc(narrow, data, nullptr,
            progress ? swimsuits::Progress([&](uint64_t done, uint64_t total) { return progress(what, done, total); }) : swimsuits::Progress(), false);
        if (check == swimsuits::DiscCheck::kStopped)
            return Checked::kStopped;
        if (check != swimsuits::DiscCheck::kOk)
        {
            problem = FromNarrow(swimsuits::Problem(check, narrow));
            return Checked::kDoax2Failed;
        }
        const Checked costumes = doa4.path.empty() ? Checked::kPassed : CostumesOf(folder, doa4, progress, problem);
        if (costumes != Checked::kStopped)
            swimsuits::RememberDisc(narrow, data);
        return costumes;
    }

    Checked CheckCostumes(const Folder& folder, const Disc& disc, const CheckProgress& progress, std::wstring& problem)
    {
        problem.clear();
        return disc.path.empty() ? Checked::kPassed : CostumesOf(folder, disc, progress, problem);
    }

    std::wstring RememberedDisc(const Folder& folder)
    {
        return FromNarrow(settings::file::Read(ReadSettings(folder).lines).discImage);
    }

    std::vector<std::wstring> DiscsNearby(const Folder& folder)
    {
        std::vector<std::wstring> found;
        for (const std::wstring& directory : { folder.root, folder.data })
        {
            WIN32_FIND_DATAW entry;
            const HANDLE search = FindFirstFileW(Join(directory, L"*.iso").c_str(), &entry);
            if (search == INVALID_HANDLE_VALUE)
                continue;
            std::vector<std::wstring> names;
            do
            {
                if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    names.push_back(entry.cFileName);
            } while (FindNextFileW(search, &entry));
            FindClose(search);
            std::sort(names.begin(), names.end());
            for (const std::wstring& name : names)
                found.push_back(Join(directory, name));
        }
        return found;
    }

    std::wstring RememberDisc(const Folder& folder, const Disc& disc)
    {
        // In [game], as setup.ps1 writes it and the game reads it, in the narrow code page; everything else kept, and the
        // file as it is if it has it already.
        const settings::file::Lock lock(Join(folder.data, L"settings.ini"));
        settings::file::Text text = ReadSettings(folder);
        const std::vector<std::string> read = text.lines;
        settings::file::Set(text.lines, "disc_image", disc.narrow);
        return text.lines == read ? std::wstring() : WriteSettings(folder, text);
    }

    GameOptions LoadGameOptions(const Folder& folder)
    {
        // As the game reads them: its defaults where the file has none, each in the range the game takes.
        const settings::file::Values values = settings::file::Read(ReadSettings(folder).lines);
        GameOptions options;
        options.skipIntro = values.skipIntro;
        options.graphics = values.graphics;
        options.swimsuits = GAME_SWIMSUITS && values.swimsuits;
        options.swimsuitDisc = FromNarrow(values.swimsuitDisc);
        options.keys = keyboard::Read(values.keyboard);
        return options;
    }

    std::wstring SaveGameOptions(const Folder& folder, const GameOptions& before, const GameOptions& after)
    {
        // Only those the player changed, each in its line where the file has one, else added to its section with the
        // comment the game writes above it, everything else as the file has it now (settings_file.h): the game, running
        // meanwhile, may have saved others.
        const auto narrow = [](const GameOptions& options) {
            settings::file::Options o;
            o.graphics = options.graphics;
            o.skipIntro = options.skipIntro;
            o.swimsuits = GAME_SWIMSUITS && options.swimsuits;
            // In the narrow code page, as the game reads it (CheckSwimsuitDisc has checked that it converts).
            if (GAME_SWIMSUITS && !options.swimsuitDisc.empty())
                o.swimsuitDisc = NarrowPath(options.swimsuitDisc);
            o.keyboard = keyboard::Lines(options.keys);
            return o;
        };
        const settings::file::Lock lock(Join(folder.data, L"settings.ini"));
        settings::file::Text text = ReadSettings(folder);
        const std::vector<std::string> read = text.lines;
        settings::file::SetChanged(text.lines, narrow(before), narrow(after));
        return text.lines == read ? std::wstring() : WriteSettings(folder, text);
    }

    Choices LoadChoices(const Folder& folder)
    {
        Choices choices;
        const std::vector<std::string> lines = ReadLines(Join(folder.data, L"launcher.ini"));
        const auto port = [&](const char* name, uint16_t fallback) {
            const std::string value = Setting(lines, name);
            const long number = value.empty() ? 0 : strtol(value.c_str(), nullptr, 10);
            return number >= 1 && number <= 65535 ? uint16_t(number) : fallback;
        };
        choices.netplay = Setting(lines, "netplay") == "1";
        choices.host = Setting(lines, "role") != "join";
        choices.hostPort = port("host_port", choices.hostPort);
        choices.address = FromUtf8(Setting(lines, "address"));
        choices.joinPort = port("join_port", choices.joinPort);
        if (const std::string fights = Setting(lines, "fights"); !fights.empty())
            choices.rollback = fights == "rollback";
        choices.showHidden = Setting(lines, "show_hidden") == "1";
        return choices;
    }

    std::wstring SaveChoices(const Folder& folder, const Choices& choices)
    {
        if (!MakeDirectories(folder.data))
            return CannotWrite(folder.data, GetLastError());
        std::string text = "; " GAME_PREFIX " Launcher's choices of how to play (the game's own settings are in settings.ini)\r\n"
            "[play]\r\n"
            "; 0: on this PC, 1: netplay with another PC\r\n";
        text += "netplay = " + std::string(choices.netplay ? "1" : "0") + "\r\n";
        text += "[netplay]\r\n; host or join\r\nrole = " + std::string(choices.host ? "host" : "join") + "\r\n";
        text += "host_port = " + std::to_string(choices.hostPort) + "\r\n";
        text += "address = " + Utf8(choices.address) + "\r\n";
        text += "join_port = " + std::to_string(choices.joinPort) + "\r\n";
        text += "; lockstep or rollback: both players choose the same\r\nfights = " + std::string(choices.rollback ? "rollback" : "lockstep") + "\r\n";
        text += "[achievements]\r\n; 1: secret achievements shown before they're earned\r\nshow_hidden = " + std::string(choices.showHidden ? "1" : "0") + "\r\n";
        const std::wstring path = Join(folder.data, L"launcher.ini");
        if (const DWORD error = WriteFileAtomically(path, text.data(), text.size()))
            return CannotWrite(path, error);
        return {};
    }
}
