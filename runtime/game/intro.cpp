// Skipping the intro (DOA4-specific addresses): with settings.ini's [game] skip_intro (or SKIP_INTRO) on, the game
// starts at its title, without the warning screen and the Team NINJA movie, which take about 75 s without a press and
// 21 s with one (a press ends the warning, but nothing ends the movie): the title's first frame comes at game frame 26
// or 27 rather than 4,513 (1,279 with a press at 1 s). The first 21 frames are the game's start, as at every boot.
//
// The intro is the mode task's phase 0 (menus.cpp), which nothing returns to; its update, sub_82403518, runs all of it
// on the mode task's fiber, a frame at a time: below 59.9 Hz it asks for 60 Hz (sub_82406458), then shows the warning
// screen (sub_82403610), presents a frame (sub_82402F60), plays movie table entry 18 (sub_8242A168: ninja_vi_hd.sfd,
// 1280x720 at 60 fps, 20 s ending on the Team NINJA logo) and presents frames until sub_8242A3A8 says it's done, with no
// input check, then stops it (sub_8242A0F0), presents another frame and asks for phase 1, the title.
//
// The warning screen (sub_82403610) frees player slot 0's resources, loads its picture into the scratch area
// (sub_823A7130, which starts UI task 26 with a 30-frame fade), and waits for a press on any pad (sub_82404AD0) or the
// task's end (sub_823A7370), about 55 s; then it ends the task (sub_82388B88) and frees the picture (sub_823B8780). It
// does none of that, returning at once, when the game system's +0x50044 (0x83353DE4) is set: the archives are read from
// the hard disk's cache partition. At boot, where the utility drive mounted (+0x50040, sub_824F4210), the game compares
// its copies (cache:\cmn.afs and six more) with the disc's (sub_82385BD0) and reads them from the cache when they match
// (sub_82385EE8), or copies them on a thread (sub_823855D0) and switches to them once it's done (sub_82401CD8). So on a
// console with a hard disk every boot after the first skips the warning, and that's the skip here: the warning returns at
// once, as there, without the flag, which sub_82385160 also reads (with +0x50040) as "this archive is in the cache". Here
// the utility drive doesn't mount (CMakeLists.txt's GAME_UTILITY_DRIVE), so the game itself never skips it.
//
// The movie: sub_8242A3A8 (the player at 0x833F8070, which isn't done while Sofdec's status, sub_829D0A68, is 1 or 2,
// starting or playing) answers "done" to the intro's two calls, which their return addresses tell apart, so the game
// stops the movie its own way before its first picture, as a press ends a story's ending (phase 5, sub_824046D8):
// sub_8242A0F0 stops and destroys the player (sub_829D23B0, sub_829D39A0), frees its buffers, gives the background music
// back and puts back the renderer's flags the movie changed. Stopped so soon, the player never opens the movie's file
// (CRI's server would on its next pass), and no thread starts or ends: Sofdec decodes on CRI's threads, made at startup.
// The rest of the intro runs as ever. The other movies, the story endings and the Movie Theater's (the front end's screen
// 12, sub_8253B1B8), ask from elsewhere and play as ever; the title's attract sequence (after 1,824 frames without a
// press) plays none, but the night flyover and demo fights.
//
// Netplay: booting is each machine's own (GameState::MenuState's kLocal, until the title), as a press that ends the
// warning is, so a session's handshake doesn't compare the setting: a session plays alike whether either machine skips.
#include "guest_abi.h"
#include "log.h"
#include "netplay/frame.h"
#include "settings.h"

extern "C" PPC_FUNC(__imp__sub_82403610);
extern "C" PPC_FUNC(__imp__sub_8242A3A8);

namespace
{
    constexpr uint32_t kIntroMovieStarted = 0x82403558; // sub_82403518: the check after sub_8242A168(18)
    constexpr uint32_t kIntroMovieFrame = 0x824035AC;   // and the check after each frame of the movie
}

// The warning screen, called only by the intro.
PPC_FUNC(sub_82403610)
{
    if (settings::SkipIntro())
    {
        LOG_INFO("Intro: skipped the warning screen, at frame %llu", (unsigned long long)netplay::Frame());
        return;
    }
    __imp__sub_82403610(ctx, base);
}

// Whether the movie playing is done (r3: 1 if so).
PPC_FUNC(sub_8242A3A8)
{
    const uint32_t site = uint32_t(ctx.lr);
    if ((site == kIntroMovieStarted || site == kIntroMovieFrame) && settings::SkipIntro())
    {
        if (site == kIntroMovieStarted)
            LOG_INFO("Intro: stopping the opening movie as it starts, at frame %llu", (unsigned long long)netplay::Frame());
        ctx.r3.u64 = 1;
        return;
    }
    __imp__sub_8242A3A8(ctx, base);
}
