#pragma once

// The character models DOA4 and Dead or Alive Xtreme 2 share (XPR2 .tpr packages) and DOA4's catalogs (.cat), and the
// conversion of a DOAX2 body and swimsuit into a DOA4 costume model: tools/tnmodel.py's convert, byte for byte
// (analysis/doax2_swimsuits.md has the formats and how the conversion works). Bytes in, bytes out: no files, no
// globals, and only +, -, *, / and sqrt on doubles, in the Python's order, so that every PC makes the same model; and
// the swimsuits' thumbnails (Thumbnailer, tools/swimthumb.py's render). What it makes from the discs is game-derived: it's
// kept in the data directory, never shared.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tnmodel
{
    // The converter's version, part of the cache's key (swimsuits.h): bump it whenever its output changes.
    inline constexpr int kVersion = 36;
    // The converted chest's morph (the catalog's MPV slot 4, its MPP: tnmodel.py's motion_catalog; analysis/
    // doax2_swimsuits.md, Milestones 25 and 26): its MPP+4 is kMotionMarker (DOA4's own hold 1 there, which nothing
    // reads), its MPP+20 kMotionPatterns patterns (kMotionRest, kMotionDown and kMotionUp, DOA4's three; then DOAX2's
    // targets 1-4 from kMotionSway: +x, -x, +z, -z; then each breast's own down and up from kMotionSides: side A's, the +x
    // breast, and side B's, DOAX2's down and up split by its midline ramp), and its kMotionStateSize bytes from MPP +
    // kMotionState, past the pattern table, are the state of DOAX2's three springs, which the runtime keeps there
    // (runtime/game/breasts.cpp; zeros in the file, so that each load of the catalog starts them afresh, and savestates
    // hold them).
    inline constexpr uint32_t kMotionMarker = 0x58325350; // "X2SP"
    inline constexpr uint32_t kMotionPatterns = 11, kMotionState = 0x50, kMotionStateSize = 0xF0;
    inline constexpr uint32_t kMotionRest = 0, kMotionDown = 1, kMotionUp = 2, kMotionSway = 3, kMotionSides = 7;
    static_assert(28 + 4 * kMotionPatterns <= kMotionState, "the MPP's pattern table runs into the springs' state");
    static_assert(kMotionSides + 4 == kMotionPatterns, "side A's down and up, then side B's, end the patterns");
    // How much of side A's weights DOAX2's shaders give a vertex at stored x `x` (tnmodel.py's side_share): 1 beyond 3 cm on
    // +x, 0 beyond 3 cm on -x, linear between; side B's is the rest of 1. Patterns 7 and 8 are down and up times it, 9
    // and 10 times the rest.
    double SideShare(double x);
    // The skin under a swimsuit's cloth held back (tnmodel.py's cover_hold; analysis/doax2_swimsuits.md, Milestone 34): the
    // factor a place's motion relative to the cloth's over it is held to, from its distance to the nearest cloth at rest
    // and the farthest the blends take it relative to the cloth (each of the four weights' two patterns' longer, summed):
    // 1 where that stays kCoverMargin (1 mm) inside the ball no cloth reaches, or it doesn't move relative to the cloth
    // at all, else what does, 0 at the least (tnmodel.py's cover_factor).
    double CoverFactor(double distance, double most);
    // A factor faded toward the cloth's open edge `edge` m away: none at the edge, all of it from kCoverFade (20 mm) on, by
    // smoothstep between (tnmodel.py's cover_fade).
    double CoverFade(double edge, double factor);
    // Of a catalog's share of the loader's buffer, the most its cloth's work may take (tnmodel.py's CLOTH_WORK): a
    // converted catalog is at most its share less this, and a carrier's catalog is served at that size.
    inline constexpr uint64_t kClothWork = 0x80000;
    // How many skirt rings (type 2) a DOA4 catalog's physics list has: 0 for none, or a catalog it can't read.
    int Rings(const std::vector<uint8_t>& catalog);
    // How many chains (type 1) a DOA4 catalog's physics list has: 0 for none, or a catalog it can't read.
    int Chains(const std::vector<uint8_t>& catalog);
    // How many swinging pieces (type 0) a DOA4 catalog's physics list has: 0 for none, or a catalog it can't read.
    int Pieces(const std::vector<uint8_t>& catalog);

    struct Result
    {
        std::vector<uint8_t> model;      // empty on failure
        std::vector<uint8_t> catalog;    // the model's catalog, with the swimsuit's physics and the breast motion, or empty
        std::vector<std::string> report; // where each part went, which textures were halved, the physics or why not
        std::string error;               // why it failed
    };

    struct Options
    {
        int suitRoot = -1;   // the swimsuit's fit: -1 for the root whose joints are the body's
        bool hands = true;   // the costume's own hands (its hand objects' skin, which the game poses) rather than DOAX2's
        // The most bytes the model may be (0: any): over it, material 59's maps are left out first (their meshes drawn with
        // the map's mean), then the chains, then the costliest twins' aliases, and only then are uncompressed DOAX2
        // textures halved; afterwards the maps come back where they fit in the room left, the smallest first, every other
        // decision as it stands (analysis/doax2_swimsuits.md, Milestones 23 and 28).
        uint64_t budget = 0;
        // The swimsuit's catalog (the wear archive's entry after its model), whose physics then moves its skirt or dress
        // in DOA4 (analysis/doax2_swimsuits.md, Milestone 9): the model's catalog comes with it (Result::catalog), in the
        // character's `catalogShare` of the loader's buffer (0: any) with its cloth's work, which the game puts after it
        // (at most kClothWork), beside `headRings` skirt rings of the head's: a slot's array holds 8, and the slot has room
        // for 14 where none of the lists that can share it has a swinging piece (type 0), neither the list the conversion
        // keeps nor any of the girl's heads (`headPieces`, the most any of them has), and the swimsuit's own rings fit in
        // the array, so that only the head's go past it (Milestone 27). A frame that carries its head makes room in its
        // list, and a row of open sheets over the slot's room goes side by side in fewer (Milestone 17). Where the physics
        // can't be taken, the skirt stays rigid (the report says why).
        const std::vector<uint8_t>* suitCatalog = nullptr;
        int headRings = 0;
        int headPieces = 0;
        uint64_t catalogShare = 0;
        // The fit's chains (type 1: ties, bows, fringes; Milestone 20) come with its physics: those writing an object
        // relative to their anchor on the chest or the pelvis, each object into one of the frame's objects its draw program
        // doesn't name, or after the frame's own, beside `headChains` chains of the head's (a slot holds 128). A frame that
        // carries its head keeps its list, its chains that move only what the conversion hides giving their entries to the
        // swimsuit's (Milestone 21). Where they can't be taken, they're left out (the report says why).
        int headChains = 0;
        // The breast motion (analysis/doax2_swimsuits.md, Milestones 10, 12 to 15): the frame's chest morph (its
        // catalog's MPV slot 4, which DOA4's spring blends) names the converted chest, and through alias geometry records
        // the twins DOAX2's targets also move in other objects (straps, bands, the skin toward the collarbones and under
        // the bust), each cut in two so that only its moving part (the triangles with a vertex the targets move) is
        // CPU-written, its small buffers packed 256 bytes apart rather than a page each, and its rest drawn before it. They
        // move by DOAX2's down and up targets at a fixed share (0.67, tnmodel.py's MOTION_SCALE), its targets 1-4
        // (sideways, fore and aft) after them at theirs (SWAY_SCALE: 0.67 too), then its down and up again for each breast,
        // split by DOAX2's midline ramp, which the runtime blends by DOAX2's own springs (kMotionMarker; Milestones 25 and
        // 26), all faded to nothing only where a vertex they move meets one the morph can't write. The model's catalog
        // comes with it (Result::catalog, in the same share). The aliases never cost a texture: over the budget, the
        // costliest twins go without one, one by one, before any texture is halved; and a catalog over its share drops them
        // all before the motion (the motion then stops at those twins' seams, as before them). Where the motion can't be
        // taken, the chest stays rigid (the report says why).
        bool motion = true;
        // Another costume of the girl whose hands are bare (its .tpr and .cat: Tina's tin02), for a frame with no hands of
        // its own to keep (Tina's tin00, which has gloves): its hand skin goes into the frame's hand objects instead of
        // DOAX2's hands, posed by its MPV slots 0 and 1, which the model's catalog then always carries (Result::catalog;
        // analysis/doax2_swimsuits.md, Milestone 17). Where they can't be taken, DOAX2's hands (the report says why).
        const std::vector<uint8_t>* handsModel = nullptr;
        const std::vector<uint8_t>* handsCatalog = nullptr;
        // The swimsuit's archive and entry on the DOAX2 disc (wertwo.afs:290), which says whether it's one of DOAX2's 20 fur
        // swimsuits (tnmodel.py's FUR_SWIMSUITS; analysis/doax2_swimsuits.md, Milestone 24): their material-59 meshes are
        // then drawn with a black 1x1 in their map's place (no glitter) and DOA4's shell fur (mesh word 1), at DOAX2's
        // length in the catalog's section 0x600 (Result::catalog then always comes). Empty: none.
        std::string swimsuit;
    };

    // A DOA4 costume model (its .tpr and .cat: the frame the swimsuit goes into, any of the character's costumes)
    // wearing a DOAX2 body (chr.afs's <girl>1.tpr) and swimsuit (a wear model): tnmodel.py's convert.
    Result Convert(const std::vector<uint8_t>& costume, const std::vector<uint8_t>& catalog, const std::vector<uint8_t>& body,
        const std::vector<uint8_t>& swimsuit, const Options& options = {});

    // A DOA4 head model (its .tpr and .cat, as kasAA: the frame) wearing a DOAX2 head (chr.afs's v<girl><X><Y>.tpr, as
    // vksAA): the research prototype of tnmodel.py's convert_head, its hair rigid. Over `budget` bytes (0: any), its
    // uncompressed textures are halved.
    Result ConvertHead(const std::vector<uint8_t>& head, const std::vector<uint8_t>& catalog, const std::vector<uint8_t>& doax2Head,
        uint64_t budget = 0);

    // Which of the DOAX2 bodies (chr.afs's <girl>1.tpr) a DOAX2 swimsuit (a wear model) has a fit for, which Convert
    // takes: a root whose rig's joints are each within 1 mm of the body's, or else one of more nodes whose rig matches the
    // body's by structure, its extra nodes a long sarong's, a flap's, or objects its chains move (tnmodel.py's
    // fitting_root; analysis/doax2_swimsuits.md, Milestone 20). All false for a swimsuit it can't read. Each package needs only its header, the bytes before its data (HeaderSize), which give the
    // same answers as the whole.
    std::vector<bool> Fits(const std::vector<std::vector<uint8_t>>& bodies, const std::vector<uint8_t>& swimsuit);
    // An XPR2 package's header size (its bytes before its data) from its first 16 bytes, or 0 if it isn't one.
    uint64_t HeaderSize(const std::vector<uint8_t>& first);

    // Whether a costume carries its head: its catalog's draw program draws on the head joint rigid (Tina's costumes,
    // Helena's hel06, Ayane's aya05), so that no head model is loaded after it (tnmodel.py's carries_head). False for a
    // catalog it can't read.
    bool CarriesHead(const std::vector<uint8_t>& catalog);

    // The costume rebuilt unchanged, which checks the reader and the writer (tnmodel.py convert --identity).
    Result Rebuild(const std::vector<uint8_t>& costume);

    // A picture: straight-alpha RGBA rows, top to bottom (transparent where nothing is drawn).
    struct Picture
    {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> rgba; // empty on failure
        std::string error;         // why it failed
    };

    // Thumbnails of DOAX2 swimsuits for one girl's DOAX2 body (chr.afs's <girl>1.tpr), for choosing them in the game
    // (runtime/game/swimsuits.cpp): tools/swimthumb.py's render with --alone, in C++. As DOAX2's own lists show them
    // (analysis/doax2_swimsuits.md, Milestone 7): the swimsuit's fit for the body alone, without her, in its bind pose (the
    // arms out), turned 20 degrees, framed to the swimsuit, textured (alpha-tested where its meshes say) and lit, with a
    // depth buffer and 2x2 samples a pixel; of a fit's extra nodes, those the conversion takes (its cloth at rest, as the
    // skirts'), and its chains' objects at rest at their anchors (Milestone 20: the fit's, whatever the girl's frame, so
    // Tina's thumbnails show chains her conversions leave out). The body only chooses the fit. Pictures, not models: in
    // floats, so not the same to the bit on every PC (they're kept in the data directory, never compared or shared).
    class Thumbnailer
    {
    public:
        explicit Thumbnailer(std::vector<uint8_t> body);
        ~Thumbnailer();
        Thumbnailer(const Thumbnailer&) = delete;
        Thumbnailer& operator=(const Thumbnailer&) = delete;
        // Why the body can't be read, or empty.
        const std::string& Error() const { return m_error; }
        // The swimsuit (a wear model with a fit for the body; its catalog, the wear archive's next entry, says which of the
        // fit's extra nodes the conversion takes: empty for none), `width` x `height` pixels (up to 2048 each).
        // Any thread, as long as each Thumbnailer is used by one at a time.
        Picture Render(const std::vector<uint8_t>& swimsuit, const std::vector<uint8_t>& catalog, uint32_t width, uint32_t height) const;

    private:
        struct Body;
        std::unique_ptr<Body> m_body;
        std::string m_error;
    };
    // A texture's base level decoded as the thumbnails decode it (DXT1, DXT3, DXT5 or 8888, tiled or linear, its bytes
    // swapped as its fetch constant says): its fetch constant's six words and its data from its base address on. For
    // runtime_tests.
    Picture DecodeTextureLevel(const std::vector<uint32_t>& fetch, const std::vector<uint8_t>& data);
}
