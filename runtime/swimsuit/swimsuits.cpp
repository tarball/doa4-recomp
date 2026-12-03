// DOA4's costumes worn as DOAX2 swimsuits (swimsuits.h; analysis/doax2_swimsuits.md): converted from the DOAX2 disc
// image, cached in the data directory, and served in the character archives, repacked as composed files.
#include "swimsuit/swimsuits.h"

#include "disc_image.h"
#include "log.h"
#include "swimsuit/tnmodel.h"
#include "util/image.h"
#include "version_patch.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <set>
#include <string_view>
#include <thread>
#include <tuple>

#include <windows.h>

namespace swimsuits
{
    namespace
    {
        constexpr uint64_t kAlign = 2048;

        // The fighters whose DOAX2 swimsuits they wear (analysis/doax2_swimsuits.md, Milestone 2): DOA4's file prefix,
        // DOAX2's, the most the character's body model may be when a head model is loaded after it (the game's table at
        // 0x82C5E800, unchecked by the game: a larger model overwrites the head), and the frame, the costume whose model
        // and catalog every swimsuit of hers goes into: the costume with the least cloth (the CPU-written geometry the
        // game still simulates, hidden, and can't be shrunk) whose hands are bare and whose program draws everything the
        // conversion needs, the forearms' twist where one does. Tina has none: each of her costumes carries its head, so
        // each is its own frame.
        // The character's catalog's share of the loader's catalog buffer (the word after the body's, 0x82C5E804), before
        // the head's catalog: the game reads the catalog there, then puts the body cloth's work (MULTI_CLOTH) right after
        // it, by the size it read (doa4_body_cloth_ppc.md).
        struct Character
        {
            const char* doa4;
            const char* doax2;
            uint64_t budget;
            const char* frame;
            uint64_t catalogShare;
        };
        constexpr Character kCharacters[] = {
            { "tin", "vtn", 0, nullptr, 0 },
            { "kas", "vks", 0xA00000, "kas02", 0x200000 },
            { "hel", "vhe", 0xFA0000, "hel00", 0x200000 },
            { "hak", "vco", 0xCB0000, "hak06", 0x300000 },
            { "lei", "vle", 0xC00000, "lei06", 0x200000 },
            { "aya", "vay", 0x900000, "aya03", 0x200000 },
            { "lis", "vls", 0xC00000, "lis02", 0x200000 },
            { "cri", "vcr", 0xC40000, "cri06", 0x200000 },
            { "kor", "vht", 0xC00000, "kor02", 0x200000 },
        };
        // A costume that carries its head (no head model loaded after it) has the loader's whole 20 MB buffer, and its
        // catalog the whole 4 MB the body's and the head's catalogs share.
        constexpr uint64_t kWholeBuffer = 0x1400000, kWholeCatalogs = 0x400000;
        // A carrier's catalog is served at its share less what the body cloth's work then has (Worn::Catalogs).
        constexpr uint64_t kClothWork = tnmodel::kClothWork;
        // Of the costumes that carry their heads (and so are their own frames), those whose hands are bare.
        constexpr const char* kOwnHands[] = { "tin01", "tin02" };
        // Of those with gloves, the ones that wear another costume's bare hands instead of DOAX2's (tnmodel::Options's
        // handsModel; analysis/doax2_swimsuits.md, Milestone 17): Tina's carrier, tin00, wears tin02's.
        struct HandsFrom
        {
            const char* costume;
            const char* donor;
        };
        constexpr HandsFrom kHandsFrom[] = { { "tin00", "tin02" } };

        // Every costume of the nine (the models character select reaches, by file name), and the swimsuit it wears
        // unless it's chosen otherwise: the girl's own swimsuit designs that fit her body, one each, variant a, in the
        // order of the wear archives (then variant b, for Hitomi's ninth). Not the qipao every girl has (*_on_s, _on_p,
        // _on_i, _on_r and _on_u: five variants), a dress. With each, its costume's number in character select (the
        // executable's table of each character's costumes and their colors, 0x82C348C0 and 0x82C34928): one model a
        // costume, its colors all, but Hitomi's eighth, whose second and third colors are kor06.
        const std::vector<Costume> kDefaults = {
            { "tin00", "wertwo.afs:276", 1 }, { "tin01", "wertwo.afs:284", 3 }, { "tin02", "wertwo.afs:292", 4 }, { "tin03", "wertwo.afs:298", 2 },
            { "tin04", "wertwo.afs:304", 5 },
            { "kas00", "wertwo.afs:26", 1 }, { "kas01", "wertwo.afs:32", 5 }, { "kas02", "wertwo.afs:42", 7 }, { "kas03", "wertwo.afs:50", 6 },
            { "kas04", "wertwo.afs:58", 3 }, { "kas05", "wertwo.afs:64", 2 }, { "kas06", "wertwo.afs:70", 4 },
            { "hel00", "werone.afs:230", 4 }, { "hel01", "werone.afs:238", 2 }, { "hel02", "werone.afs:244", 3 }, { "hel05", "werone.afs:250", 1 },
            { "hel06", "werone.afs:256", 5 },
            { "hak00", "werone.afs:84", 1 }, { "hak04", "werone.afs:96", 2 }, { "hak05", "werone.afs:98", 4 }, { "hak06", "werone.afs:112", 3 },
            { "hak07", "werone.afs:120", 5 }, { "hak10", "werone.afs:142", 6 }, { "hak11", "werone.afs:150", 7 },
            { "lei01", "wertwo.afs:114", 3 }, { "lei02", "wertwo.afs:122", 7 }, { "lei05", "wertwo.afs:134", 6 }, { "lei06", "wertwo.afs:140", 1 },
            { "lei10", "wertwo.afs:196", 4 }, { "lei11", "wertwo.afs:202", 2 }, { "lei12", "wertwo.afs:208", 5 },
            { "aya00", "werone.afs:2", 1 }, { "aya01", "werone.afs:8", 4 }, { "aya02", "werone.afs:16", 2 }, { "aya03", "werone.afs:30", 5 },
            { "aya04", "werone.afs:40", 3 }, { "aya05", "werone.afs:50", 6 },
            { "lis00", "wertwo.afs:222", 1 }, { "lis01", "wertwo.afs:228", 5 }, { "lis02", "wertwo.afs:234", 3 }, { "lis03", "wertwo.afs:240", 4 },
            { "lis04", "wertwo.afs:246", 2 },
            { "cri00", "werone.afs:172", 1 }, { "cri01", "werone.afs:186", 3 }, { "cri04", "werone.afs:194", 4 }, { "cri06", "werone.afs:200", 2 },
            { "kor00", "werone.afs:302", 4 }, { "kor01", "werone.afs:314", 2 }, { "kor02", "werone.afs:330", 6 }, { "kor03", "wertwo.afs:0", 1 },
            { "kor05", "wertwo.afs:6", 7 }, { "kor06", "wertwo.afs:20", 8, true }, { "kor07", "werone.afs:304", 8 }, { "kor08", "werone.afs:316", 3 },
            { "kor09", "werone.afs:332", 5 },
        };
        const std::vector<Girl> kGirls = {
            { "tin", "Tina" }, { "kas", "Kasumi" }, { "hel", "Helena" }, { "hak", "Kokoro" }, { "lei", "Lei Fang" },
            { "aya", "Ayane" }, { "lis", "La Mariposa" }, { "cri", "Christie" }, { "kor", "Hitomi" },
        };
        // DOA4's archives of costume models, and DOAX2's of bodies and of swimsuits.
        constexpr const char* kCostumeArchives[] = { "chrone.afs", "chrtwo.afs", "chrthree.afs" };
        constexpr const char* kBodyArchive = "chr.afs";
        constexpr const char* kWearArchives[] = { "werone.afs", "wertwo.afs" };

        // An archive as its disc has it: its size, and the SHA-256 of all of it.
        struct WholeArchive
        {
            const char* path;
            uint64_t size;
            const char* sha;
        };
        // kDiscName's (CheckDisc): first the SHA-256 of its default.xex and of the tables (the bytes before the first
        // entry) of chr.afs, werone.afs and wertwo.afs, then those three archives whole (2,530 MB), all the swimsuits read
        // of the disc but the executable. From the one dump read so far.
        constexpr const char* kDiscXex = "c4a14853e1f7af951be34f380604113703638780b36d5e74e674fe7431992870";
        constexpr const char* kDiscTables[] = {
            "a1412addb13c8d860160dc63fc1beffecb4aab868b54d8dd2f3c5104c4546923", // chr.afs
            "3c497d07beace79f45a5b7fca98d90fe62b4b2d6ba2dbb69a10c2de1e7a2e9db", // werone.afs
            "2c2155c7a39002974e685da5f768d21cfec763d03de61222ade02ed8d9ce1fbf", // wertwo.afs
        };
        constexpr WholeArchive kDiscArchives[] = {
            { "chr.afs", 236328960, "ff9f446b84591904a22da6eae450d96661471e2d5ab5a5375b7a2b222a78192b" },
            { "werone.afs", 1169786880, "3251589069d15e80675f2e6aa0a9a3f503529984a3eda14870da9d389dca0ffc" },
            { "wertwo.afs", 1124382720, "965cf909f610741e6941c9dd4e43fbda39dd741b4e26ddf9d1456adf3f05c4e0" },
        };
        // DOA4's costume archives whole (1,677 MB; Dresser::Open), where the conversions read the carriers, their frames,
        // Tina's hands and the heads' catalogs: the same on GAME_DISC's disc and on the 1.0 disc a version patch plays
        // (which serves spr.afs alone composed).
        constexpr WholeArchive kCostumes[] = {
            { "chrone.afs", 366094336, "256886a06b1a0cd4405194c2bde10cc3675a721c47ff1aa64bb5f72082e919ff" },
            { "chrtwo.afs", 548042752, "a9169c2ad6ede8e2ad768d62cf5bf2eb55a25bedbf0781de04e98f70c4a34553" },
            { "chrthree.afs", 762955776, "46514d19c01df12aa1a0667ca0892c98521036fea2e5634b8a7e78aae84b4ff7" },
        };

        std::string Lower(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return text;
        }

        uint32_t Le32(const std::vector<uint8_t>& b, size_t o)
        {
            return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24;
        }

        void SetLe32(std::vector<uint8_t>& b, size_t o, uint64_t v)
        {
            for (size_t k = 0; k < 4; ++k)
                b[o + k] = uint8_t(v >> (8 * k));
        }

        uint64_t AlignUp(uint64_t v)
        {
            return (v + kAlign - 1) / kAlign * kAlign;
        }

        patch::Sha256 FromHex(const char* hex)
        {
            patch::Sha256 sha{};
            const auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
            for (size_t k = 0; k < sha.size() && hex[2 * k] && hex[2 * k + 1]; ++k)
                sha[k] = uint8_t(digit(hex[2 * k]) << 4 | digit(hex[2 * k + 1]));
            return sha;
        }

        // The identity CheckDisc finds: the SHA-256 of the executable's, the tables' and the archives' SHA-256s, in that
        // order. (Before the archives were checked whole, the first two's alone: what an older runtime remembered isn't it.)
        std::string Identity(const patch::Sha256& xex, const std::vector<patch::Sha256>& tables, const std::vector<patch::Sha256>& archives)
        {
            patch::Hasher hasher;
            hasher.Update(xex.data(), xex.size());
            for (const std::vector<patch::Sha256>* list : { &tables, &archives })
                for (const patch::Sha256& sha : *list)
                    hasher.Update(sha.data(), sha.size());
            return patch::Hex(hasher.Finish());
        }

        const std::string& KnownIdentity()
        {
            static const std::string identity = [] {
                std::vector<patch::Sha256> tables, archives;
                for (const char* table : kDiscTables)
                    tables.push_back(FromHex(table));
                for (const WholeArchive& archive : kDiscArchives)
                    archives.push_back(FromHex(archive.sha));
                return Identity(FromHex(kDiscXex), tables, archives);
            }();
            return identity;
        }

        // What the data directory remembers of a DOA4 disc image whose costume archives are kCostumes: their SHA-256s'.
        const std::string& KnownCostumes()
        {
            static const std::string known = [] {
                patch::Hasher hasher;
                for (const WholeArchive& archive : kCostumes)
                    hasher.Update(FromHex(archive.sha).data(), 32);
                return patch::Hex(hasher.Finish());
            }();
            return known;
        }

        const Character* CharacterOf(const std::string& name)
        {
            for (const Character& c : kCharacters)
                if (name.compare(0, 3, c.doa4) == 0)
                    return &c;
            return nullptr;
        }

        // A file of a disc image, read whole or in part.
        class DiscFile
        {
        public:
            DiscFile(vfs::Device& device, const std::string& path)
            {
                vfs::OpenRequest request;
                request.path = path;
                request.nonDirectory = true;
                vfs::OpenResult result;
                if (device.Open(request, m_file, result) != 0)
                    m_file.reset();
            }
            explicit operator bool() const { return m_file != nullptr; }
            uint64_t Size() const { return m_file->Info().size; }
            // `length` bytes at `offset` into `buffer`, from any thread (the device's reads are positional).
            bool ReadInto(uint64_t offset, void* buffer, uint32_t length) const
            {
                uint32_t transferred = 0;
                return offset <= Size() && length <= Size() - offset && m_file->Read(buffer, length, offset, transferred) == 0 &&
                    transferred == length;
            }
            bool Read(uint64_t offset, uint64_t length, std::vector<uint8_t>& out) const
            {
                if (offset > Size() || length > Size() - offset)
                    return false;
                out.resize(size_t(length));
                for (uint64_t done = 0; done < length;)
                {
                    const uint32_t chunk = uint32_t(std::min<uint64_t>(length - done, 1u << 24));
                    uint32_t transferred = 0;
                    if (m_file->Read(out.data() + done, chunk, offset + done, transferred) != 0 || transferred != chunk)
                        return false;
                    done += chunk;
                }
                return true;
            }

        private:
            std::unique_ptr<vfs::File> m_file;
        };

        // Whether a disc file is `whole` (its size, then its SHA-256: HashWhole), read 8 MB at a time: DOAX2's wear archives
        // are over a gigabyte. `done`: the bytes hashed, added to, of the check's `total`.
        Whole IsWhole(const DiscFile& file, const WholeArchive& whole, uint64_t& done, uint64_t total, const Progress& progress)
        {
            if (file.Size() != whole.size)
                return Whole::kOther;
            return HashWhole([&](uint64_t at, void* buffer, uint32_t length) { return file.ReadInto(at, buffer, length); }, whole.size,
                FromHex(whole.sha), done, total, progress);
        }

        // The bytes a check of `archives` hashes in all.
        template <size_t N>
        uint64_t TotalOf(const WholeArchive (&archives)[N])
        {
            uint64_t total = 0;
            for (const WholeArchive& archive : archives)
                total += archive.size;
            return total;
        }

