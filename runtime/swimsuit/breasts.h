#pragma once

// DOAX2's breast motion on a converted chest (analysis/doax2_swimsuits.md, Milestones 25 and 26): the springs DOAX2
// drives it with, and the weights DOA4's chest morph blends its patterns by. The game's side, the hooks that step them
// and write the weights, is runtime/game/breasts.cpp.
//
// DOAX2 blends its chest's morph targets in its vertex shaders by weights its springs set every frame (sub_8248A438,
// from sub_8248A730's steps of sub_82489E58), with two weight sets: a vertex beyond 3 cm on +x (side A) takes base + |X|
// (T_x - base) + |Z| (T_z - base) + |Ya| (T_y - base), one beyond 3 cm on -x (side B) the same with |Yb|, and one between
// them both, lerped across the midline. X and Z come from one spring on the chest (its third block: an anchor 1 m before
// the chest at head height, (0, 0.3, 1.0) in joint 0's frame, which the torso's twist and lean swing hard), each
// breast's Y from a spring of its own on its upper arm (its first two blocks, on joints 8 and 14, the first pulled
// toward the second). The converter puts DOAX2's targets 1-4 (+x, -x, +z, -z) after DOA4's rest, down and up as the
// converted chest's patterns 3 to 6, then DOAX2's down and up again for each side, split by DOAX2's midline ramp, as
// patterns 7 to 10 (tnmodel.h's kMotionPatterns): DOA4's writer in its general case (sub_82373E50's case 3,
// sub_823763A0: the sum of n weighted patterns) then blends DOAX2's two weight sets exactly, the lerp included, since
// it's linear in the weights. DOA4's own spring (k) still runs, but moves nothing drawn on a converted chest; DOA4's own
// costumes keep it.
//
// The springs run at DOAX2's rate: DOAX2 steps them once a 30 fps frame and draws the output one step back, interpolated
// between its last two steps by its accumulator's fraction (sub_8248A730), so a 60 Hz frame is half a step (dt 0.5): a
// step every second frame, the output between the last two. That is DOAX2's dynamics exactly, its constants as they
// are; milestone 11's 60 Hz constants approximate them, and move the cups about a fifth less.
#include <cstdint>

namespace swimsuits::breasts
{
    // Has the converted chests move by DOAX2's springs (runtime/game/breasts.cpp's hooks act on them): main thread, before
    // the game runs, only with the swimsuits on, outside a netplay session (runtime/main.cpp). Without it the hooks call
    // the game's own functions and do nothing else (Moving: their one test).
    namespace detail
    {
        inline bool g_moving = false;
    }
    inline void MoveConverted()
    {
        detail::g_moving = true;
    }
    inline bool Moving()
    {
        return detail::g_moving;
    }

    // A joint's world transform, row vectors (world = local * r + t), as both games keep their joints' matrices.
    struct Joint
    {
        double r[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        double t[3] = {};
    };
    // A fighter's joint as the physics sees it, M[j] * W (row vectors), from the guest's two 4x4 matrices (rows).
    Joint Compose(const float joint[16], const float world[16]);

    // The joints DOAX2's three springs ride on (its table 0x82C37D7C; DOA4's skeleton numbers them alike): side A's up and
    // down on joint 8, the +x upper arm, side B's on joint 14, the -x one, and the shared x and z on joint 0, the chest.
    inline constexpr uint32_t kSpringJoints[3] = { 8, 14, 0 };

    // One of DOAX2's springs (a block of sub_82489E58's state), each axis's: its place in weight units, the place a step
    // before, its velocity, its anchor's world place at the last step and that step's d (the anchor's motion in the joint's
    // frame, the other way); and its 10-step counter, which keeps the coupling off while it runs, and its coupling factor,
    // both acting on the first block alone.
    struct Block
    {
        double anchor[3] = {};
        double pos[3] = {}, prev[3] = {}, vel[3] = {}, d[3] = {};
        int32_t counter = 0;
        double c = 0.0;
    };

    // DOAX2's springs' state, a girl's three blocks (as kSpringJoints) and its accumulator. The converted chest's morph
    // keeps it in its catalog's MPP (tnmodel.h's kMotionState: Load and Store, big-endian floats, as the guest's memory
    // holds it).
    struct Springs
    {
        bool running = false; // false: anchored afresh at its next frame (a reset)
        double acc = 0.0;     // DOAX2's accumulator (sub_8248A730's S+372)
        double out[4] = {};   // the last frame's output: Ya (block 0's y), Yb (block 1's y), X and Z (block 2's x and z)
        Block block[3];
    };
    inline constexpr uint32_t kStateSize = 0xF0;
    void Load(Springs& springs, const uint8_t* bytes);
    void Store(const Springs& springs, uint8_t* bytes);

    // One frame at DOA4's 60 Hz on this frame's joints (kSpringJoints' order): DOAX2's reset if they aren't running (each
    // anchor's place now, the accumulator at 1), then the steps half a 30 Hz frame makes, and the output between the last
    // two steps. A frame on a joint that isn't finite gives 0 and resets them at the next.
    void Frame(Springs& springs, const Joint joints[3]);

    // The converted chest morph's blend (sub_82373E50's case 3, its n = 5 pairs at the channel's +12 and +44): the rest
    // pattern; side A's up at |Ya| when Ya is below 0, else its down (DOAX2's sub_8248A438: stream 5 or 6 by the sign),
    // and side B's at |Yb| likewise; DOAX2's +x or -x (by X's sign, stream 1 or 4) at |X|, and its +z or -z (stream 2 or
    // 3) at |Z|; the rest's weight what the others leave of 1 (negative beyond it, as DOAX2's own).
    struct Blend
    {
        uint32_t pattern[5];
        float weight[5];
    };
    Blend Weights(double ya, double yb, double x, double z);
}
