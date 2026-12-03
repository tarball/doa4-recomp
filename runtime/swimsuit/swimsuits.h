#pragma once

// DOAX2's swimsuits on DOA4's fighters (analysis/doax2_swimsuits.md): the costumes of the nine girls DOA4 and Dead or
// Alive Xtreme 2 share, each replaced by a DOAX2 swimsuit on the girl's DOAX2 body, converted (tnmodel.h) from the
// player's own DOAX2 disc image at the game's start. The game is served the character archives holding those costumes'
// models repacked with the converted models in their place (vfs::ComposedFile), the converted models read from the data
// directory's cache, where they're kept. The launcher's Options window turns them on (settings.ini's [swimsuits], CMake's
// GAME_SWIMSUITS), and DEBUG_SWIMSUIT does for development. Both disc images stay as they are, nothing of either game is
// written but the cache, and nothing is composed in a netplay session (runtime/main.cpp).
#include "util/image.h"
#include "vfs/iso_device.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace swimsuits
{
    // The DOAX2 disc the swimsuits come from: the only one read so far.
    inline constexpr char kDiscName[] = "Dead or Alive Xtreme 2 (USA)";

    // What to dress: the DOAX2 disc image, and each costume's swimsuit.
    struct Request
    {
        std::string disc; // the DOAX2 disc image
        // A costume (DOA4's model file name: kas00 is Kasumi's first) and its swimsuit (an entry of the DOAX2 disc's wear
        // archives, as wertwo.afs:26).
        std::map<std::string, std::string> wearing;
        // A head model (kasaa) and a DOAX2 head (chr.afs:22): the research prototype (tnmodel::ConvertHead).
        std::map<std::string, std::string> heads;
    };

    // DEBUG_SWIMSUIT=<DOAX2 disc image>[|<choice>...]: each choice a girl (kas: all her costumes), a costume (kas00), or *
    // (every costume of the nine), each wearing its default swimsuit or, after '=', the one given (kas00=wertwo.afs:26);
    // later choices override earlier ones, and the disc image alone is *. A head model's name with a DOAX2 head
    // (kasaa=chr.afs:22) replaces that head. False, with `problem`, for a value it can't take.
    bool ParseSwitch(const std::string& value, Request& request, std::string& problem);

    // The costumes of the nine girls (by girl, in DOA4's order of its characters), and each one's default swimsuit.
    struct Costume
    {
        const char* name;     // DOA4's model file name (kas00)
        const char* swimsuit; // its default: an entry of the DOAX2 disc's wear archives (wertwo.afs:26)
        int number;           // its number in character select (from 1)
        bool otherColors;     // the costume's other colors, where they're a model of their own (Hitomi's eighth)
    };
    const std::vector<Costume>& Costumes();
    // The girls, in that order: DOA4's file prefix (kas) and her name (Kasumi).
    struct Girl
    {
        const char* prefix;
        const char* name;
    };
    const std::vector<Girl>& Girls();

    // A swimsuit a girl can wear (ListSwimsuits): a wear model of the DOAX2 disc with a fit for her DOAX2 body.
    struct Swimsuit
    {
        std::string entry; // its archive and entry (wertwo.afs:26), as the choices name it
        std::string code;  // DOAX2's name for the model, with its variant (vks_ch_d_m_a), or the archive's (vks_ch_d_m)
        std::string name;  // its name in DOAX2's shops (UTF-8), or empty if its executable's tables weren't found
        std::string designer; // the girl whose design it is, by the code (kas), or empty
    };
    // For each of the nine girls (by prefix), the swimsuits that convert onto her body, in the wear archives' order: the
    // entries Convert's fit takes, read from the DOAX2 disc image's models (their headers alone), named from its
    // executable (unpacked: the shops' item table, through the wear table and the file table, found by their contents;
    // the names stay on the disc). False, with `problem`, if the disc image can't be read.
    bool ListSwimsuits(const std::string& iso, std::map<std::string, std::vector<Swimsuit>>& girls, std::string& problem);

    // A whole check's progress, and whether it's to go on (CheckDisc's second stage, CheckCostumes): told the bytes
    // hashed so far and those the check hashes in all, before each piece it reads and once more when it has hashed them
    // all; false stops the check, before a piece or at that end (nothing kept either way). None (the game's): it runs
    // to its end. The launcher's Options window checks with one, on a thread of its own, so that it can show how far
    // the check has got and stop it.
    using Progress = std::function<bool(uint64_t done, uint64_t total)>;

    // The whole check's loop: whether the `size` bytes `read` gives (at, buffer, length; false if they can't be read) have
    // the SHA-256 `sha`, read 8 MB at a time, with `done` (of the check's `total`) counting the bytes hashed and
    // `progress` told of each piece. DEBUG_DISC_CHECK_DELAY=<ms> (development) waits that long before each piece, to check
    // as a slow drive would.
    enum class Whole
    {
        kSame,       // those bytes
        kOther,      // other bytes: not the disc's
        kUnreadable, // a read failed
        kStopped,    // `progress` stopped it
    };
    Whole HashWhole(const std::function<bool(uint64_t at, void* buffer, uint32_t length)>& read, uint64_t size, const std::array<uint8_t, 32>& sha,
        uint64_t& done, uint64_t total, const Progress& progress);

    enum class DiscCheck
    {
        kOk,
        kMissing,    // no file there
        kUnreadable, // not a disc image the runtime reads, or one it can't read all of
        kOtherGame,  // a disc image, but not of Dead or Alive Xtreme 2 (no chr.afs, werone.afs and wertwo.afs)
        kOtherDisc,  // Dead or Alive Xtreme 2, but not kDiscName's executable and tables: another region or version (or a
                     // dump damaged there)
        kDamaged,    // kDiscName's executable and tables, but its archives aren't all kDiscName's: a damaged dump
        kStopped,    // the second stage stopped by its Progress: nothing found, nothing kept
    };
    // Checks a DOAX2 disc image (in any dump format the runtime reads), in two stages: the SHA-256 of its default.xex and
    // of the tables of chr.afs, werone.afs and wertwo.afs must be kDiscName's, and then those archives' whole (2.5 GB,
    // read in pieces: all the swimsuits read of the disc but the executable; a read that fails is kUnreadable). Found
    // once and kept in the data directory's disc_checks.txt (disc_image.h) as "doax2", by the image's path, size and time
    // (what a runtime before the second stage kept there doesn't pass), unless `remember` is false: then the caller keeps
    // it with RememberDisc when it's done (the launcher's Options window, after DOA4's costume archives, so that a check
    // stopped there keeps nothing). `identity`: the hash of those (the cache's key). `progress`: the second stage's.
    DiscCheck CheckDisc(const std::string& iso, const std::string& dataDirectory, std::string* identity = nullptr, const Progress& progress = {},
        bool remember = true);
    // Keeps a DOAX2 disc image CheckDisc found kDiscName's, without remembering it, as CheckDisc keeps one.
    void RememberDisc(const std::string& iso, const std::string& dataDirectory);
    // What's wrong, for the player, in the user's words (2026-11-29: that DOAX2 Costumes can't be enabled, which disc
    // image it's about, and a succinct reason): "DOAX2 Costumes can't be enabled: the Dead or Alive Xtreme 2 disc image is
    // corrupted." (kDamaged), "... is missing." (kMissing, or `iso` no longer there, whatever was found: its drive removed
    // during the check, say), "... isn't one the game can read." (kUnreadable: not a disc image the runtime reads, or one
    // a read of failed part way) and "DOAX2 Costumes can't be enabled: the disc image chosen isn't Dead or Alive Xtreme 2
    // (USA)." (kOtherGame, kOtherDisc). A whole sentence: the launcher's Options window and command line show it as it
    // is, Play and the game's start with where to turn the costumes off (CantBeWorn). Empty for kOk.
    std::string Problem(DiscCheck check, const std::string& iso);

    // DOA4's costume archives (chrone.afs, chrtwo.afs and chrthree.afs, 1.7 GB: the conversions' other inputs), checked
    // whole as served (`files` over `discImage`, as the game is served them), before ComposeMenu or Compose reads them: once
    // a disc image, then kept in disc_checks.txt as "costumes", by the image's path, size and time (unless one is served
    // composed, which isn't the image's alone: checked each time then). The game's start checks them so; the launcher's
    // Options window checks them with a Progress as the DOAX2 disc image is chosen (and its window as the disc image is,
    // with the swimsuits on), so that the game's start finds them checked. `problem` says what's wrong, as Problem says
    // the DOAX2 disc image's: "DOAX2 Costumes can't be enabled: the Dead or Alive 4 disc image is corrupted." (an archive
    // not the disc's, or not on it), "... can't be read." (or "... is missing.", if it isn't there any more); nothing for
    // kOk and kStopped.
    enum class CostumeCheck
    {
        kOk,
        kUnreadable, // the disc image, or one of the archives, can't be read (one not on it is told as corrupted)
        kDamaged,    // an archive isn't GAME_DISC's: a damaged dump
        kStopped,    // stopped by `progress`: nothing kept
    };
    CostumeCheck CheckCostumes(const std::string& discImage, const std::string& dataDirectory, const vfs::ComposedFiles& files, std::string& problem,
        const Progress& progress = {});

    // What the game's start says when the swimsuits can't be worn (runtime/main.cpp; the game closes once it's read): the
    // problem as the launcher's Options window says it too (Problem's, CheckCostumes', ComposeMenu's), then where to turn
    // the costumes off, the player being outside the launcher: "<problem>\n\nTurn DOAX2 Costumes off in the launcher's
    // Options to play without them."
    std::string CantBeWorn(const std::string& problem);

    // Dresses `request`'s costumes (DEBUG_SWIMSUIT's: development): reads them from `discImage` (DOA4's, as served,
    // `files`; both disc images checked first, as ComposeMenu checks them), converts those the cache doesn't have, and
    // adds the archives it composes to `files`. Nothing for an empty request. False, with `problem` saying why, when it
    // can't.
    bool Compose(const Request& request, const std::string& discImage, const std::string& dataDirectory, vfs::ComposedFiles& files, std::string& problem);

    // Choosing the swimsuits in the game (runtime/game/swimsuits.cpp; analysis/doax2_swimsuits.md, Milestones 4 and 5).
    // Main thread, but where it says.
    //
    // The swimsuits menu (the option's way since milestone 5): the costumes are DOA4's own, and a swimsuit chosen in the
    // game's menu is worn on its girl's carrier, the costume her swimsuits are converted into (her frame; Tina's first, as
    // each of hers is its own), which the game then fights in. ComposeMenu serves each of the nine girls' carriers'
    // models changeable (Worn, at the model's budget), the disc's own until a swimsuit is put on; nothing is converted at
    // the start, and the cache holds only the thumbnails (thumbs\). It checks both disc images first: the DOAX2 one's as
    // CheckDisc does, and DOA4's costume archives as CheckCostumes does. False, with `problem`, if it can't be (the
    // checks' problems as Problem and CheckCostumes say them; a carrier it can't serve then, as a corrupted DOA4 disc
    // image).
    bool ComposeMenu(const std::string& doax2Disc, const std::string& discImage, const std::string& dataDirectory, vfs::ComposedFiles& files,
        std::string& problem);
    // A girl's (kas) carrier: its costume (kas02) and its number in character select (from 1), or none for another prefix.
    struct Carrier
    {
        std::string costume;
        int number = 0;
    };
    Carrier CarrierOf(const std::string& girl);

    // Whether the carriers' swimsuits can change (ComposeMenu served them). Any thread.
    bool Changeable();
    // The carrier (kas02) whose model is entry `entry` of the archive `archive` (chrone.afs, in any case), or empty.
    std::string CostumeAt(const std::string& archive, uint32_t entry);
    // The swimsuits that fit the costume's girl (ListSwimsuits', read on a thread from the start: empty until it's done).
    // Any thread.
    const std::vector<Swimsuit>& Fitting(const std::string& costume);
    // Why the listing failed (Fitting has nothing then, for good), or empty: it's done and listed, or not done yet. Any
    // thread.
    std::string ListingProblem();
    // Whether a swimsuit failed for good on the carrier (an earlier Prepare's conversion failed and isn't tried again:
    // Prepare refuses it). On the main thread.
    bool Failed(const std::string& carrier, const std::string& swimsuit);
    // Gets a swimsuit (an entry of Fitting's) ready for the carrier, for the loads of the carrier's model that choose it
    // (ServeBy): converted into memory on a thread of its own, which the first that needs converting starts (the carrier
    // keeps the four got ready or served last). It returns at once: a load that chooses the swimsuit before it's ready
    // waits for it on the game's read thread (Worn::Expect), never on the game's main thread. Nothing for an empty
    // swimsuit (the disc's own model, always ready). False, with `problem`, if it can't be: the carrier can't change, or
    // an earlier try to convert it failed (logged as it failed; its loads got the disc's own model).
    bool Prepare(const std::string& carrier, const std::string& swimsuit, std::string& problem);
    // How the carriers' models are served, load by load: `choose` names the swimsuit a load of a carrier's model gets
    // (an entry got ready with Prepare; empty, or one not ready: the disc's own model), from where its bytes land (the
    // destination of the model's first byte, in guest memory), and `served` is told what a load got. A carrier's catalog
    // is served with its model, load by load too: `modelOf` names, from where a load of the catalog lands, where the model
    // it goes with lands (the same loader slot's body buffer), and the load gets the catalog of the model the latest load
    // there got (the disc's own, if none: Worn::Catalogs), which `catalogServed` is told (that model's swimsuit, and
    // whether it was the catalog made with it). All are called on the game's read thread, as a load starts.
    using Choose = std::function<std::string(const std::string& carrier, const uint8_t* destination)>;
    using Served = std::function<void(const std::string& carrier, const uint8_t* destination, const std::string& swimsuit)>;
    using ModelOf = std::function<const uint8_t*(const uint8_t* catalogDestination)>;
    using CatalogServed = std::function<void(const std::string& carrier, const uint8_t* destination, const std::string& swimsuit, bool own)>;
    void ServeBy(Choose choose, Served served, ModelOf modelOf, CatalogServed catalogServed);

    // Thumbnails of the swimsuits, for the game's picker (runtime/game/swimsuits.cpp; analysis/doax2_swimsuits.md,
    // Milestones 5 and 7), once ComposeMenu has served the carriers: each swimsuit's fit for a girl's DOAX2 body, alone
    // (tnmodel::Thumbnailer), kThumbnailWidth x kThumbnailHeight. They're rendered on a thread of their own, which the first
    // WantThumbnails starts, and kept in the data directory's cache\swimsuits\thumbs\<key>\ (a folder by the renderer's
    // version and the DOAX2 disc's identity; that first call removes the others), which Compose's prune leaves alone.
    inline constexpr uint32_t kThumbnailWidth = 192, kThumbnailHeight = 256;
    using Thumbnail = util::Picture; // premultiplied
    // The thumbnails wanted, each a girl (kas) and a swimsuit (wertwo.afs:26), most wanted first, in place of those wanted
    // before: the thread reads (or renders) them in that order, the first 160 into memory and the rest into the cache
    // alone. Nothing until ComposeMenu served the carriers. Main thread.
    void WantThumbnails(std::vector<std::pair<std::string, std::string>> wanted);
    // A girl's thumbnail of a swimsuit, once it's in memory (else null). Any thread.
    std::shared_ptr<const Thumbnail> GetThumbnail(const std::string& girl, const std::string& swimsuit);
    // Whether it can't be drawn (its models can't be read). Any thread.
    bool ThumbnailFailed(const std::string& girl, const std::string& swimsuit);
    // A count that changes whenever a thumbnail wanted among the first 160 comes into memory or fails. Any thread.
    uint64_t ThumbnailsReady();

    // An AFS archive's table (its first entry's offset in bytes, from the archive's start): the entries' places, and the
    // name table's place and its slot in the table.
    struct Archive
    {
        std::vector<uint8_t> head; // the archive's bytes before its first entry
        std::vector<std::pair<uint64_t, uint64_t>> entries; // offset, size
        uint64_t nameOffset = 0, nameSize = 0;
        uint64_t size = 0; // the archive's size
    };
    // Parses `head` (the archive's first bytes, at least its table; `head.size()` up to the first entry), as afs.py's
    // parse_afs does. Empty `problem` on success.
    bool ParseArchive(std::vector<uint8_t> head, uint64_t size, Archive& archive, std::string& problem);
    // An entry's new contents: from memory, a host file's (`size` bytes, the whole file), or a source's (`size` bytes).
    struct Replacement
    {
        std::vector<uint8_t> bytes;
        std::string file; // a host file, read when the game reads the entry (ComposedFile::hosts), unless empty
        uint64_t size = 0;
        std::shared_ptr<vfs::ExtentSource> source; // read when the game reads the entry (ComposedFile::sources), unless null
        std::function<bool(uint64_t, void*, uint32_t)> read; // the disc's own model, for a Worn (Dresser::Original), unless empty
    };

    // A carrier's model as the game reads it while its swimsuit can change in the game (Choosing them in the game,
    // below): its size is fixed (the model's budget), and each load of it, read by read, gets one of the models put on,
    // followed by zeros. Which one is chosen as a load starts (its read from the model's start; CRI's loader reads a
    // file in pieces, from its start), by where its bytes land (`Choose`: the destination of the model's first byte),
    // and the load's later pieces get the same model, never another in the middle of one.
    //
    // Its catalog is served beside it (Catalogs: the carrier's catalog entry, at a fixed size too), paired with it: each
    // load of the catalog gets the catalog put on with the model the latest load into the same loader slot's body buffer
    // got (ModelOf), whatever is chosen or put on meanwhile, or the catalog of key "" (the disc's own) if that model has
    // none or no load landed there. The game's loader reads a slot's model and catalog one after the other, and its
    // physics and its chest morph write into the model by the catalog's references, unchecked: a catalog with another
    // model's would write into the wrong geometry (analysis/doax2_swimsuits.md, Milestones 9 and 10).
    class Worn : public vfs::ExtentSource
    {
    public:
        // A model's or catalog's bytes, from memory or a host file (the cache's), read where the game reads them.
        struct Part
        {
            std::vector<uint8_t> bytes;
            std::string file; // read from this host file instead, unless empty
            uint64_t size = 0;
            // Read with this instead (`size` bytes: the disc's own), unless empty; called on the game's read threads.
            std::function<bool(uint64_t at, void* buffer, uint32_t length)> read;
        };
        struct Model
        {
            std::vector<uint8_t> bytes;
            std::string file; // read from this host file instead, unless empty
            uint64_t size = 0;
            // Read with this instead (`size` bytes: the disc's own model), unless empty; called on the game's read threads.
            std::function<bool(uint64_t at, void* buffer, uint32_t length)> read;
            // Its catalog (none, size 0: the catalog of key "", the disc's own).
            Part catalog;
        };
        // The key of the model a load gets, from the destination of the model's first byte; called on the game's read
        // thread as a load starts. `Served` is told what it was given. Without one, every load gets the model of key "".
        using Choose = std::function<std::string(const uint8_t* destination)>;
        using Served = std::function<void(const uint8_t* destination, const std::string& key)>;
        explicit Worn(uint64_t size, Choose choose = {}, Served served = {}) : m_size(size), m_choose(std::move(choose)), m_served(std::move(served)) {}
        ~Worn() override;
        uint64_t Size() const override { return m_size; }
        bool Read(uint64_t at, void* buffer, uint32_t length) override;
        // Puts `model` on under `key` (in place of one put on under it before), with its catalog, for the loads that choose
        // it from their next start on. A key that isn't on gets the model of key "". Keeps the models of key "" and the
        // four put on or chosen last (and those of the latest loads, for their catalogs). False if it's larger than the
        // size, or its file or its catalog's can't be opened. Either way, a model expected under `key` no longer is.
        bool Put(const std::string& key, Model model);
        // Whether a model is on under `key`.
        bool Has(const std::string& key) const;
        // Expects a model under `key` that another thread will Put (or Abandon): a load that chooses `key` meanwhile waits
        // for it as it starts (on the thread reading, up to 30 s). True if the caller is to make it: it was neither on nor
        // expected. One already on is kept among the latest instead, as if chosen.
        bool Expect(const std::string& key);
        // Gives up a model expected under `key`: the loads waiting for it get the model of key "".
        void Abandon(const std::string& key);
        // The models on but the one of key "": each one's key, with when it was last put on or chosen (a count every Worn
        // shares), for a cap over several (the Preparer's, over the carriers').
        std::vector<std::pair<uint64_t, std::string>> Kept() const;
        // Takes the model of `key` off (a load under way keeps its own): its next loads get the model of key "".
        void Drop(const std::string& key);

        // The carrier's catalog, as the game reads it: `size` bytes, each load's catalog followed by zeros. `modelOf`
        // gives, from the destination of a catalog's first byte, the destination of its model's (or null: none). Each
        // load of it is told to `served` (the key of the model whose catalog it got, and whether that was the model's
        // own), unless empty.
        using ModelOf = std::function<const uint8_t*(const uint8_t* catalogDestination)>;
        using CatalogServed = std::function<void(const uint8_t* destination, const std::string& key, bool own)>;
        static std::shared_ptr<vfs::ExtentSource> Catalogs(std::shared_ptr<Worn> worn, uint64_t size, ModelOf modelOf, CatalogServed served = {});

    private:
        struct Open; // a model, its file opened, and its catalog
        struct Load  // a load under way: its destination and its model
        {
            const uint8_t* destination;
            std::shared_ptr<const Open> model;
            std::string key;
        };
        class CatalogSource;
        // A catalog's read (CatalogSource): the catalog of the model the latest load at `modelDestination` got.
        bool ReadCatalog(const uint8_t* modelDestination, bool start, uint64_t at, uint8_t* out, uint32_t length, uint64_t size,
            const CatalogServed& served);
        // `key` put on or chosen now: the latest (under m_lock).
        void Touch(const std::string& key);
        uint64_t m_size;
        uint64_t m_catalogSize = 0; // Catalogs' size, once it's made: the most a catalog put on may be
        Choose m_choose;
        Served m_served;
        mutable std::mutex m_lock;
        std::condition_variable m_settled; // a model expected put on or abandoned
        std::set<std::string> m_expected;
        std::map<std::string, std::shared_ptr<const Open>> m_models;
        std::vector<std::string> m_recent; // the keys put on or chosen, the latest last
        std::map<std::string, uint64_t> m_stamps; // and when (Kept)
        std::vector<Load> m_loads;         // the latest few
        std::vector<Load> m_catalogLoads;  // the latest few loads of the catalog: their destinations and their models
    };
    // The archive with entries replaced (by index), every entry right after the one before at a 2048-byte boundary, as
    // the game finds them by their sizes, and the name table last: tnmodel.py's repack, as a composed file whose
    // unchanged entries read the disc's.
    vfs::ComposedFile Repack(const Archive& archive, const std::map<size_t, Replacement>& replacements);
}