        // What the player is told when DOAX2 Costumes can't be enabled, in the user's words (2026-11-29): that, which
        // game's disc image it's about, and a succinct reason, "is corrupted" or "is missing" where one of them is true. A
        // whole sentence, as the launcher's Options window and command line show it (Problem, CheckCostumes); Play and the
        // game's start add where to turn the costumes off (CantBeWorn).
        std::string CantBeEnabled(const std::string& reason)
        {
            return "DOAX2 Costumes can't be enabled: " + reason;
        }

        // Whether a disc image is there (a file, or anything else at its path), without throwing.
        bool There(const std::string& image)
        {
            try
            {
                std::error_code error;
                return !image.empty() && std::filesystem::exists(image, error);
            }
            catch (const std::exception&)
            {
                return false;
            }
        }

        // `game`'s disc image `image`: `reason` ("is corrupted."), or "is missing." if it isn't there any more, whatever
        // the check found (its drive removed during the check, say).
        std::string DiscImage(const std::string& image, const char* game, const char* reason)
        {
            return CantBeEnabled(std::string("the ") + game + " disc image " + (There(image) ? reason : "is missing."));
        }

        // DOA4's costume archives whole (CheckCostumes, the game's and the launcher's): their files `file` opens (null, with
        // `problem`, if it can't), unless the data directory remembers them checked (`composed`: one isn't the disc image's
        // alone, so nothing is remembered or taken as remembered). Kept as "costumes" once they are.
        CostumeCheck CheckCostumeFiles(const std::string& discImage, const std::string& dataDirectory, bool composed,
            const std::function<const DiscFile*(const char* path, std::string& problem)>& file, std::string& problem, const Progress& progress)
        {
            if (!composed && disc::Remembered(dataDirectory, discImage, "costumes") == KnownCostumes())
                return CostumeCheck::kOk;
            const auto start = std::chrono::steady_clock::now();
            const uint64_t total = TotalOf(kCostumes);
            uint64_t done = 0;
            for (const WholeArchive& whole : kCostumes)
            {
                const DiscFile* f = file(whole.path, problem);
                if (!f)
                    return CostumeCheck::kUnreadable;
                switch (IsWhole(*f, whole, done, total, progress))
                {
                case Whole::kSame:
                    break;
                case Whole::kStopped:
                    LOG_INFO("Swimsuits: the check of %s's costume archives stopped (%llu bytes of %llu read)", discImage.c_str(),
                        (unsigned long long)done, (unsigned long long)total);
                    return CostumeCheck::kStopped;
                // The player is told of the disc image, not of its costume file (the log names that) nor of why the
                // swimsuits read it: the user chose that wording (2026-11-29), though the launcher's window finds the
                // image right by its executable alone (and a 1.0 disc's spr.afs).
                case Whole::kUnreadable:
                    LOG_WARN("Swimsuits: a read of %s's %s failed (%llu bytes of the archives read)", discImage.c_str(), whole.path,
                        (unsigned long long)done);
                    problem = DiscImage(discImage, GAME_TITLE, "can't be read.");
                    return CostumeCheck::kUnreadable;
                case Whole::kOther:
                    LOG_WARN("Swimsuits: %s's %s isn't " GAME_DISC "'s (%llu bytes of the archives read)", discImage.c_str(), whole.path,
                        (unsigned long long)done);
                    problem = DiscImage(discImage, GAME_TITLE, "is corrupted.");
                    return CostumeCheck::kDamaged;
                }
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            LOG_INFO("Swimsuits: %s checked, once: its chrone.afs, chrtwo.afs and chrthree.afs whole (%.0f MB) in %.2f s (%.0f MB/s)",
                discImage.c_str(), done / 1e6, seconds, done / 1e6 / std::max(seconds, 1e-3));
            if (!composed)
                disc::Remember(dataDirectory, discImage, "costumes", KnownCostumes());
            return CostumeCheck::kOk;
        }

        // An AFS archive of a disc image: its table, and its entries by name (the name table's names).
        struct DiscArchive
        {
            std::string path;
            std::unique_ptr<DiscFile> file;
            Archive archive;
            std::vector<std::string> names;

            bool Open(vfs::Device& device, const std::string& archivePath, std::string& problem)
            {
                path = archivePath;
                file = std::make_unique<DiscFile>(device, archivePath);
                std::vector<uint8_t> head;
                if (!*file || !file->Read(0, 8, head))
                {
                    problem = "the disc has no " + archivePath;
                    return false;
                }
                // The entry count and the first entry's offset (the table's end) bounded before they size a read: a
                // damaged image's could have the check read and fill gigabytes (DOAX2's archives have under a thousand
                // entries, and tables of a few kilobytes).
                constexpr uint64_t kMostEntries = 1u << 20, kMostHead = 16u << 20;
                const uint64_t count = Le32(head, 4);
                std::vector<uint8_t> table;
                if (count == 0 || count > kMostEntries || !file->Read(0, 16 + count * 8, table))
                {
                    problem = archivePath + " isn't an AFS archive";
                    return false;
                }
                if (Le32(table, 8) > kMostHead)
                {
                    problem = archivePath + "'s table is too large";
                    return false;
                }
                if (!file->Read(0, Le32(table, 8), head) || !ParseArchive(head, file->Size(), archive, problem))
                {
                    problem = archivePath + ": " + (problem.empty() ? "its table can't be read" : problem);
                    return false;
                }
                std::vector<uint8_t> raw;
                if (archive.nameOffset && archive.nameSize >= archive.entries.size() * 48 &&
                    file->Read(archive.nameOffset, archive.entries.size() * 48, raw))
                    for (size_t i = 0; i < archive.entries.size(); ++i)
                    {
                        const char* name = reinterpret_cast<const char*>(&raw[i * 48]);
                        names.push_back(std::string(name, strnlen(name, 32)));
                    }
                return true;
            }

            bool ReadEntry(size_t index, std::vector<uint8_t>& out) const
            {
                return index < archive.entries.size() && file->Read(archive.entries[index].first, archive.entries[index].second, out);
            }

            // The entry named `name` (in any case), or -1.
            int Find(const std::string& name) const
            {
                for (size_t i = 0; i < names.size(); ++i)
                    if (Lower(names[i]) == Lower(name))
                        return int(i);
                return -1;
            }
        };

        // The size of a host file, or 0 if there's none.
        uint64_t FileSize(const std::filesystem::path& path)
        {
            std::error_code error;
            const uint64_t size = std::filesystem::is_regular_file(path, error) ? std::filesystem::file_size(path, error) : 0;
            return error ? 0 : size;
        }

        bool WriteHostFile(const std::filesystem::path& path, const std::vector<uint8_t>& data)
        {
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            const std::filesystem::path partial = path.string() + ".partial";
            {
                std::ofstream file(partial, std::ios::binary | std::ios::trunc);
                file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
                file.close(); // flushed and closed before it's checked: a full disk shows here, not after the rename
                if (!file)
                {
                    std::filesystem::remove(partial, error);
                    return false;
                }
            }
            std::filesystem::rename(partial, path, error);
            return !error;
        }

        // Parses `<archive>:<entry>`, as wertwo.afs:26.
        bool ParseEntry(const std::string& text, std::string& archive, size_t& entry)
        {
            const size_t colon = text.rfind(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 == text.size())
                return false;
            char* end = nullptr;
            const unsigned long value = std::strtoul(text.c_str() + colon + 1, &end, 10);
            if (*end || value > 0xFFFF)
                return false;
            archive = Lower(text.substr(0, colon));
            entry = size_t(value);
            return true;
        }
    }

    bool ParseArchive(std::vector<uint8_t> head, uint64_t size, Archive& archive, std::string& problem)
    {
        problem.clear();
        if (head.size() < 8 || memcmp(head.data(), "AFS\0", 4) != 0)
        {
            problem = "not an AFS archive";
            return false;
        }
        const uint64_t count = Le32(head, 4);
        if (count == 0 || count * 8 + 16 > head.size())
        {
            problem = "its table doesn't fit before its first entry";
            return false;
        }
        archive = {};
        for (uint64_t i = 0; i < count; ++i)
        {
            const uint64_t offset = Le32(head, size_t(8 + i * 8)), length = Le32(head, size_t(12 + i * 8));
            if (offset > size || length > size - offset)
            {
                problem = "an entry lies outside the archive";
                return false;
            }
            archive.entries.push_back({ offset, length });
        }
        archive.nameOffset = Le32(head, size_t(8 + count * 8));
        archive.nameSize = Le32(head, size_t(12 + count * 8));
        // Some archives keep the name table's place just before the first entry's data (read once the table is known to
        // end there).
        if (archive.entries[0].first != head.size())
        {
            problem = "its name table lies outside it";
            return false;
        }
        if (archive.nameOffset == 0 && archive.entries[0].first >= 8)
        {
            archive.nameOffset = Le32(head, size_t(archive.entries[0].first - 8));
            archive.nameSize = Le32(head, size_t(archive.entries[0].first - 4));
        }
        if (archive.nameOffset > size || archive.nameSize > size - archive.nameOffset)
        {
            problem = "its name table lies outside it";
            return false;
        }
        archive.head = std::move(head);
        archive.size = size;
        return true;
    }

    vfs::ComposedFile Repack(const Archive& archive, const std::map<size_t, Replacement>& replacements)
    {
        using Extent = vfs::ComposedFile::Extent;
        vfs::ComposedFile file;
        std::vector<uint8_t> head = archive.head;
        file.memory.resize(head.size());
        uint64_t position = 0;
        const auto add = [&](Extent::From from, uint64_t at, uint64_t length, uint32_t host = 0) {
            if (length)
                file.extents.push_back({ position, length, from, at, host });
            position += length;
        };
        add(Extent::From::kMemory, 0, head.size());
        const auto pad = [&] { add(Extent::From::kZero, 0, AlignUp(position) - position); };
        for (size_t i = 0; i < archive.entries.size(); ++i)
        {
            const auto [offset, size] = archive.entries[i];
            const uint64_t start = position;
            if (const auto it = replacements.find(i); it != replacements.end())
            {
                const Replacement& r = it->second;
                if (r.source)
                {
                    file.sources.push_back(r.source);
                    add(Extent::From::kSource, 0, r.size, uint32_t(file.sources.size() - 1));
                }
                else if (r.file.empty())
                {
                    const uint64_t at = file.memory.size();
                    file.memory.insert(file.memory.end(), r.bytes.begin(), r.bytes.end());
                    add(Extent::From::kMemory, at, r.bytes.size());
                }
                else
                {
                    file.hosts.push_back(r.file);
                    add(Extent::From::kHost, 0, r.size, uint32_t(file.hosts.size() - 1));
                }
            }
            else
                add(Extent::From::kDisc, offset, size);
            SetLe32(head, 8 + i * 8, start);
            SetLe32(head, 12 + i * 8, position - start);
            pad();
        }
        if (archive.nameOffset && archive.nameSize)
        {
            size_t slot = 8 + archive.entries.size() * 8;
            if (Le32(head, slot) == 0)
                slot = head.size() - 8; // the name table's place kept just before the first entry
            SetLe32(head, slot, position);
            SetLe32(head, slot + 4, archive.nameSize);
            add(Extent::From::kDisc, archive.nameOffset, archive.nameSize);
            pad();
        }
        std::copy(head.begin(), head.end(), file.memory.begin());
        file.size = position;
        // What made it, for what's kept about the disc's files as served (netplay's identity): the memory it serves, where
        // each extent comes from and the host files (whose names are the cache's keys), the rest being the disc's own
        // archive.
        patch::Hasher hasher;
        hasher.Update(file.memory.data(), file.memory.size());
        for (const Extent& e : file.extents)
        {
            const uint64_t fields[] = { e.offset, e.length, uint64_t(e.from), e.at, e.host };
            hasher.Update(reinterpret_cast<const uint8_t*>(fields), sizeof(fields));
        }
        for (const std::string& host : file.hosts)
            hasher.Update(reinterpret_cast<const uint8_t*>(host.c_str()), host.size() + 1);
        file.sha = hasher.Finish();
        return file;
    }

    const std::vector<Costume>& Costumes()
    {
        return kDefaults;
    }

    const std::vector<Girl>& Girls()
    {
        return kGirls;
    }

    namespace
    {
        // DOAX2's executable's image (default.xex unpacked: flat, an address A at A - base), and the tables that name its
        // swimsuits, found by their contents as doax2_swimsuit_names.md describes (so that another build's would do).
        // Values are big-endian.
        class Executable
        {
        public:
            explicit Executable(std::vector<uint8_t> image) : m_d(std::move(image))
            {
                if (m_d.size() < 0x400 || m_d[0] != 'M' || m_d[1] != 'Z')
                    return;
                const uint32_t pe = Le32(m_d, 0x3C);
                if (uint64_t(pe) + 0x100 > m_d.size()) // in 64 bits: an offset near 2^32 doesn't wrap
                    return;
                m_base = Le32(m_d, pe + 24 + 28);
                const uint32_t sections = uint32_t(m_d[pe + 6]) | uint32_t(m_d[pe + 7]) << 8;
                const uint32_t optional = uint32_t(m_d[pe + 20]) | uint32_t(m_d[pe + 21]) << 8;
                for (uint32_t k = 0; k < sections; ++k)
                {
                    const size_t at = pe + 24 + optional + k * 40;
                    if (at + 40 > m_d.size())
                        break;
                    if (memcmp(&m_d[at], ".data\0", 6) == 0)
                        m_data = { Le32(m_d, at + 12), Le32(m_d, at + 12) + Le32(m_d, at + 8) };
                }
            }
            bool Valid() const { return m_base != 0; }

