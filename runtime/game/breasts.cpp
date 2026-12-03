// DOAX2's breast motion on the converted chests, each breast's own bounce, the sway and the fore-and-aft, and their cup
// pendants drawn on this frame's cups (DOA4-specific addresses; GAME_SWIMSUITS, swimsuit/breasts.h;
// analysis/doax2_swimsuits.md, Milestones 25 and 26).
//
// A fighter's chest morph is its loader slot's channel record C (0x8302E5A8 + 116 x slot): +0 the morph (the catalog's
// MPV slot 4's MPP), +8 the model, +12 the patterns' indices and +44 their weights (8 pairs), +76 their count for the
// general writer, +80 the two vertex buffers' pending bits, +112 a reset pending. Each frame the main thread's update
// (sub_8234F030 -> sub_82371DC0) calls sub_823733E8(fighter, slot), which steps DOA4's spring (unless paused, or the
// spring's gate is off, when it leaves C alone; with a reset pending it resets instead) and writes its weights for the
// apply, sub_82373E50(C): |k| on the down or up pattern, the rest on the rest, both buffers pending. The physics job
// (sub_8234A038, on the workers the frame's gate starts after the update) applies it, writing the vertex buffer the
// frame draws, before its chains; but the chains' anchors are read again at draw time on the main thread, which doesn't
// wait for the workers, so the cup pendants were drawn where their cups were two frames before (the research's
// drawrace).
//
// For a converted chest's morph (tnmodel.h's kMotionMarker: eleven patterns, DOAX2's targets 1-4 after DOA4's three, then
// each side's down and up, and DOAX2's springs' state), sub_823733E8's replacement, after the game's own:
// - on a frame the game refreshed the weights (as it decides it: a reset pending, or neither paused nor the gate off),
//   steps DOAX2's three springs on this frame's joints (M[f][j] W[f] for joints 8, 14 and 0, swimsuit/breasts.h) and
//   writes the general writer's five pairs over the game's two: the rest, side A's up or down at |Ya|, side B's at |Yb|,
//   DOAX2's +x or -x at |X|, its +z or -z at |Z|; DOA4's own spring (k) still steps, but its down or up isn't drawn;
// - then, if the fighter is drawn (the physics job's own conditions: sub_8234F030's visible path), applies the morph
//   right there, DOA4's own apply on the main thread, so the draw's anchor read sees this frame's cups, and the job's
//   apply finds its buffer's bit clear and returns. Every frame: on the frames after a refresh (paused) it writes the
//   pending buffer as the job would.
// sub_8234A460's replacement (the spring's reset, from its four callers: a load, the phase setup, a pending reset, the
// update's pulse) has DOAX2's springs anchored afresh at their next frame, all three.
//
// Off: with the option off, or in a netplay session, nothing is converted or composed and the hooks call the game's own
// functions after one test (breasts::Moving); with it on, they act only on a morph that carries the marker, which only
// the converter's catalogs do (DOA4's own hold 1 there): the game's own costumes run as without them.
#include "guest_abi.h"
#include "log.h"
#include "swimsuit/breasts.h"
#include "swimsuit/tnmodel.h"

#include <bit>
#include <cstdint>
#include <iterator>

#if GAME_SWIMSUITS

extern "C" PPC_FUNC(__imp__sub_823733E8);
extern "C" PPC_FUNC(__imp__sub_8234A460);
extern "C" PPC_FUNC(__imp__sub_82373E50);

namespace
{
    namespace breasts = swimsuits::breasts;

    constexpr uint32_t kChannels = 0x8302E5A8, kChannelSize = 116, kSlots = 4; // slot 4's channel record C, a loader slot
    constexpr uint32_t kJoints = 0x8302F090, kFighterJoints = 2048, kJointSize = 64; // M[f][j]: + 2048 f + 64 j (joint 0 the chest)
    constexpr uint32_t kWorlds = 0x83031300, kWorldSize = 64, kFighters = 4; // W[f]
    constexpr uint32_t kPause = 0x82FCC8DF, kGate = 0x82FCC8DE, kGateSpring = 0x10; // sub_823733E8's tests
    // sub_8234F030's visible path, where the physics job is queued: the fighter's float at least the constant's, and the
    // word at 0x831A5FB8 zero.
    constexpr uint32_t kVisible = 0x83033CA8, kVisibleFrom = 0x8217E8F4, kHidden = 0x831A5FB8;
    constexpr uint32_t kMagicMPP = 0x4D505000; // "MPP\0"

    float LoadF32(uint32_t address)
    {
        return std::bit_cast<float>(guest::LoadU32(address));
    }