            bool Inside(uint32_t a, size_t n = 1) const { return a >= m_base && a - m_base <= m_d.size() && n <= m_d.size() - (a - m_base); }
            uint32_t U32(uint32_t a) const
            {
                if (!Inside(a, 4))
                    return 0;
                const uint8_t* p = &m_d[a - m_base];
                return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
            }
            uint16_t U16(uint32_t a) const
            {
                if (!Inside(a, 2))
                    return 0;
                const uint8_t* p = &m_d[a - m_base];
                return uint16_t(p[0] << 8 | p[1]);
            }
            // A NUL-terminated ASCII string at `a` (at most 512 bytes), or empty.
            std::string CString(uint32_t a) const
            {
                std::string s;
                for (uint32_t k = 0; k < 512 && Inside(a + k); ++k)
                {
                    const char c = char(m_d[a + k - m_base]);
                    if (!c)
                        return s;
                    s.push_back(c);
                }
                return {};
            }
            // A NUL-terminated UTF-16BE string at `a` (at most 2048 characters), as UTF-8.
            std::string WString(uint32_t a) const
            {
                std::string s;
                for (uint32_t k = 0; k < 2048 && Inside(a + 2 * k, 2); ++k)
                {
                    uint32_t c = U16(a + 2 * k);
                    if (!c)
                        return s;
                    if (c >= 0xD800 && c < 0xDC00 && Inside(a + 2 * k + 2, 2))
                    {
                        const uint32_t low = U16(a + 2 * k + 2);
                        if (low >= 0xDC00 && low < 0xE000)
                        {
                            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                            ++k;
                        }
                    }
                    if (c < 0x80)
                        s.push_back(char(c));
                    else if (c < 0x800)
                        s += { char(0xC0 | c >> 6), char(0x80 | (c & 0x3F)) };
                    else if (c < 0x10000)
                        s += { char(0xE0 | c >> 12), char(0x80 | (c >> 6 & 0x3F)), char(0x80 | (c & 0x3F)) };
                    else
                        s += { char(0xF0 | c >> 18), char(0x80 | (c >> 12 & 0x3F)), char(0x80 | (c >> 6 & 0x3F)), char(0x80 | (c & 0x3F)) };
                }
                return {};
            }
            // Every address where `pattern` is, at a multiple of `align`.
            std::vector<uint32_t> FindAll(const std::string& pattern, size_t align) const
            {
                std::vector<uint32_t> found;
                for (auto it = m_d.begin();; ++it)
                {
                    it = std::search(it, m_d.end(), pattern.begin(), pattern.end(), [](uint8_t a, char b) { return a == uint8_t(b); });
                    if (it == m_d.end())
                        return found;
                    if (size_t(it - m_d.begin()) % align == 0)
                        found.push_back(m_base + uint32_t(it - m_d.begin()));
                }
            }
            std::vector<uint32_t> PointersTo(uint32_t a) const
            {
                const std::string word = { char(a >> 24), char(a >> 16), char(a >> 8), char(a) };
                return FindAll(word, 4);
            }
            std::pair<uint32_t, uint32_t> Data() const { return m_data; } // .data's addresses relative to the base
            uint32_t Base() const { return m_base; }
            size_t Size() const { return m_d.size(); }

        private:
            std::vector<uint8_t> m_d;
            uint32_t m_base = 0;
            std::pair<uint32_t, uint32_t> m_data{ 0, 0 };
        };

        constexpr char kPlaceholderPath[] = "D:\\dat\\wear\\dmy_aa_a_m_a\\dmy_aa_a_m_a.tpr";
        constexpr char kPlaceholderName[] = "DMY_AA_A_M_A";
        constexpr uint16_t kSwimsuitCategory = 2;
        constexpr int kEnglish = 1; // a message's languages: Japanese, English, French, German, ... (9)

        // A wear model's code and name, by the wear archive's name and its entry.
        struct Named
        {
            std::string code, name;
        };

        // DOAX2's names for its wear models, from its executable's image: its file table (the wear files' archives,
        // entries and codes), the wear table (each swimsuit item's model for each girl), the item table (each item's
        // name's message) and the message table (English). `wearNames` are the wear archives' name tables (the codes
        // without their variants), which tell its archive numbers apart. Empty if a table isn't found.
        std::map<std::pair<std::string, size_t>, Named> ReadNames(const Executable& x, const std::map<std::string, std::vector<std::string>>& wearNames)
        {
            std::map<std::pair<std::string, size_t>, Named> out;
            if (!x.Valid())
                return out;
            // The file table: the one pointer to the placeholder's path, in a run of pointers to "D:\" paths, after as many
            // words of archive << 24 | entry.
            const std::vector<uint32_t> strings = x.FindAll(std::string(kPlaceholderPath, sizeof(kPlaceholderPath)), 1);
            const std::vector<uint32_t> pointers = strings.size() == 1 ? x.PointersTo(strings[0]) : std::vector<uint32_t>();
            if (pointers.size() != 1)
                return out;
            const auto isPath = [&](uint32_t v) { return x.Inside(v, 3) && x.CString(v).rfind("D:\\", 0) == 0; };
            uint32_t start = pointers[0], end = pointers[0];
            while (isPath(x.U32(start - 4)))
                start -= 4;
            while (isPath(x.U32(end)))
                end += 4;
            const uint32_t count = (end - start) / 4, words = start - 4 * count, placeholder = (pointers[0] - start) / 4;
            struct File
            {
                uint32_t archive = 0, entry = 0;
                std::string code, extension;
            };
            std::map<uint32_t, File> files; // the wear files, by file index
            for (uint32_t i = 0; i < count; ++i)
            {
                const std::string path = x.CString(x.U32(start + 4 * i));
                if (Lower(path).rfind("d:\\dat\\wear\\", 0) != 0)
                    continue;
                const uint32_t v = x.U32(words + 4 * i);
                const std::string file = path.substr(path.rfind('\\') + 1);
                const size_t dot = file.rfind('.');
                files[i] = { v >> 24, v & 0xFFFFFF, file.substr(0, dot), dot == std::string::npos ? std::string() : Lower(file.substr(dot)) };
            }
            // Which archive number is which wear archive: the one whose name table has each entry's code's start.
            std::map<uint32_t, std::string> archives;
            for (const auto& [index, file] : files)
            {
                if (archives.count(file.archive))
                    continue;
                for (const auto& [name, names] : wearNames)
                {
                    const bool all = std::all_of(files.begin(), files.end(), [&](const auto& f) {
                        return f.second.archive != file.archive ||
                            (f.second.entry < names.size() && !names[f.second.entry].empty() && Lower(f.second.code).rfind(Lower(names[f.second.entry]), 0) == 0);
                    });
                    if (all)
                        archives[file.archive] = name;
                }
                if (!archives.count(file.archive))
                    return out;
            }
            // The wear table: the placeholder's pair (.tpr, .cat) in every slot of its first record, the records going on
            // while every slot is a wear .tpr and its .cat.
            const std::string pair = { char(placeholder >> 8), char(placeholder), char((placeholder + 1) >> 8), char(placeholder + 1) };
            uint32_t wear = 0, slots = 0;
            for (const uint32_t at : x.FindAll(pair + pair + pair + pair + pair + pair + pair + pair + pair, 4))
            {
                slots = 9;
                while (x.U16(at + 4 * slots) == placeholder && x.U16(at + 4 * slots + 2) == placeholder + 1)
                    slots++;
                wear = at;
                break;
            }
            if (!wear || slots > 16)
                return out;
            const auto valid = [&](uint32_t tpr, uint32_t cat) {
                const auto t = files.find(tpr), c = files.find(cat);
                return t != files.end() && c != files.end() && t->second.extension == ".tpr" && c->second.extension == ".cat" &&
                    t->second.code == c->second.code;
            };
            uint32_t items = 0;
            for (;; ++items)
            {
                const uint32_t record = wear + 4 * slots * items;
                bool all = x.Inside(record, 4 * slots);
                for (uint32_t s = 0; all && s < slots; ++s)
                    all = valid(x.U16(record + 4 * s), x.U16(record + 4 * s + 2));
                if (!all)
                    break;
            }
            if (!items)
                return out;
            // The item table: in .data, the first run of `items` 32-byte records of the swimsuit category, and the array
            // of pointers to them whose next one isn't a swimsuit's.
            std::vector<uint32_t> records;
            const auto [dataStart, dataEnd] = x.Data();
            for (uint32_t o = dataStart; records.empty() && o + 32 * items <= dataEnd; o += 4)
            {
                uint32_t k = 0;
                while (k < items && x.U16(x.Base() + o + 32 * k) == kSwimsuitCategory)
                    k++;
                if (k < items)
                {
                    o += 32 * k; // none of those can start a run
                    continue;
                }
                for (const uint32_t array : x.PointersTo(x.Base() + o))
                {
                    std::vector<uint32_t> found;
                    for (uint32_t i = 0; i < items; ++i)
                    {
                        const uint32_t r = x.U32(array + 4 * i);
                        if (!x.Inside(r, 32) || x.U16(r) != kSwimsuitCategory)
                            break;
                        found.push_back(r);
                    }
                    const uint32_t next = x.U32(array + 4 * items);
                    if (found.size() == items && !(x.Inside(next, 2) && x.U16(next) == kSwimsuitCategory))
                    {
                        records = std::move(found);
                        break;
                    }
                }
            }
            if (records.empty())
                return out;
            // The message table: the placeholder's name's record (8 pointers to "DMY_AA_A_M_A" after its Japanese one)
            // less the placeholder's message index's records, preferring the copy in .data (the code's).
            const uint32_t placeholderMessage = x.U32(records[0] + 28);
            std::string utf16;
            for (const char c : std::string(kPlaceholderName))
                utf16 += { '\0', c };
            utf16 += { '\0', '\0' };
            uint32_t messages = 0;
            for (const uint32_t s : x.FindAll(utf16, 2))
                for (const uint32_t p : x.PointersTo(s))
                {
                    bool all = x.U32(p - 4) != s;
                    for (uint32_t k = 0; all && k < 8; ++k)
                        all = x.U32(p + 4 * k) == s;
                    if (!all)
                        continue;
                    const uint32_t table = p - 4 - 36 * placeholderMessage;
                    const uint32_t record = p - 4 - x.Base();
                    if (!messages || (record >= dataStart && record < dataEnd))
                        messages = table;
                }
            const auto message = [&](uint32_t m) { return m == 0xFFFFFFFF ? std::string() : x.WString(x.U32(messages + 36 * m + 4 * kEnglish)); };
            if (!messages || message(placeholderMessage) != kPlaceholderName)
                return out;
            // Each model's name: its items' (one, or more where items share a model), in the items' order.
            for (uint32_t k = 0; k < items; ++k)
            {
                const std::string name = message(x.U32(records[k] + 28));
                for (uint32_t s = 0; s < slots; ++s)
                {
                    const File& file = files.at(x.U16(wear + 4 * slots * k + 4 * s));
                    Named& named = out[{ archives.at(file.archive), file.entry }];
                    named.code = file.code;
                    if (named.name.empty())
                        named.name = name;
                    else if (named.name != name && named.name.find(" / " + name) == std::string::npos && named.name.rfind(name + " / ", 0) != 0)
                        named.name += " / " + name;
                }
            }
            return out;
        }
    }

    bool ListSwimsuits(const std::string& iso, std::map<std::string, std::vector<Swimsuit>>& girls, std::string& problem)
    {
        girls.clear();
        problem.clear();
        const auto device = vfs::OpenIsoDevice(iso);
        if (!device)
        {
            problem = "can't read " + iso;
            return false;
        }
        // The girls' DOAX2 bodies, their headers alone.
        DiscArchive bodies;
        if (!bodies.Open(*device, kBodyArchive, problem))
            return false;
        const auto readHeader = [](const DiscArchive& a, size_t entry, std::vector<uint8_t>& out) {
            std::vector<uint8_t> first;
            if (entry >= a.archive.entries.size() || a.archive.entries[entry].second < 16 || !a.file->Read(a.archive.entries[entry].first, 16, first))
                return false;
            const uint64_t size = std::min(tnmodel::HeaderSize(first), a.archive.entries[entry].second);
            return size >= 16 && a.file->Read(a.archive.entries[entry].first, size, out);
        };
        std::vector<std::vector<uint8_t>> bodyHeaders;
        std::vector<const Character*> characters;
        for (const Character& c : kCharacters)
        {
            std::vector<uint8_t> header;
            const int entry = bodies.Find(std::string(c.doax2) + "1.tpr");
            if (entry < 0 || !readHeader(bodies, size_t(entry), header))
            {
                problem = std::string("can't read the DOAX2 body ") + c.doax2 + "1.tpr";
                return false;
            }
            bodyHeaders.push_back(std::move(header));
            characters.push_back(&c);
            girls[c.doa4];
        }
        std::map<std::string, DiscArchive> wear;
        std::map<std::string, std::vector<std::string>> wearNames;
        for (const char* path : kWearArchives)
        {
            if (!wear[path].Open(*device, path, problem))
                return false;
            wearNames[path] = wear[path].names;
        }
        // The names, from the executable (none if it can't be read or its tables aren't found: the codes then).
        std::map<std::pair<std::string, size_t>, Named> names;
        {
            DiscFile xex(*device, "default.xex");
            std::vector<uint8_t> bytes, image;
            if (xex && xex.Read(0, xex.Size(), bytes) && disc::Unpack(bytes, image))
                names = ReadNames(Executable(std::move(image)), wearNames);
            if (names.empty())
                LOG_WARN("Swimsuits: the DOAX2 executable's swimsuit names weren't found");
        }
        for (const char* path : kWearArchives)
        {
            const DiscArchive& a = wear.at(path);
            for (size_t entry = 0; entry < a.archive.entries.size(); ++entry)
            {
                std::vector<uint8_t> header;
                if (!readHeader(a, entry, header))
                    continue;
                const std::vector<bool> fits = tnmodel::Fits(bodyHeaders, header);
                Swimsuit swimsuit;
                swimsuit.entry = std::string(path) + ":" + std::to_string(entry);
                const auto named = names.find({ path, entry });
                swimsuit.code = named != names.end() ? named->second.code : entry < a.names.size() ? a.names[entry] : std::string();
                swimsuit.name = named != names.end() ? named->second.name : std::string();
                if (Lower(swimsuit.code).rfind("dmy_", 0) == 0)
                    continue; // the placeholder, not a swimsuit
                for (const Character& c : kCharacters)
                    if (Lower(swimsuit.code).compare(0, 3, c.doax2) == 0)
                        swimsuit.designer = c.doa4;
                for (size_t g = 0; g < fits.size(); ++g)
                    if (fits[g])
                        girls[characters[g]->doa4].push_back(swimsuit);
            }
        }
        return true;
    }

    bool ParseSwitch(const std::string& value, Request& request, std::string& problem)
    {
        request = {};
        std::vector<std::string> fields;
        for (std::string_view rest = value;;)
        {
            const size_t bar = rest.find('|');
            fields.emplace_back(rest.substr(0, bar));
            if (bar == std::string_view::npos)
                break;
            rest.remove_prefix(bar + 1);
        }
        request.disc = fields[0];
        if (fields.size() == 1)
            fields.push_back("*");
        for (size_t k = 1; k < fields.size(); ++k)
        {
            const size_t equals = fields[k].find('=');
            const std::string which = Lower(fields[k].substr(0, std::min(equals, fields[k].size())));
            const std::string swimsuit = equals == std::string::npos ? std::string() : Lower(fields[k].substr(equals + 1));
            std::string archive;
            size_t entry = 0;
            if (equals != std::string::npos && !ParseEntry(swimsuit, archive, entry))
            {
                problem = "\"" + fields[k] + "\" isn't <costume>=<archive>:<entry>, e.g. kas00=wertwo.afs:26";
                return false;
            }
            bool any = false;
            for (const Costume& c : kDefaults)
                if (which == "*" || which == c.name || (which.size() == 3 && which.compare(0, 3, c.name, 3) == 0))
                {
                    request.wearing[c.name] = swimsuit.empty() ? c.swimsuit : swimsuit;
                    any = true;
                }
            const Character* character = CharacterOf(which);
            if (!any && which.size() == 5 && which[4] == 'a' && !swimsuit.empty() && character && character->budget)
            {
                request.heads[which] = swimsuit;
                any = true;
            }
            if (!any)
            {
                problem = "\"" + which + "\" is none of the nine girls' costumes (kas00, ...), girls (kas, ...), * or head models (kasaa=chr.afs:22)";
                return false;
            }
        }
        return true;
    }

    Whole HashWhole(const std::function<bool(uint64_t at, void* buffer, uint32_t length)>& read, uint64_t size, const std::array<uint8_t, 32>& sha,
        uint64_t& done, uint64_t total, const Progress& progress)
    {
        // DEBUG_DISC_CHECK_DELAY=<ms> (development): each piece waits that long first, as a slow drive would make it.
        static const int delay = [] {
            const char* setting = std::getenv(GAME_PREFIX "_DEBUG_DISC_CHECK_DELAY");
            return setting ? std::clamp(std::atoi(setting), 0, 60000) : 0;
        }();
        constexpr uint32_t kPiece = 8u << 20;
        std::vector<uint8_t> buffer(size_t(std::min<uint64_t>(kPiece, size)));
        patch::Hasher hasher;
        for (uint64_t at = 0; at < size; at += kPiece)
        {
            if (delay)
                std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            if (progress && !progress(done, total))
                return Whole::kStopped;
            const uint32_t length = uint32_t(std::min<uint64_t>(kPiece, size - at));
            if (!read(at, buffer.data(), length))
                return Whole::kUnreadable;
            hasher.Update(buffer.data(), length);
            done += length;
        }
        // All of the check's, hashed: a stop asked for then is a stop too, so that a check stopped in its last piece keeps
        // nothing either (review r8b, N1).
        if (progress && done == total && !progress(done, total))
            return Whole::kStopped;
        return hasher.Finish() == sha ? Whole::kSame : Whole::kOther;
    }