    // The converted chest's morph a loader slot's channel names (its MPP), or 0.
    uint32_t Converted(uint32_t channel)
    {
        const uint32_t mpp = guest::LoadU32(channel);
        if (!mpp || (mpp & 3) || guest::LoadU32(mpp) != kMagicMPP || guest::LoadU32(mpp + 4) != tnmodel::kMotionMarker ||
            guest::LoadU32(mpp + 20) != tnmodel::kMotionPatterns)
            return 0;
        return mpp;
    }

    // A fighter's joint as the physics sees it, M[f][j] W[f].
    breasts::Joint JointOf(uint32_t fighter, uint32_t joint)
    {
        float m[16], w[16];
        for (uint32_t i = 0; i < 16; i++)
        {
            m[i] = LoadF32(kJoints + kFighterJoints * fighter + kJointSize * joint + 4 * i);
            w[i] = LoadF32(kWorlds + kWorldSize * fighter + 4 * i);
        }
        return breasts::Compose(m, w);
    }
}

PPC_FUNC(sub_823733E8)
{
    if (!breasts::Moving())
    {
        __imp__sub_823733E8(ctx, base);
        return;
    }
    const uint32_t fighter = ctx.r3.u32, slot = ctx.r4.u32;
    const uint32_t channel = kChannels + kChannelSize * (slot % kSlots);
    const bool refreshed = guest::LoadU32(channel + 112) != 0 || (*guest::ToHost(kPause) == 0 && (*guest::ToHost(kGate) & kGateSpring));
    __imp__sub_823733E8(ctx, base);
    const uint32_t mpp = fighter < kFighters && slot < kSlots ? Converted(channel) : 0;
    if (!mpp)
        return;
    static uint32_t logged[kSlots] = {};
    if (logged[slot] != mpp)
    {
        logged[slot] = mpp;
        LOG_INFO("Swimsuits: loader slot %u's chest morph (MPP %08X, the springs' state at %08X) moves by DOAX2's springs", slot, mpp,
            mpp + tnmodel::kMotionState);
    }
    if (refreshed)
    {
        // DOAX2's springs, their state in the converted morph's catalog (guest memory the loader slot's catalog buffer
        // holds).
        breasts::Springs springs;
        uint8_t* state = guest::ToHost(mpp + tnmodel::kMotionState);
        breasts::Load(springs, state);
        breasts::Joint joints[3];
        for (uint32_t k = 0; k < 3; k++)
            joints[k] = JointOf(fighter, breasts::kSpringJoints[k]);
        breasts::Frame(springs, joints);
        guest::BeforeHostWrite(mpp + tnmodel::kMotionState, breasts::kStateSize);
        breasts::Store(springs, state);
        // The five pairs over the game's two (its down or up pattern at +12, |k| at +44: sub_823733E8's).
        const breasts::Blend blend = breasts::Weights(springs.out[0], springs.out[1], springs.out[2], springs.out[3]);
        constexpr uint32_t n = uint32_t(std::size(blend.pattern));
        guest::BeforeHostWrite(channel + 12, 4 * n);
        guest::BeforeHostWrite(channel + 44, 4 * n);
        guest::BeforeHostWrite(channel + 76, 4);
        for (uint32_t i = 0; i < n; i++)
        {
            guest::StoreU32(channel + 12 + 4 * i, blend.pattern[i]);
            guest::StoreU32(channel + 44 + 4 * i, std::bit_cast<uint32_t>(blend.weight[i]));
        }
        guest::StoreU32(channel + 76, n);
    }
    // The apply here, before the physics job's, where the job would: the fighter drawn, a buffer pending, its model.
    const bool drawn = !(LoadF32(kVisible + 4 * fighter) < LoadF32(kVisibleFrom)) && guest::LoadU32(kHidden) == 0;
    if (drawn && guest::LoadU32(channel + 80) && guest::LoadU32(channel + 8))
    {
        ctx.r3.u64 = channel;
        __imp__sub_82373E50(ctx, base);
    }
}

PPC_FUNC(sub_8234A460)
{
    if (!breasts::Moving())
    {
        __imp__sub_8234A460(ctx, base);
        return;
    }
    const uint32_t slot = ctx.r3.u32;
    __imp__sub_8234A460(ctx, base);
    // The springs' state word 0 cleared: all three anchor afresh at their next frame (swimsuit/breasts.h's Frame).
    // At a load's reset the channel still names the slot's earlier catalog's morph, over the new catalog's bytes (the new
    // one's MPV is parsed after): those carry the marker only where the new catalog's morph is too, its state zero there
    // already, or past the new catalog's end, bytes nothing reads.
    if (const uint32_t mpp = slot < kSlots ? Converted(kChannels + kChannelSize * slot) : 0)
    {
        guest::BeforeHostWrite(mpp + tnmodel::kMotionState, 4);
        guest::StoreU32(mpp + tnmodel::kMotionState, 0);
    }
}

#endif