    DiscCheck CheckDisc(const std::string& iso, const std::string& dataDirectory, std::string* identity, const Progress& progress, bool remember)
    {
        // Out of memory reading a damaged image is an image that can't be read, not the end of the caller's thread (the
        // launcher's window, the game's main thread).
        try
        {
            std::error_code error;
            if (iso.empty() || !std::filesystem::is_regular_file(iso, error))
                return DiscCheck::kMissing;
            // Read once: then the data directory remembers it, by the image's path, size and time. (What an older runtime
            // remembered, before the archives were checked whole, is another identity: checked again, and replaced.)
            if (disc::Remembered(dataDirectory, iso, "doax2") == KnownIdentity())
            {
                if (identity)
                    *identity = KnownIdentity();
                return DiscCheck::kOk;
            }
            const auto device = vfs::OpenIsoDevice(iso);
            if (!device)
                return DiscCheck::kUnreadable;
            // First the executable and the archives' tables, a few megabytes: another game's disc image, or another
            // region's or version's, is refused at once.
            DiscFile xex(*device, "default.xex");
            std::vector<DiscArchive> archives(std::size(kDiscArchives));
            bool same = true;
            std::string problem;
            for (size_t k = 0; k < archives.size(); ++k)
            {
                if (!archives[k].Open(*device, kDiscArchives[k].path, problem))
                    return DiscCheck::kOtherGame;
                same = same && patch::Hash(archives[k].archive.head.data(), archives[k].archive.head.size()) == FromHex(kDiscTables[k]);
            }
            // At most 256 MB, as DOA4's own disc's executable is read (disc::ReadExecutable).
            std::vector<uint8_t> bytes;
            if (!xex || xex.Size() == 0 || xex.Size() > (256u << 20) || !xex.Read(0, xex.Size(), bytes))
                return DiscCheck::kOtherGame;
            if (!same || patch::Hash(bytes.data(), bytes.size()) != FromHex(kDiscXex))
                return DiscCheck::kOtherDisc;
            // Then those archives whole: kDiscName's executable and tables over other bytes are a damaged dump (or one
            // changed), whose models the converter isn't to read. A read that fails is an image that can't be read (a
            // drive gone, a bad sector), not a damaged one.
            const auto start = std::chrono::steady_clock::now();
            const uint64_t total = TotalOf(kDiscArchives);
            uint64_t read = 0;
            for (size_t k = 0; k < archives.size(); ++k)
            {
                switch (IsWhole(*archives[k].file, kDiscArchives[k], read, total, progress))
                {
                case Whole::kSame:
                    continue;
                case Whole::kStopped:
                    LOG_INFO("Swimsuits: the check of %s stopped (%llu bytes of %llu read)", iso.c_str(), (unsigned long long)read,
                        (unsigned long long)total);
                    return DiscCheck::kStopped;
                case Whole::kUnreadable:
                    LOG_WARN("Swimsuits: a read of %s's %s failed (%llu bytes of the archives read)", iso.c_str(), kDiscArchives[k].path,
                        (unsigned long long)read);
                    return DiscCheck::kUnreadable;
                case Whole::kOther:
                    LOG_WARN("Swimsuits: %s's %s isn't %s's (%llu bytes of the archives read)", iso.c_str(), kDiscArchives[k].path, kDiscName,
                        (unsigned long long)read);
                    return DiscCheck::kDamaged;
                }
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            LOG_INFO("Swimsuits: %s checked whole, once: its chr.afs, werone.afs and wertwo.afs (%.0f MB) in %.2f s (%.0f MB/s)", iso.c_str(),
                read / 1e6, seconds, read / 1e6 / std::max(seconds, 1e-3));
            if (remember)
                RememberDisc(iso, dataDirectory);
            if (identity)
                *identity = KnownIdentity();
            return DiscCheck::kOk;
        }
        catch (const std::exception&)
        {
            return DiscCheck::kUnreadable;
        }
    }

    void RememberDisc(const std::string& iso, const std::string& dataDirectory)
    {
        // (The file as it is when it remembers it already: a check from what's remembered writes nothing.)
        if (disc::Remembered(dataDirectory, iso, "doax2") != KnownIdentity())
            disc::Remember(dataDirectory, iso, "doax2", KnownIdentity());
    }

    CostumeCheck CheckCostumes(const std::string& discImage, const std::string& dataDirectory, const vfs::ComposedFiles& files, std::string& problem,
        const Progress& progress)
    {
        problem.clear();
        try
        {
            const bool composed = std::any_of(std::begin(kCostumes), std::end(kCostumes), [&](const WholeArchive& w) { return files.count(w.path) != 0; });
            std::unique_ptr<vfs::Device> device; // opened only if they aren't remembered checked
            std::vector<std::unique_ptr<DiscFile>> opened;
            return CheckCostumeFiles(discImage, dataDirectory, composed,
                [&](const char* path, std::string& problem) -> const DiscFile* {
                    if (!device && !(device = vfs::OpenIsoDevice(discImage, files)))
                    {
                        problem = DiscImage(discImage, GAME_TITLE, "can't be read.");
                        return nullptr;
                    }
                    auto file = std::make_unique<DiscFile>(*device, path);
                    if (!*file)
                    {
                        // A costume archive not on it: not the disc's.
                        LOG_WARN("Swimsuits: %s has no %s", discImage.c_str(), path);
                        problem = DiscImage(discImage, GAME_TITLE, "is corrupted.");
                        return nullptr;
                    }
                    opened.push_back(std::move(file));
                    return opened.back().get();
                },
                problem, progress);
        }
        catch (const std::exception&)
        {
            // Out of memory reading a damaged image, as CheckDisc takes it: one that can't be read.
            problem = DiscImage(discImage, GAME_TITLE, "can't be read.");
            return CostumeCheck::kUnreadable;
        }
    }

    std::string CantBeWorn(const std::string& problem)
    {
        return problem + "\n\nTurn DOAX2 Costumes off in the launcher's Options to play without them.";
    }

    std::string Problem(DiscCheck check, const std::string& iso)
    {
        switch (check)
        {
        case DiscCheck::kOk:
            return {};
        case DiscCheck::kMissing:
            return CantBeEnabled("the Dead or Alive Xtreme 2 disc image is missing.");
        case DiscCheck::kUnreadable:
            // Not a disc image the runtime reads, or one a read of failed part way (kUnreadable doesn't tell them apart):
            // true of both.
            return DiscImage(iso, "Dead or Alive Xtreme 2", "couldn't be read.");
        case DiscCheck::kOtherGame:
        case DiscCheck::kOtherDisc:
            // Another game's, or another region's or version's (or one damaged where the first stage reads).
            if (!There(iso))
                return Problem(DiscCheck::kMissing, iso);
            return CantBeEnabled(std::string("the selected file isn't a ") + kDiscName + " disc image.");
        case DiscCheck::kDamaged:
            return DiscImage(iso, "Dead or Alive Xtreme 2", "is corrupted.");
        case DiscCheck::kStopped:
            // Not the player's to see (the launcher's Options window shows nothing for a check it stopped), but never
            // empty, so that no caller takes it for a disc image that passed.
            return CantBeEnabled("the check of the Dead or Alive Xtreme 2 disc image was stopped.");
        }
        return {};
    }

    struct Worn::Open
    {
        std::vector<uint8_t> bytes;
        HANDLE file = INVALID_HANDLE_VALUE; // the bytes are this file's instead
        std::function<bool(uint64_t, void*, uint32_t)> read; // or read with this
        uint64_t size = 0;
        std::shared_ptr<const Open> catalog; // a model's catalog, or null (the catalog of key "")
        ~Open()
        {
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
        }

        // Opens a model's or a catalog's bytes; false if its file can't be opened.
        bool Take(std::vector<uint8_t>&& from, const std::string& path, uint64_t length, std::function<bool(uint64_t, void*, uint32_t)>&& reader)
        {
            if (reader)
            {
                read = std::move(reader);
                size = length;
                return true;
            }
            if (!path.empty())
            {
                // Shared for deleting, as the disc device opens the cache's files, so that a cache being cleared doesn't fail.
                file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
                LARGE_INTEGER fileSize{};
                const bool ok = file != INVALID_HANDLE_VALUE && GetFileSizeEx(file, &fileSize);
                size = ok ? uint64_t(fileSize.QuadPart) : 0;
                return ok;
            }
            size = from.size();
            bytes = std::move(from);
            return true;
        }

        // Its bytes `at` on into `out`, then zeros to `length`.
        bool ReadInto(uint64_t at, uint8_t* out, uint32_t length) const
        {
            const uint32_t part = at < size ? uint32_t(std::min<uint64_t>(length, size - at)) : 0;
            if (part && read)
            {
                if (!read(at, out, part))
                    return false;
            }
            else if (part && file != INVALID_HANDLE_VALUE)
            {
                OVERLAPPED overlapped{};
                overlapped.Offset = DWORD(at);
                overlapped.OffsetHigh = DWORD(at >> 32);
                DWORD got = 0;
                if (!ReadFile(file, out, part, &got, &overlapped) || got != part)
                    return false;
            }
            else if (part)
                memcpy(out, bytes.data() + at, part);
            memset(out + part, 0, length - part);
            return true;
        }
    };

    Worn::~Worn() = default;

    bool Worn::Read(uint64_t at, void* buffer, uint32_t length)
    {
        if (at > m_size || length > m_size - at)
            return false;
        auto* out = static_cast<uint8_t*>(buffer);
        const uint8_t* destination = out - at;
        std::shared_ptr<const Open> model;
        // A load's start chooses its model; its later pieces find it by their destination.
        std::string chosen;
        bool start = false;
        {
            std::lock_guard lock(m_lock);
            auto load = std::find_if(m_loads.begin(), m_loads.end(), [&](const Load& l) { return l.destination == destination; });
            if (at != 0 && load != m_loads.end())
                model = load->model;
            else
                start = true;
        }
        double waited = 0;
        std::string waitedFor;
        if (start)
        {
            chosen = m_choose ? m_choose(destination) : std::string();
            std::unique_lock lock(m_lock);
            // A model expected (being converted on another thread): the load waits for it here, on the thread reading (the
            // game's read thread), as a slow disc's read would, rather than the game's main thread waiting.
            if (m_expected.count(chosen))
            {
                const auto begin = std::chrono::steady_clock::now();
                m_settled.wait_for(lock, std::chrono::seconds(30), [&] { return !m_expected.count(chosen); });
                waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                waitedFor = chosen;
            }
            auto found = m_models.find(chosen);
            if (found == m_models.end())
            {
                chosen.clear();
                found = m_models.find(chosen);
            }
            model = found == m_models.end() ? nullptr : found->second;
            m_loads.erase(std::remove_if(m_loads.begin(), m_loads.end(), [&](const Load& l) { return l.destination == destination; }), m_loads.end());
            if (m_loads.size() >= 8)
                m_loads.erase(m_loads.begin());
            m_loads.push_back({ destination, model, chosen });
            Touch(chosen);
        }
        if (!waitedFor.empty())
            LOG_INFO("Swimsuits: a load waited %.1f ms for %s%s", waited, waitedFor.c_str(), chosen.empty() ? ", not ready: its own model" : "");
        if (start && m_served)
            m_served(destination, chosen);
        if (!model)
        {
            memset(out, 0, length);
            return true;
        }
        return model->ReadInto(at, out, length);
    }

    bool Worn::Put(const std::string& key, Model model)
    {
        auto open = std::make_shared<Open>();
        bool ok = open->Take(std::move(model.bytes), model.file, model.size, std::move(model.read));
        Part& catalog = model.catalog;
        if (ok && (catalog.size || !catalog.bytes.empty() || !catalog.file.empty()))
        {
            auto opened = std::make_shared<Open>();
            ok = opened->Take(std::move(catalog.bytes), catalog.file, catalog.size, std::move(catalog.read));
            open->catalog = std::move(opened);
        }
        ok = ok && open->size <= m_size;
        {
            std::lock_guard lock(m_lock);
            m_expected.erase(key);
            ok = ok && (!open->catalog || !m_catalogSize || open->catalog->size <= m_catalogSize);
            if (ok)
            {
                m_models[key] = std::move(open);
                Touch(key);
                // The models of key "" and the four put on or chosen last stay (a load under way keeps its own).
                const auto keyed = [](const std::string& k) { return !k.empty(); };
                while (std::count_if(m_recent.begin(), m_recent.end(), keyed) > 4)
                {
                    const auto old = std::find_if(m_recent.begin(), m_recent.end(), keyed);
                    m_models.erase(*old);
                    m_stamps.erase(*old);
                    m_recent.erase(old);
                }
            }
        }
        m_settled.notify_all();
        return ok;
    }

    void Worn::Touch(const std::string& key)
    {
        static std::atomic<uint64_t> clock{ 0 }; // shared by every Worn
        m_recent.erase(std::remove(m_recent.begin(), m_recent.end(), key), m_recent.end());
        m_recent.push_back(key);
        m_stamps[key] = ++clock;
    }

    std::vector<std::pair<uint64_t, std::string>> Worn::Kept() const
    {
        std::lock_guard lock(m_lock);
        std::vector<std::pair<uint64_t, std::string>> out;
        for (const auto& [key, model] : m_models)
            if (!key.empty())
            {
                const auto stamp = m_stamps.find(key);
                out.push_back({ stamp == m_stamps.end() ? 0 : stamp->second, key });
            }
        return out;
    }

    void Worn::Drop(const std::string& key)
    {
        std::lock_guard lock(m_lock);
        m_models.erase(key);
        m_stamps.erase(key);
        m_recent.erase(std::remove(m_recent.begin(), m_recent.end(), key), m_recent.end());
    }

    bool Worn::Has(const std::string& key) const
    {
        std::lock_guard lock(m_lock);
        return m_models.count(key) != 0;
    }

    bool Worn::Expect(const std::string& key)
    {
        std::lock_guard lock(m_lock);
        if (m_models.count(key))
        {
            Touch(key);
            return false;
        }
        return m_expected.insert(key).second;
    }

    void Worn::Abandon(const std::string& key)
    {
        {
            std::lock_guard lock(m_lock);
            m_expected.erase(key);
        }
        m_settled.notify_all();
    }

    // A carrier's catalog entry, read where the game reads it (Worn::Catalogs).
    class Worn::CatalogSource : public vfs::ExtentSource
    {
    public:
        CatalogSource(std::shared_ptr<Worn> worn, uint64_t size, ModelOf modelOf, CatalogServed served)
            : m_worn(std::move(worn)), m_size(size), m_modelOf(std::move(modelOf)), m_served(std::move(served))
        {
        }
        uint64_t Size() const override { return m_size; }
        bool Read(uint64_t at, void* buffer, uint32_t length) override
        {
            if (at > m_size || length > m_size - at)
                return false;
            auto* out = static_cast<uint8_t*>(buffer);
            // A load's start (its read from the catalog's start) finds the model it goes with by where its bytes land.
            const uint8_t* model = at == 0 && m_modelOf ? m_modelOf(out) : nullptr;
            return m_worn->ReadCatalog(model, at == 0, at, out, length, m_size, m_served);
        }

    private:
        std::shared_ptr<Worn> m_worn;
        uint64_t m_size;
        ModelOf m_modelOf;
        CatalogServed m_served;
    };

    std::shared_ptr<vfs::ExtentSource> Worn::Catalogs(std::shared_ptr<Worn> worn, uint64_t size, ModelOf modelOf, CatalogServed served)
    {
        {
            std::lock_guard lock(worn->m_lock);
            worn->m_catalogSize = size;
        }
        return std::make_shared<CatalogSource>(std::move(worn), size, std::move(modelOf), std::move(served));
    }

    bool Worn::ReadCatalog(const uint8_t* modelDestination, bool start, uint64_t at, uint8_t* out, uint32_t length, uint64_t size,
        const CatalogServed& served)
    {
        const uint8_t* destination = out - at;
        std::shared_ptr<const Open> model, catalog;
        std::string key;
        bool own = false;
        {
            std::lock_guard lock(m_lock);
            auto load = std::find_if(m_catalogLoads.begin(), m_catalogLoads.end(), [&](const Load& l) { return l.destination == destination; });
            if (!start && load != m_catalogLoads.end())
                model = load->model, key = load->key;
            else
            {
                // The model the latest load into the same slot's body buffer got (a load's pieces keep it, whatever is
                // chosen or put on since), else none: the catalog of key "".
                const auto modelLoad = std::find_if(m_loads.rbegin(), m_loads.rend(), [&](const Load& l) { return modelDestination && l.destination == modelDestination; });
                if (modelLoad != m_loads.rend())
                    model = modelLoad->model, key = modelLoad->key;
                m_catalogLoads.erase(std::remove_if(m_catalogLoads.begin(), m_catalogLoads.end(), [&](const Load& l) { return l.destination == destination; }),
                    m_catalogLoads.end());
                if (m_catalogLoads.size() >= 8)
                    m_catalogLoads.erase(m_catalogLoads.begin());
                m_catalogLoads.push_back({ destination, model, key });
            }
            own = model && model->catalog;
            if (own)
                catalog = model->catalog;
            else if (const auto plain = m_models.find(""); plain != m_models.end())
                catalog = plain->second->catalog;
        }
        if (start && served)
            served(destination, key, own);
        if (catalog && catalog->size > size)
            return false;
        if (!catalog)
        {
            memset(out, 0, length);
            return true;
        }
        return catalog->ReadInto(at, out, length);
    }

    namespace
    {
        // A costume dressed: its model and its catalog (the frame's with the swimsuit's physics and the breast motion; in
        // another costume's frame without either, the frame's; else none, size 0: the costume's own), from the cache's
        // files or memory.
        struct Dressed
        {
            Replacement model, catalog;
            bool framed = false;                  // in another costume's frame, with its catalog
            uint64_t budget = 0;                  // the most its model may be
            const DiscArchive* archive = nullptr; // DOA4's archive that has the costume
            int modelEntry = -1, catalogEntry = -1;
            bool converted = false; // rather than found in the cache
            double seconds = 0;     // converting
            bool settled = false;   // failed for good: the converter refused it, or its model's too large (not a read)
        };

        // Dresses costumes: both discs (DOAX2's opened only to convert), their archives as needed, and the inputs read,
        // kept while they're of one of the two girls dressed last. Compose's, then the wardrobe's (Choosing them in the
        // game).
        class Dresser
        {
        public:
            Dresser(std::string doax2Disc, std::string discImage, std::string dataDirectory, vfs::ComposedFiles files)
                : m_doax2Disc(std::move(doax2Disc)), m_discImage(std::move(discImage)), m_files(std::move(files)),
                  m_cacheFolder(dataDirectory + "/cache/swimsuits"), m_dataDirectory(std::move(dataDirectory))
            {
            }

            // Checks the DOAX2 disc (once, then remembered), opens DOA4's, and checks its costume archives (once, then
            // remembered): the conversions read nothing of either disc but what's checked.
            bool Open(std::string& problem)
            {
                if (const DiscCheck check = CheckDisc(m_doax2Disc, m_dataDirectory, &m_doax2Identity); check != DiscCheck::kOk)
                {
                    problem = Problem(check, m_doax2Disc);
                    return false;
                }
                // From here on, a problem is DOA4's disc image's, told as CheckCostumes tells it.
                if (!(m_doa4 = vfs::OpenIsoDevice(m_discImage, m_files)))
                {
                    problem = DiscImage(m_discImage, GAME_TITLE, "can't be read.");
                    return false;
                }
                // DOA4's identity: its costume archives' tables, as served.
                patch::Hasher hasher;
                for (const char* path : kCostumeArchives)
                {
                    const DiscArchive* a = Archive(false, path, problem);
                    if (!a)
                    {
                        // Not on it, or not an AFS archive: not the disc's (what Archive found, in the log).
                        LOG_WARN("Swimsuits: %s: %s", m_discImage.c_str(), problem.c_str());
                        problem = DiscImage(m_discImage, GAME_TITLE, "is corrupted.");
                        return false;
                    }
                    hasher.Update(a->archive.head.data(), a->archive.head.size());
                }
                m_doa4Identity = patch::Hex(hasher.Finish());
                // Whether DOA4's costume archives, as served, are the disc's whole (kCostumes), as CheckDisc checks
                // DOAX2's: everything of DOA4's the conversions read (Find's carriers, frames and Tina's hands, CountHeads'
                // heads) is in them. Once a disc image, as the launcher's Options window checks them too (CheckCostumes).
                const bool composed = std::any_of(std::begin(kCostumes), std::end(kCostumes), [&](const WholeArchive& w) { return m_files.count(w.path) != 0; });
                const auto file = [&](const char* path, std::string& problem) -> const DiscFile* {
                    // (Opened above already: Archive has them.)
                    const DiscArchive* a = Archive(false, path, problem);
                    if (!a)
                        problem = DiscImage(m_discImage, GAME_TITLE, "is corrupted.");
                    return a ? a->file.get() : nullptr;
                };
                // Out of memory reading them (an 8 MB buffer), as CheckCostumes takes it: a disc image that can't be read,
                // the game's start told so rather than ended (review r8b, N6).
                try
                {
                    return CheckCostumeFiles(m_discImage, m_dataDirectory, composed, file, problem, {}) == CostumeCheck::kOk;
                }
                catch (const std::exception&)
                {
                    problem = DiscImage(m_discImage, GAME_TITLE, "can't be read.");
                    return false;
                }
            }

            const DiscArchive* Archive(bool doax2Disc, const std::string& path, std::string& problem)
            {
                const std::string key = (doax2Disc ? "doax2:" : "doa4:") + path;
                if (const auto it = m_archives.find(key); it != m_archives.end())
                    return &it->second;
                if (doax2Disc && !m_doax2 && !(m_doax2 = vfs::OpenIsoDevice(m_doax2Disc)))
                {
                    problem = "can't read " + m_doax2Disc;
                    return nullptr;
                }
                DiscArchive a;
                if (!a.Open(doax2Disc ? *m_doax2 : *m_doa4, path, problem))
                    return nullptr;
                return &m_archives.emplace(key, std::move(a)).first->second;
            }

            // The costume's model and catalog: the archive that has them and their entries.
            bool Find(const std::string& name, const DiscArchive*& archive, int& model, int& catalog, std::string& problem)
            {
                for (const char* path : kCostumeArchives)
                {
                    const DiscArchive* a = Archive(false, path, problem);
                    if (a && (model = a->Find(name + ".tpr")) >= 0 && (catalog = a->Find(name + ".cat")) >= 0)
                    {
                        archive = a;
                        return true;
                    }
                }
                problem = "the disc has no costume " + name;
                return false;
            }

            // An input, read once (while it's of one of the two girls dressed last: two players may be choosing).
            const std::vector<uint8_t>* Input(const DiscArchive& a, size_t entry, const std::string& id)
            {
                const std::string key = m_girl + "|" + id;
                if (const auto it = m_inputs.find(key); it != m_inputs.end())
                    return &it->second;
                std::vector<uint8_t> bytes;
                if (!a.ReadEntry(entry, bytes))
                    return nullptr;
                return &m_inputs.emplace(key, std::move(bytes)).first->second;
            }

            // Whether `path` is one of the DOAX2 archives CheckDisc checks whole: the only ones the conversions read
            // (DEBUG_SWIMSUIT can name no other).
            static bool Checked(const std::string& path)
            {
                return std::any_of(std::begin(kDiscArchives), std::end(kDiscArchives), [&](const WholeArchive& w) { return path == w.path; });
            }

            // DOAX2's archive and entry, as `<archive>:<entry>`: read each time (a swimsuit is converted once, and a girl
            // may be shown hundreds), into a buffer the next call reuses.
            const std::vector<uint8_t>* Doax2Entry(const std::string& text, std::string& problem)
            {
                std::string path;
                size_t entry = 0;
                if (!ParseEntry(text, path, entry))
                    return nullptr;
                if (!Checked(path))
                {
                    problem = path + " isn't one of the archives checked (chr.afs, werone.afs and wertwo.afs)";
                    return nullptr;
                }
                const DiscArchive* source = Archive(true, path, problem);
                return source && source->ReadEntry(entry, m_entry) ? &m_entry : nullptr;
            }

            // A DOAX2 swimsuit's catalog, the wear archive's entry after its model's (its physics), or null if that isn't
            // one; into a buffer the next call reuses.
            const std::vector<uint8_t>* Doax2Catalog(const std::string& text)
            {
                std::string path, ignored;
                size_t entry = 0;
                const DiscArchive* source = ParseEntry(text, path, entry) && Checked(path) ? Archive(true, path, ignored) : nullptr;
                if (!source || entry + 1 >= source->archive.entries.size() || !source->ReadEntry(entry + 1, m_catalogEntry) ||
                    m_catalogEntry.size() < 4 || memcmp(m_catalogEntry.data(), "CAT\0", 4) != 0)
                    return nullptr;
                return &m_catalogEntry;
            }

            // The most skirt rings any of a girl's heads has (the head's catalog's type 2, beside the body's in its loader
            // slot: La Mariposa's lisCA and lisFA have six), the most chains (type 1: a slot holds 128, the body's and the
            // head's; Christie's criAA has 30), and the most swinging pieces (type 0, whose states lie where a slot's rings
            // past its array of 8 would: Lei Fang's ornament heads have two; with none, the slot has room for 14 rings,
            // Milestone 27), counted once a girl: her heads are the catalogs named her prefix and two letters (kasAA.cat).
            int HeadRings(const std::string& girl)
            {
                CountHeads(girl);
                return m_headRings[girl];
            }
            int HeadChains(const std::string& girl)
            {
                CountHeads(girl);
                return m_headChains[girl];
            }
            int HeadPieces(const std::string& girl)
            {
                CountHeads(girl);
                return m_headPieces[girl];
            }
            void CountHeads(const std::string& girl)
            {
                if (m_headRings.count(girl))
                    return;
                int rings = 0, chains = 0, pieces = 0, heads = 0;
                std::string ignored;
                for (const char* path : kCostumeArchives)
                    if (const DiscArchive* a = Archive(false, path, ignored))
                        for (size_t entry = 0; entry < a->names.size(); ++entry)
                        {
                            const std::string name = Lower(a->names[entry]);
                            std::vector<uint8_t> bytes;
                            if (name.size() == 9 && name.compare(0, 3, girl) == 0 && std::isalpha(uint8_t(name[3])) && std::isalpha(uint8_t(name[4])) &&
                                name.compare(5, 4, ".cat") == 0 && a->ReadEntry(entry, bytes))
                            {
                                rings = std::max(rings, tnmodel::Rings(bytes));
                                chains = std::max(chains, tnmodel::Chains(bytes));
                                pieces = std::max(pieces, tnmodel::Pieces(bytes));
                                heads++;
                            }
                        }
                m_headRings[girl] = rings;
                m_headChains[girl] = chains;
                m_headPieces[girl] = pieces;
                LOG_INFO("Swimsuits: %s's %d heads have at most %d skirt rings, %d chains and %d swinging pieces", girl.c_str(), heads, rings,
                    chains, pieces);
            }

            // The cache: each model by what made it, so that a start finds it without reading its inputs: the converter's
            // version and options, the costume, its swimsuit, and both discs' identities. A costume that goes into another's
            // frame is served with the frame's catalog, kept beside it (<stem>.cat), written first: the model is there only
            // once its catalog is. A costume that's its own frame has a catalog of its own (<stem>.own.cat) where the
            // swimsuit's physics or the breast motion came with it (Milestones 9 and 10), else the disc's.
            std::string Stem(const std::string& name, const std::string& what) const
            {
                patch::Hasher key;
                const std::string text = what + "|" + name + "|" + m_doa4Identity + "|" + m_doax2Identity;
                key.Update(reinterpret_cast<const uint8_t*>(text.data()), text.size());
                return m_cacheFolder + "/" + name + "-" + patch::Hex(key.Finish()).substr(0, 16);
            }

            // Dresses the costume in the swimsuit: from the cache, or converted and, with `keep`, written into it (else
            // served from memory). The cache's files it serves go into Used.
            bool Dress(const std::string& costume, const std::string& swimsuit, bool keep, Dressed& out, std::string& problem)
            {
                out = {};
                const auto fail = [&](const std::string& why) {
                    problem = why;
                    return false;
                };
                const Character* character = CharacterOf(costume);
                if (!character || !Find(costume, out.archive, out.modelEntry, out.catalogEntry, problem))
                    return fail(problem.empty() ? "no costume " + costume : problem);
                if (m_files.count(Lower(out.archive->path)))
                    return fail(out.archive->path + " is already served composed (by a version patch)");
                const bool ownHands = std::any_of(std::begin(kOwnHands), std::end(kOwnHands), [&](const char* c) { return costume == c; });
                const auto handsFrom = std::find_if(std::begin(kHandsFrom), std::end(kHandsFrom), [&](const HandsFrom& h) { return costume == h.costume; });
                const std::string donorName = handsFrom != std::end(kHandsFrom) ? handsFrom->donor : "";
                const std::string stem = Stem(costume, "tnmodel " + std::to_string(tnmodel::kVersion) + " wearing " + swimsuit + " frame " +
                    (character->frame ? character->frame : "-") + " budget " + std::to_string(character->budget) + " whole " +
                    std::to_string(kWholeBuffer) + " own hands " + std::to_string(ownHands) + " catalogs " +
                    std::to_string(character->catalogShare) + " " + std::to_string(kWholeCatalogs) + " " + std::to_string(tnmodel::kClothWork) +
                    (donorName.empty() ? "" : " hands from " + donorName));
                const std::string modelPath = stem + ".tpr", catalogPath = stem + ".cat", ownCatalogPath = stem + ".own.cat";
                bool carriesHead = false; // its own frame, with the whole buffer
                // Serves the bytes from the cache's file `path`, if it's there (or written), else from memory.
                const auto serve = [&](const std::string& path, std::vector<uint8_t>&& bytes, bool written) {
                    Replacement r;
                    r.size = bytes.size();
                    if (written)
                    {
                        r.file = path;
                        m_used.insert(Lower(std::filesystem::path(path).filename().string()));
                    }
                    else
                        r.bytes = std::move(bytes);
                    return r;
                };
                if (const uint64_t size = FileSize(modelPath); size >= 16)
                {
                    out.model.file = modelPath;
                    out.model.size = size;
                    m_used.insert(Lower(std::filesystem::path(modelPath).filename().string()));
                    if (const uint64_t catalogSize = FileSize(catalogPath))
                    {
                        out.framed = true;
                        out.catalog.file = catalogPath;
                        out.catalog.size = catalogSize;
                        m_used.insert(Lower(std::filesystem::path(catalogPath).filename().string()));
                    }
                    else if (const uint64_t ownSize = FileSize(ownCatalogPath))
                    {
                        out.catalog.file = ownCatalogPath;
                        out.catalog.size = ownSize;
                        m_used.insert(Lower(std::filesystem::path(ownCatalogPath).filename().string()));
                    }
                    // Without the frame's catalog it's its own frame: its girl's, or one that carries its head.
                    carriesHead = !out.framed && (!character->frame || costume != character->frame);
                    LOG_TRACE("Swimsuits: %s wears %s (from the cache, %s)", costume.c_str(), swimsuit.c_str(), modelPath.c_str());
                }
                else
                {
                    // A third girl's inputs replace those of the girl dressed before last: those of the two dressed last
                    // stay, for their next swimsuits.
                    if (m_girl != character->doa4)
                    {
                        for (auto it = m_inputs.begin(); it != m_inputs.end();)
                            it = it->first.rfind(m_girl + "|", 0) == 0 ? std::next(it) : m_inputs.erase(it);
                        m_girl = character->doa4;
                    }
                    const std::vector<uint8_t>* costumeCat = Input(*out.archive, size_t(out.catalogEntry), costume + ".cat");
                    if (!costumeCat)
                        return fail("can't read " + costume + ".cat from " + out.archive->path);
                    // A costume that carries its head is its own frame, with the whole buffer; the others go into their girl's.
                    carriesHead = tnmodel::CarriesHead(*costumeCat);
                    if (!carriesHead && !character->frame)
                        return fail(costume + " has a head model, and " + character->doa4 + "'s costumes have no frame for one");
                    const std::string frameName = carriesHead ? costume : character->frame;
                    const DiscArchive* frameArchive = nullptr;
                    int frameModel = -1, frameCatalog = -1;
                    if (!Find(frameName, frameArchive, frameModel, frameCatalog, problem))
                        return false;
                    tnmodel::Options options;
                    options.hands = !carriesHead || ownHands;
                    options.budget = carriesHead ? kWholeBuffer : character->budget;
                    const std::vector<uint8_t>* frameTpr = Input(*frameArchive, size_t(frameModel), frameName + ".tpr");
                    const std::vector<uint8_t>* frameCat = Input(*frameArchive, size_t(frameCatalog), frameName + ".cat");
                    if (!frameTpr || !frameCat)
                        return fail("can't read the costume " + frameName + " from " + frameArchive->path);
                    // The swimsuit, and the character's DOAX2 body.
                    const DiscArchive* bodies = Archive(true, kBodyArchive, problem);
                    if (!bodies)
                        return fail("the DOAX2 disc image: " + problem);
                    const int bodyEntry = bodies->Find(std::string(character->doax2) + "1.tpr");
                    const std::vector<uint8_t>* body =
                        bodyEntry < 0 ? nullptr : Input(*bodies, size_t(bodyEntry), std::string("doax2:") + character->doax2 + "1.tpr");
                    if (!body)
                        return fail(std::string("can't read the DOAX2 body ") + character->doax2 + "1.tpr");
                    const std::vector<uint8_t>* suit = Doax2Entry(swimsuit, problem);
                    if (!suit)
                        return fail("can't read the swimsuit " + swimsuit + (problem.empty() ? "" : ": " + problem));
                    // Its physics (its catalog), which DOA4's own then runs on its skirt or dress, in the character's share of
                    // the catalogs' buffer (all of it without a head model), beside the rings of her heads.
                    options.suitCatalog = Doax2Catalog(swimsuit);
                    // Its archive and entry, by which the converter knows DOAX2's fur swimsuits (the disc's identity
                    // checked: CheckDisc), written as the menu writes them (wertwo.afs:290).
                    std::string suitArchive;
                    size_t suitEntry = 0;
                    options.swimsuit = ParseEntry(swimsuit, suitArchive, suitEntry) ? suitArchive + ":" + std::to_string(suitEntry) : swimsuit;
                    options.headRings = carriesHead ? 0 : HeadRings(character->doa4);
                    options.headChains = carriesHead ? 0 : HeadChains(character->doa4);
                    options.headPieces = carriesHead ? 0 : HeadPieces(character->doa4);
                    options.catalogShare = carriesHead || !character->catalogShare ? kWholeCatalogs : character->catalogShare;
                    // Another costume's bare hands (Tina's tin00 wears tin02's), read from the disc as the frame is: an input
                    // of the conversion, which the cache's key names.
                    if (!donorName.empty())
                    {
                        const DiscArchive* donorArchive = nullptr;
                        int donorModel = -1, donorCatalog = -1;
                        if (!Find(donorName, donorArchive, donorModel, donorCatalog, problem))
                            return false;
                        options.handsModel = Input(*donorArchive, size_t(donorModel), donorName + ".tpr");
                        options.handsCatalog = Input(*donorArchive, size_t(donorCatalog), donorName + ".cat");
                        if (!options.handsModel || !options.handsCatalog)
                            return fail("can't read the costume " + donorName + " from " + donorArchive->path);
                    }

                    const auto start = std::chrono::steady_clock::now();
                    tnmodel::Result result = tnmodel::Convert(*frameTpr, *frameCat, *body, *suit, options);
                    out.settled = !result.error.empty(); // the converter's own refusal: the same next time
                    if (out.settled)
                        return fail(costume + " with " + swimsuit + " (frame " + frameName + "): " + result.error);
                    for (const std::string& line : result.report)
                        LOG_TRACE("Swimsuits: %s: %s", costume.c_str(), line.c_str());
                    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                    out.converted = true;
                    LOG_INFO("Swimsuits: %s wears %s (frame %s), converted in %.2f s (%zu bytes of its %llu)", costume.c_str(), swimsuit.c_str(),
                        frameName.c_str(), out.seconds, result.model.size(), (unsigned long long)options.budget);
                    out.settled = result.model.size() > options.budget;
                    if (out.settled)
                        return fail(costume + " with " + swimsuit + " is " + std::to_string(result.model.size()) + " bytes, over the " +
                            std::to_string(options.budget) + " its body model may be");
                    // Kept: the catalog first (the swimsuit's physics and the breast motion in the frame's, or the frame's own
                    // if another costume's), then the model.
                    out.framed = frameName != costume;
                    const bool own = !result.catalog.empty();
                    const std::string& path = out.framed ? catalogPath : ownCatalogPath;
                    bool written = keep && ((!out.framed && !own) || WriteHostFile(path, own ? result.catalog : *frameCat));
                    if (out.framed || own)
                        out.catalog = serve(path, own ? std::move(result.catalog) : std::vector<uint8_t>(*frameCat), written);
                    written = written && WriteHostFile(modelPath, result.model);
                    if (keep && !written)
                        LOG_WARN("Swimsuits: can't write the cache %s", modelPath.c_str());
                    out.model = serve(modelPath, std::move(result.model), written);
                }
                out.budget = carriesHead ? kWholeBuffer : character->budget;
                out.settled = out.model.size > out.budget;
                if (out.settled)
                    return fail(costume + " with " + swimsuit + " is " + std::to_string(out.model.size) + " bytes, over the " +
                        std::to_string(out.budget) + " its body model may be (" + modelPath + ")");
                return true;
            }

            // The costume's own model, as the disc has it, read where the game reads it (ComposeMenu's carriers), at its
            // budget: the girl's share, or the whole buffer for a costume that carries its head (Tina's).
            bool Original(const std::string& costume, Dressed& out, std::string& problem)
            {
                out = {};
                const Character* character = CharacterOf(costume);
                if (!character || !Find(costume, out.archive, out.modelEntry, out.catalogEntry, problem))
                {
                    problem = problem.empty() ? "no costume " + costume : problem;
                    return false;
                }
                if (m_files.count(Lower(out.archive->path)))
                {
                    problem = out.archive->path + " is already served composed (by a version patch)";
                    return false;
                }
                const DiscFile* file = out.archive->file.get(); // the Dresser's, which lives as long as the process
                const auto reader = [&](int entry, Replacement& r) {
                    const auto [offset, size] = out.archive->archive.entries[size_t(entry)];
                    r.size = size;
                    r.read = [file, offset = offset](uint64_t at, void* buffer, uint32_t length) { return file->ReadInto(offset + at, buffer, length); };
                };
                reader(out.modelEntry, out.model);
                reader(out.catalogEntry, out.catalog);
                out.budget = character->frame ? character->budget : kWholeBuffer;
                return true;
            }

            // A carrier's catalog's size as served: its share less the body cloth's work (kClothWork).
            static uint64_t CatalogBudget(const std::string& costume)
            {
                const Character* character = CharacterOf(costume);
                return (character && character->catalogShare ? character->catalogShare : kWholeCatalogs) - kClothWork;
            }

            const std::string& CacheFolder() const { return m_cacheFolder; }
            const std::set<std::string>& Used() const { return m_used; }
            void Use(const std::string& path) { m_used.insert(Lower(std::filesystem::path(path).filename().string())); }
            const std::string& Doax2Disc() const { return m_doax2Disc; }
            const std::string& Doax2Identity() const { return m_doax2Identity; }

        private:
            std::string m_doax2Disc, m_discImage;
            vfs::ComposedFiles m_files; // DOA4's disc's files served composed before the swimsuits' (a version patch's)
            std::string m_cacheFolder, m_dataDirectory;
            std::string m_doa4Identity, m_doax2Identity;
            std::unique_ptr<vfs::Device> m_doa4, m_doax2;
            std::map<std::string, DiscArchive> m_archives; // both discs', by "doa4:" or "doax2:" and path
            std::map<std::string, std::vector<uint8_t>> m_inputs; // by girl and input (kas|kas02.tpr)
            std::string m_girl;          // the girl dressed last (m_inputs holds hers and the one's before)
            std::vector<uint8_t> m_entry; // the DOAX2 entry read last (Doax2Entry)
            std::vector<uint8_t> m_catalogEntry; // the DOAX2 catalog read last (Doax2Catalog)
            std::map<std::string, int> m_headRings, m_headChains, m_headPieces; // by girl (HeadRings, HeadChains, HeadPieces)
            std::set<std::string> m_used; // the cache's files served (lower case)
        };

        // Choosing the swimsuits in the game: what Compose leaves for it. Made once, never destroyed (the lister's thread
        // may outlive main).
        struct Wardrobe
        {
            std::unique_ptr<Dresser> dresser;
            std::map<std::string, std::shared_ptr<Worn>> worn;  // by costume
            std::map<std::pair<std::string, uint32_t>, std::string> costumes; // by archive (lower case) and model entry
            // The swimsuits that fit each girl, by ListSwimsuits on a thread of its own.
            std::mutex lock;
            bool listed = false;
            std::map<std::string, std::vector<Swimsuit>> fitting;
            std::string unlisted; // why the listing failed, or empty
        };
        // How the carriers' models and catalogs are served, load by load (ServeBy), under their lock.
        std::mutex g_serving;
        Choose g_choose;
        Served g_served;
        ModelOf g_modelOf;
        CatalogServed g_catalogServed;

        // Whether ComposeMenu served the carriers: a flag alone, so that the game layer's check (Changeable, as each of
        // its hooks starts) makes nothing with the swimsuits off.
        std::atomic<bool> g_changeable{ false };
        Wardrobe& TheWardrobe()
        {
            static Wardrobe* const wardrobe = new Wardrobe;
            return *wardrobe;
        }
    }

    namespace
    {
        // The archives with entries replaced, served repacked.
        void ServeRepacked(Dresser& dresser, std::map<std::string, std::map<size_t, Replacement>>& replacements, vfs::ComposedFiles& files)
        {
            for (auto& [path, replaced] : replacements)
            {
                std::string ignored;
                const Archive& source = dresser.Archive(false, path, ignored)->archive;
                auto file = std::make_shared<vfs::ComposedFile>(Repack(source, replaced));
                LOG_INFO("Swimsuits: %s served repacked (%llu bytes, the disc's %llu)", path.c_str(), (unsigned long long)file->size,
                    (unsigned long long)source.size);
                files[Lower(path)] = std::move(file);
            }
        }

        // The cache holds what this start serves: the rest (other choices', other discs', older converters', all of them
        // for the menu, which serves none) goes. Its folders stay: the thumbnails' (thumbs\, WantThumbnails) prunes itself.
        size_t Prune(const Dresser& dresser)
        {
            size_t removed = 0;
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(dresser.CacheFolder(), error))
            {
                std::error_code ignored;
                if (entry.is_regular_file(ignored) && !dresser.Used().count(Lower(entry.path().filename().string())) &&
                    std::filesystem::remove(entry.path(), ignored))
                    removed++;
            }
            return removed;
        }

        // DEBUG_SWIMSUIT_FAIL=list|<archive:entry>,... (development): the listing fails, as it would on an image that can't
        // be read, or those swimsuits' conversions do, as a damaged swimsuit's would: for trying what the menu shows then.
        bool DebugFail(const std::string& what)
        {
            static const std::set<std::string> fails = [] {
                std::set<std::string> out;
                if (const char* setting = std::getenv(GAME_PREFIX "_DEBUG_SWIMSUIT_FAIL"))
                {
                    std::string list = setting;
                    for (size_t from = 0; from <= list.size();)
                    {
                        const size_t comma = std::min(list.find(',', from), list.size());
                        if (comma > from)
                            out.insert(Lower(list.substr(from, comma - from)));
                        from = comma + 1;
                    }
                }
                return out;
            }();
            return fails.count(Lower(what)) != 0;
        }

        // The swimsuits that fit each girl, for choosing them: about 0.35 s of reading, on a thread of its own.
        void StartListing(const std::string& disc)
        {
            std::thread([disc] {
                std::map<std::string, std::vector<Swimsuit>> girls;
                std::string why;
                const auto start = std::chrono::steady_clock::now();
                bool listed = false;
                try
                {
                    if (DebugFail("list"))
                        why = "DEBUG_SWIMSUIT_FAIL";
                    else
                        listed = ListSwimsuits(disc, girls, why);
                }
                catch (const std::exception& e) // out of memory on a damaged image: listed as none, not the game ended
                {
                    girls.clear();
                    why = e.what();
                }
                if (!listed)
                    LOG_WARN("Swimsuits: can't list the swimsuits: %s", why.c_str());
                else
                    LOG_INFO("Swimsuits: listed the swimsuits that fit each girl in %.2f s",
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                Wardrobe& w = TheWardrobe();
                std::lock_guard lock(w.lock);
                w.fitting = std::move(girls);
                w.unlisted = listed ? std::string() : why.empty() ? std::string("an error") : why;
                w.listed = true;
            }).detach();
        }
    }

    bool Compose(const Request& request, const std::string& discImage, const std::string& dataDirectory, vfs::ComposedFiles& files, std::string& problem)
    {
        problem.clear();
        if (request.wearing.empty() && request.heads.empty())
            return true;
        const auto started = std::chrono::steady_clock::now();
        const auto fail = [&](const std::string& why) {
            problem = why;
            return false;
        };
        auto dresser = std::make_unique<Dresser>(request.disc, discImage, dataDirectory, files);
        if (!dresser->Open(problem))
            return false;

        std::map<std::string, std::map<size_t, Replacement>> replacements;
        size_t converted = 0, cached = 0;
        double converting = 0;
        for (const auto& [costume, swimsuit] : request.wearing)
        {
            Dressed dressed;
            if (!dresser->Dress(costume, swimsuit, true, dressed, problem))
                return false;
            converted += dressed.converted;
            cached += !dressed.converted;
            converting += dressed.seconds;
            auto& replaced = replacements[dressed.archive->path];
            replaced[size_t(dressed.modelEntry)] = std::move(dressed.model);
            if (dressed.catalog.size)
                replaced[size_t(dressed.catalogEntry)] = std::move(dressed.catalog);
        }
        // Heads: the research prototype, DOAX2's head in DOA4's head model's place, its share of the buffer what the
        // character's body leaves.
        for (const auto& [name, doax2Head] : request.heads)
        {
            const Character* character = CharacterOf(name);
            const DiscArchive* found = nullptr;
            int model = -1, catalog = -1;
            if (!character || !dresser->Find(name, found, model, catalog, problem))
                return fail(problem);
            if (files.count(Lower(found->path)))
                return fail(found->path + " is already served composed (by a version patch)");
            const uint64_t budget = kWholeBuffer - character->budget;
            const std::string path = dresser->Stem(name, "tnmodel head " + std::to_string(tnmodel::kVersion) + " wearing " + doax2Head + " budget " +
                std::to_string(budget)) + ".tpr";
            Replacement replacement;
            if (const uint64_t size = FileSize(path); size >= 16)
            {
                replacement.file = path;
                replacement.size = size;
                dresser->Use(path);
            }
            else
            {
                const std::vector<uint8_t>* headTpr = dresser->Input(*found, size_t(model), name + ".tpr");
                const std::vector<uint8_t>* headCat = dresser->Input(*found, size_t(catalog), name + ".cat");
                const std::vector<uint8_t>* x2 = dresser->Doax2Entry(doax2Head, problem);
                if (!headTpr || !headCat || !x2)
                    return fail("can't read the head " + name + " or the DOAX2 head " + doax2Head);
                tnmodel::Result result = tnmodel::ConvertHead(*headTpr, *headCat, *x2, budget);
                if (!result.error.empty())
                    return fail(name + " with " + doax2Head + ": " + result.error);
                for (const std::string& line : result.report)
                    LOG_TRACE("Swimsuits: %s: %s", name.c_str(), line.c_str());
                replacement.size = result.model.size();
                if (WriteHostFile(path, result.model))
                {
                    replacement.file = path;
                    dresser->Use(path);
                }
                else
                {
                    LOG_WARN("Swimsuits: can't write the cache %s", path.c_str());
                    replacement.bytes = std::move(result.model);
                }
            }
            if (replacement.size > budget)
                return fail(name + " with " + doax2Head + " is " + std::to_string(replacement.size) + " bytes, over its head's " + std::to_string(budget));
            LOG_INFO("Swimsuits: the head %s is DOAX2's %s (%llu bytes of its %llu)", name.c_str(), doax2Head.c_str(),
                (unsigned long long)replacement.size, (unsigned long long)budget);
            replacements[found->path][size_t(model)] = std::move(replacement);
        }

        ServeRepacked(*dresser, replacements, files);
        const size_t removed = Prune(*dresser);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        LOG_INFO("Swimsuits: %zu costume(s) in DOAX2 swimsuits from %s, %zu converted (%.2f s), %zu from the cache, in %.2f s%s",
            request.wearing.size(), request.disc.c_str(), converted, converting, cached, seconds,
            removed ? (", " + std::to_string(removed) + " file(s) the cache no longer needs removed").c_str() : "");
        return true;
    }

    Carrier CarrierOf(const std::string& girl)
    {
        for (const Character& c : kCharacters)
            if (girl == c.doa4)
            {
                // Her frame, or Tina's first costume: each of hers carries its head and is its own frame.
                Carrier carrier;
                carrier.costume = c.frame ? c.frame : std::string(c.doa4) + "00";
                for (const Costume& costume : kDefaults)
                    if (carrier.costume == costume.name)
                        carrier.number = costume.number;
                return carrier;
            }
        return {};
    }

    bool ComposeMenu(const std::string& doax2Disc, const std::string& discImage, const std::string& dataDirectory, vfs::ComposedFiles& files,
        std::string& problem)
    {
        problem.clear();
        const auto started = std::chrono::steady_clock::now();
        auto dresser = std::make_unique<Dresser>(doax2Disc, discImage, dataDirectory, files);
        if (!dresser->Open(problem))
            return false;
        Wardrobe& wardrobe = TheWardrobe();
        std::map<std::string, std::map<size_t, Replacement>> replacements;
        for (const Girl& girl : kGirls)
        {
            const Carrier carrier = CarrierOf(girl.prefix);
            Dressed original;
            // A failure here or below, past the checks (a disc image changed in place since its check was kept, say), is
            // told as theirs: DOA4's disc image, the development text in the log (review r8b).
            if (!dresser->Original(carrier.costume, original, problem))
            {
                LOG_WARN("Swimsuits: %s: %s", discImage.c_str(), problem.c_str());
                problem = DiscImage(discImage, GAME_TITLE, "is corrupted.");
                return false;
            }
            // At its budget, so that the archive's table stays as it is whatever it wears (or the model's own size, larger),
            // each load getting the model ServeBy's choice names.
            const std::string name = carrier.costume;
            auto worn = std::make_shared<Worn>(
                std::max(original.budget, original.model.size),
                [name](const uint8_t* destination) {
                    std::lock_guard lock(g_serving);
                    return g_choose ? g_choose(name, destination) : std::string();
                },
                [name](const uint8_t* destination, const std::string& key) {
                    std::lock_guard lock(g_serving);
                    if (g_served)
                        g_served(name, destination, key);
                });
            // Its catalog beside it, each load getting the catalog of the model its slot's latest load got, at the carrier's
            // catalog budget (whatever its swimsuit's catalog adds; the body cloth's work then where it always has room).
            const uint64_t catalogSize = Dresser::CatalogBudget(name);
            if (original.catalog.size > catalogSize ||
                !worn->Put("", { {}, {}, original.model.size, original.model.read, { {}, {}, original.catalog.size, original.catalog.read } }))
            {
                LOG_WARN("Swimsuits: %s: can't serve %s's model", discImage.c_str(), carrier.costume.c_str());
                problem = DiscImage(discImage, GAME_TITLE, "is corrupted.");
                return false;
            }
            const auto catalogs = Worn::Catalogs(
                worn, catalogSize,
                [](const uint8_t* destination) {
                    std::lock_guard lock(g_serving);
                    return g_modelOf ? g_modelOf(destination) : nullptr;
                },
                [name](const uint8_t* destination, const std::string& key, bool own) {
                    std::lock_guard lock(g_serving);
                    if (g_catalogServed)
                        g_catalogServed(name, destination, key, own);
                });
            Replacement r;
            r.source = worn;
            r.size = worn->Size();
            replacements[original.archive->path][size_t(original.modelEntry)] = std::move(r);
            Replacement c;
            c.source = catalogs;
            c.size = catalogSize;
            replacements[original.archive->path][size_t(original.catalogEntry)] = std::move(c);
            wardrobe.worn[carrier.costume] = worn;
            wardrobe.costumes[{ Lower(original.archive->path), uint32_t(original.modelEntry) }] = carrier.costume;
            LOG_INFO("Swimsuits: %s's swimsuits worn on %s (costume %d; its model %llu bytes, served as %llu; its catalog %llu, served as %llu)", girl.name,
                carrier.costume.c_str(), carrier.number, (unsigned long long)original.model.size, (unsigned long long)worn->Size(),
                (unsigned long long)original.catalog.size, (unsigned long long)catalogSize);
        }
        ServeRepacked(*dresser, replacements, files);
        const size_t removed = Prune(*dresser);
        LOG_INFO("Swimsuits: the swimsuits menu from %s, in %.2f s%s", doax2Disc.c_str(),
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
            removed ? (", " + std::to_string(removed) + " file(s) the cache no longer needs removed").c_str() : "");
        wardrobe.dresser = std::move(dresser);
        g_changeable.store(true, std::memory_order_release);
        StartListing(doax2Disc);
        return true;
    }

    bool Changeable()
    {
        return g_changeable.load(std::memory_order_acquire);
    }

    std::string CostumeAt(const std::string& archive, uint32_t entry)
    {
        const Wardrobe& w = TheWardrobe();
        const auto it = w.costumes.find({ Lower(archive), entry });
        return it == w.costumes.end() ? std::string() : it->second;
    }

    const std::vector<Swimsuit>& Fitting(const std::string& costume)
    {
        static const std::vector<Swimsuit> none;
        Wardrobe& w = TheWardrobe();
        std::lock_guard lock(w.lock);
        if (!w.listed)
            return none;
        const auto it = w.fitting.find(costume.substr(0, 3));
        return it == w.fitting.end() ? none : it->second; // never changed once listed
    }

    namespace
    {
        // The conversions Prepare asks for, made one at a time (the Dresser is one thread's) on a thread of their own,
        // which the first starts. Made once, never destroyed (its thread may outlive main).
        struct Preparer
        {
            std::mutex lock;
            std::condition_variable wake;
            std::deque<std::pair<std::string, std::string>> queue; // a carrier and a swimsuit, first asked first made
            std::map<std::pair<std::string, std::string>, std::string> failed; // and why
            std::set<std::pair<std::string, std::string>> retried;              // failed once reading, to be tried again
        };
        Preparer* g_preparer = nullptr; // the main thread's

        // The converted models kept in memory over all the carriers (each keeps its four put on or chosen last: Worn::Put),
        // the latest: nine girls' four, at 9 to 20 MB each, were half a gigabyte or more.
        constexpr size_t kWornModels = 8;

        // The carriers' models put on or chosen before the latest kWornModels taken off, oldest first (a load under way
        // keeps its own; a pick's that was taken off is made again as its fight's load asks for it: Prepare).
        void Trim(Wardrobe& w)
        {
            std::vector<std::tuple<uint64_t, Worn*, std::string, std::string>> kept; // when, the carrier's, its swimsuit, the carrier
            for (const auto& [costume, worn] : w.worn)
                for (auto& [stamp, key] : worn->Kept())
                    kept.emplace_back(stamp, worn.get(), std::move(key), costume);
            if (kept.size() <= kWornModels)
                return;
            std::sort(kept.begin(), kept.end());
            for (size_t i = 0; i + kWornModels < kept.size(); i++)
            {
                std::get<1>(kept[i])->Drop(std::get<2>(kept[i]));
                LOG_INFO("Swimsuits: %s in %s taken off (the latest %zu over the carriers kept)", std::get<3>(kept[i]).c_str(),
                    std::get<2>(kept[i]).c_str(), kWornModels);
            }
        }

        // The thread: each conversion asked for, put on its carrier's model (the loads waiting for it then go on), or
        // abandoned (they get the disc's own model). DEBUG_SWIMSUIT_DELAY=<ms> waits that long before each (development:
        // the loads that wait for one).
        void PrepareSwimsuits(Preparer& p)
        {
            Wardrobe& w = TheWardrobe();
            const char* delaySetting = std::getenv(GAME_PREFIX "_DEBUG_SWIMSUIT_DELAY");
            const DWORD delay = delaySetting ? DWORD(std::strtoul(delaySetting, nullptr, 10)) : 0;
            for (;;)
            {
                std::pair<std::string, std::string> item;
                {
                    std::unique_lock lock(p.lock);
                    p.wake.wait(lock, [&] { return !p.queue.empty(); });
                    item = std::move(p.queue.front());
                    p.queue.pop_front();
                }
                const auto& [carrier, swimsuit] = item;
                Worn& worn = *w.worn.at(carrier);
                if (delay)
                    Sleep(delay);
                std::string problem;
                bool ok = false, settled = false;
                // Reading and copying the inputs, and the model put on, outside the converter's own catch: out of memory
                // there, the conversion fails as any other (this thread ending would end the game).
                try
                {
                    Dressed dressed;
                    if (DebugFail(swimsuit))
                    {
                        problem = "DEBUG_SWIMSUIT_FAIL";
                        dressed.settled = true;
                    }
                    else
                        ok = w.dresser->Dress(carrier, swimsuit, false, dressed, problem);
                    settled = dressed.settled;
                    Replacement& c = dressed.catalog;
                    if (ok && (dressed.budget > worn.Size() ||
                                  !worn.Put(swimsuit, { std::move(dressed.model.bytes), dressed.model.file, dressed.model.size, std::move(dressed.model.read),
                                                          { std::move(c.bytes), c.file, c.size, std::move(c.read) } })))
                    {
                        ok = false;
                        settled = true;
                        problem = "can't serve " + carrier + " in " + swimsuit;
                    }
                }
                catch (const std::exception& e)
                {
                    ok = false;
                    problem = std::string("its conversion failed: ") + e.what();
                }
                if (ok)
                {
                    Trim(w);
                    continue;
                }
                // Remembered before the loads waiting for it go on, so that a Prepare after them refuses it (and the menu
                // marks it: Failed), unless it's a first failure reading the discs (a drive that dropped out for a
                // moment, out of memory), which the next Prepare tries again, once.
                bool again = false;
                {
                    std::lock_guard lock(p.lock);
                    again = !settled && p.retried.insert(item).second;
                    if (!again)
                        p.failed[item] = problem;
                }
                worn.Abandon(swimsuit);
                LOG_WARN("Swimsuits: %s can't wear %s: %s%s", carrier.c_str(), swimsuit.c_str(), problem.c_str(), again ? " (tried again when next asked for)" : "");
            }
        }
    }

    std::string ListingProblem()
    {
        Wardrobe& w = TheWardrobe();
        std::lock_guard lock(w.lock);
        return w.listed ? w.unlisted : std::string();
    }

    bool Failed(const std::string& carrier, const std::string& swimsuit)
    {
        if (!g_preparer || swimsuit.empty())
            return false;
        std::lock_guard lock(g_preparer->lock);
        return g_preparer->failed.count({ carrier, swimsuit }) != 0;
    }

    bool Prepare(const std::string& carrier, const std::string& swimsuit, std::string& problem)
    {
        Wardrobe& w = TheWardrobe();
        const auto worn = w.worn.find(carrier);
        if (!w.dresser || worn == w.worn.end())
        {
            problem = carrier + " can't change its swimsuit";
            return false;
        }
        if (swimsuit.empty())
            return true;
        if (g_preparer)
        {
            std::lock_guard lock(g_preparer->lock);
            if (const auto failed = g_preparer->failed.find({ carrier, swimsuit }); failed != g_preparer->failed.end())
            {
                problem = failed->second;
                return false;
            }
        }
        // Expected before this returns, so that the load the caller asks for next waits for it.
        if (!worn->second->Expect(swimsuit))
            return true; // on, or being made
        if (!g_preparer)
        {
            g_preparer = new Preparer;
            std::thread([p = g_preparer] { PrepareSwimsuits(*p); }).detach();
        }
        {
            std::lock_guard lock(g_preparer->lock);
            g_preparer->queue.emplace_back(carrier, swimsuit);
        }
        g_preparer->wake.notify_one();
        return true;
    }

    void ServeBy(Choose choose, Served served, ModelOf modelOf, CatalogServed catalogServed)
    {
        std::lock_guard lock(g_serving);
        g_choose = std::move(choose);
        g_served = std::move(served);
        g_modelOf = std::move(modelOf);
        g_catalogServed = std::move(catalogServed);
    }

    namespace
    {
        using Wanted = std::pair<std::string, std::string>; // a girl (kas) and a swimsuit (wertwo.afs:26)

        // The thumbnails' renderer, its cache and its thread (WantThumbnails, swimsuits.h). Made by the first
        // WantThumbnails, never destroyed (its thread may outlive main).
        struct Thumbnails
        {
            std::mutex lock;
            std::condition_variable wake;
            std::vector<Wanted> wanted; // most wanted first
            std::map<Wanted, std::shared_ptr<const Thumbnail>> ready;
            std::set<Wanted> failed;
            std::set<std::string> cached; // the cache's files (lower case)
            std::atomic<uint64_t> count{ 0 };
            std::string disc, folder; // the DOAX2 disc image; the folder of this renderer's and disc's thumbnails
        };
        Thumbnails* g_thumbnails = nullptr;

        // The thumbnails kept in memory: the most wanted. Those wanted after them are only rendered into the cache.
        constexpr size_t kThumbnailsKept = 160;

        // A thumbnail's file in the cache's folder: kas-wertwo-26.png.
        std::string ThumbnailFile(const Wanted& w)
        {
            const std::string& swimsuit = w.second;
            return Lower(w.first + "-" + swimsuit.substr(0, swimsuit.find('.')) + "-" + swimsuit.substr(swimsuit.rfind(':') + 1) + ".png");
        }

        // A thumbnail as the overlay draws it, from straight BGRA: premultiplied.
        std::shared_ptr<const Thumbnail> Premultiplied(std::vector<uint8_t> bgra, uint32_t width, uint32_t height)
        {
            auto out = std::make_shared<Thumbnail>();
            out->width = width;
            out->height = height;
            out->bgra = std::move(bgra);
            for (size_t p = 0; p + 3 < out->bgra.size(); p += 4)
                for (size_t c = 0; c < 3; ++c)
                    out->bgra[p + c] = uint8_t((out->bgra[p + c] * out->bgra[p + 3] + 127) / 255);
            return out;
        }

        // The thread: the thumbnails wanted, in order, read from the cache or rendered into it, those beyond the kept only
        // rendered into it. Below normal priority, so that the game's threads come first.
        void RenderThumbnails(Thumbnails& t)
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            std::unique_ptr<vfs::Device> device;
            std::map<std::string, DiscArchive> archives;
            std::map<std::string, std::unique_ptr<tnmodel::Thumbnailer>> bodies; // by girl: the last two (two players)
            std::vector<std::string> bodyOrder;
            const auto archive = [&](const std::string& path) -> const DiscArchive* {
                if (const auto it = archives.find(path); it != archives.end())
                    return &it->second;
                std::string problem;
                if (!device && !(device = vfs::OpenIsoDevice(t.disc)))
                    return nullptr;
                DiscArchive a;
                if (!a.Open(*device, path, problem))
                {
                    LOG_WARN("Swimsuits: thumbnails: %s", problem.c_str());
                    return nullptr;
                }
                return &archives.emplace(path, std::move(a)).first->second;
            };
            const auto body = [&](const std::string& girl) -> const tnmodel::Thumbnailer* {
                if (const auto it = bodies.find(girl); it != bodies.end())
                    return it->second.get();
                const Character* character = nullptr;
                for (const Character& c : kCharacters)
                    if (girl == c.doa4)
                        character = &c;
                const DiscArchive* chr = character ? archive(kBodyArchive) : nullptr;
                const int at = chr ? chr->Find(std::string(character->doax2) + "1.tpr") : -1;
                std::vector<uint8_t> bytes;
                if (at < 0 || !chr->ReadEntry(size_t(at), bytes))
                    return nullptr;
                if (bodyOrder.size() >= 2)
                {
                    bodies.erase(bodyOrder.front());
                    bodyOrder.erase(bodyOrder.begin());
                }
                auto made = std::make_unique<tnmodel::Thumbnailer>(std::move(bytes));
                if (!made->Error().empty())
                    LOG_WARN("Swimsuits: thumbnails: %s's DOAX2 body: %s", girl.c_str(), made->Error().c_str());
                bodyOrder.push_back(girl);
                return (bodies[girl] = std::move(made)).get();
            };
            for (;;)
            {
                Wanted item;
                bool keep = false;
                {
                    std::unique_lock lock(t.lock);
                    for (;;)
                    {
                        size_t rank = 0;
                        for (; rank < t.wanted.size(); ++rank)
                        {
                            const Wanted& w = t.wanted[rank];
                            if (!t.failed.count(w) && !t.ready.count(w) && (rank < kThumbnailsKept || !t.cached.count(ThumbnailFile(w))))
                                break;
                        }
                        if (rank < t.wanted.size())
                        {
                            item = t.wanted[rank];
                            keep = rank < kThumbnailsKept;
                            break;
                        }
                        t.wake.wait(lock);
                    }
                }
                const std::string name = ThumbnailFile(item), file = t.folder + "/" + name;
                std::shared_ptr<const Thumbnail> thumbnail;
                bool cached = false;
                std::string problem;
                // From the cache, if it's there.
                if (std::ifstream in(file, std::ios::binary); in)
                {
                    const std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    uint32_t width = 0, height = 0;
                    std::vector<uint8_t> bgra;
                    if (util::DecodeImage(png.data(), png.size(), width, height, true, bgra))
                    {
                        auto out = std::make_shared<Thumbnail>();
                        out->width = width;
                        out->height = height;
                        out->bgra = std::move(bgra);
                        thumbnail = std::move(out);
                        cached = true;
                    }
                }
                // Else rendered, and kept in the cache.
                std::string path;
                size_t entry = 0;
                if (!thumbnail && ParseEntry(item.second, path, entry))
                {
                    const tnmodel::Thumbnailer* thumbnailer = body(item.first);
                    std::vector<uint8_t> suit, catalog;
                    const DiscArchive* wear = thumbnailer ? archive(path) : nullptr;
                    if (wear && wear->ReadEntry(entry, suit))
                    {
                        // Its catalog, the next entry, chooses the fit's extra nodes the conversion takes (none without it).
                        if (!wear->ReadEntry(entry + 1, catalog))
                            catalog.clear();
                        const auto start = std::chrono::steady_clock::now();
                        tnmodel::Picture picture = thumbnailer->Render(suit, catalog, kThumbnailWidth, kThumbnailHeight);
                        if (picture.error.empty())
                        {
                            std::vector<uint8_t>& bgra = picture.rgba; // into BGRA, in place
                            for (size_t p = 0; p + 3 < bgra.size(); p += 4)
                                std::swap(bgra[p], bgra[p + 2]);
                            std::vector<uint8_t> png;
                            cached = util::EncodePng(bgra.data(), picture.width, picture.height, png) && WriteHostFile(file, png);
                            if (!cached)
                                LOG_WARN("Swimsuits: can't write the thumbnail %s", file.c_str());
                            LOG_TRACE("Swimsuits: %s's thumbnail of %s in %.3f s", item.first.c_str(), item.second.c_str(),
                                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                            thumbnail = Premultiplied(std::move(bgra), picture.width, picture.height);
                        }
                        else
                            problem = picture.error;
                    }
                    else
                        problem = thumbnailer ? "can't read it" : "can't read her DOAX2 body";
                }
                std::lock_guard lock(t.lock);
                if (cached || (thumbnail && !keep)) // (one that can't be written isn't rendered again while it's only for the cache)
                    t.cached.insert(name);
                if (thumbnail && keep)
                {
                    t.ready[item] = std::move(thumbnail);
                    // Over the kept, those no longer among the most wanted go.
                    if (t.ready.size() > kThumbnailsKept + kThumbnailsKept / 4)
                    {
                        const std::set<Wanted> top(t.wanted.begin(), t.wanted.begin() + ptrdiff_t(std::min(t.wanted.size(), kThumbnailsKept)));
                        for (auto it = t.ready.begin(); it != t.ready.end();)
                            it = top.count(it->first) ? std::next(it) : t.ready.erase(it);
                    }
                }
                else if (!thumbnail)
                {
                    LOG_WARN("Swimsuits: no thumbnail of %s on %s: %s", item.second.c_str(), item.first.c_str(), problem.empty() ? "?" : problem.c_str());
                    t.failed.insert(item);
                }
                if (keep || !thumbnail)
                    t.count++;
            }
        }
    }

    void WantThumbnails(std::vector<std::pair<std::string, std::string>> wanted)
    {
        if (!Changeable())
            return;
        Wardrobe& w = TheWardrobe();
        if (!g_thumbnails)
        {
            // The folder of this renderer's thumbnails of this disc, by the renderer's version (2: the swimsuit alone,
            // milestone 7; 3: a fit's extra nodes the conversion takes, and 4: its chains' objects at rest, milestone 20)
            // and size and the DOAX2 disc's identity; the other folders are older ones.
            auto* t = new Thumbnails;
            patch::Hasher key;
            const std::string text = "thumbnail 4 " + std::to_string(kThumbnailWidth) + "x" + std::to_string(kThumbnailHeight) + "|" +
                w.dresser->Doax2Identity();
            key.Update(reinterpret_cast<const uint8_t*>(text.data()), text.size());
            const std::string name = patch::Hex(key.Finish()).substr(0, 16);
            const std::string thumbs = w.dresser->CacheFolder() + "/thumbs";
            t->folder = thumbs + "/" + name;
            t->disc = w.dresser->Doax2Disc();
            std::error_code error;
            size_t removed = 0;
            for (const auto& entry : std::filesystem::directory_iterator(thumbs, error))
            {
                std::error_code ignored;
                if (Lower(entry.path().filename().string()) != name && std::filesystem::remove_all(entry.path(), ignored) > 0)
                    removed++;
            }
            std::filesystem::create_directories(t->folder, error);
            std::vector<std::filesystem::path> partial; // writes a game closed during them left (WriteHostFile)
            for (const auto& entry : std::filesystem::directory_iterator(t->folder, error))
            {
                std::error_code ignored;
                if (!entry.is_regular_file(ignored))
                    continue;
                const std::string extension = Lower(entry.path().extension().string());
                if (extension == ".png")
                    t->cached.insert(Lower(entry.path().filename().string()));
                else if (extension == ".partial")
                    partial.push_back(entry.path());
            }
            for (const std::filesystem::path& path : partial)
            {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
            }
            LOG_INFO("Swimsuits: thumbnails in %s (%zu there)%s", t->folder.c_str(), t->cached.size(), removed ? ", older ones removed" : "");
            g_thumbnails = t;
            std::thread([t] { RenderThumbnails(*t); }).detach();
        }
        std::lock_guard lock(g_thumbnails->lock);
        g_thumbnails->wanted = std::move(wanted);
        g_thumbnails->wake.notify_one();
    }

    std::shared_ptr<const Thumbnail> GetThumbnail(const std::string& girl, const std::string& swimsuit)
    {
        if (!g_thumbnails)
            return nullptr;
        std::lock_guard lock(g_thumbnails->lock);
        const auto it = g_thumbnails->ready.find({ girl, swimsuit });
        return it == g_thumbnails->ready.end() ? nullptr : it->second;
    }

    bool ThumbnailFailed(const std::string& girl, const std::string& swimsuit)
    {
        if (!g_thumbnails)
            return false;
        std::lock_guard lock(g_thumbnails->lock);
        return g_thumbnails->failed.count({ girl, swimsuit }) != 0;
    }

    uint64_t ThumbnailsReady()
    {
        return g_thumbnails ? g_thumbnails->count.load() : 0;
    }
}
