cmake_minimum_required(VERSION 3.25)

# MSVC_DEBUG_INFORMATION_FORMAT lets the generated code build without debug info.
cmake_policy(SET CMP0141 NEW)

# The game. GAME_PREFIX names the targets and, in lower case, the executable (doa4.exe) and its log; the runtime
# reads its environment variables with it (DOA4_TRACE, ...) and gets GAME_TITLE for its window and messages. The
# runtime's sources only use these macros, so they can stay the same as doax2-recomp's. GAME_VERSION is the version of
# the game it supports, when the game had more than one (DOAX2 had one: none), and GAME_REGION the regions of the disc;
# with the title they make GAME_DISC, the supported version's disc ("Dead or Alive 4 (Rev 1) (USA, Europe)"), and
# without the version GAME_ANY_DISC, the disc image the launcher and the messages ask players for ("Dead or Alive 4
# (USA/Europe)", the regions joined by slashes): a release also plays the game's other versions' discs, with their
# version patches (runtime/disc_image.h). GAME_LAUNCHER names the launcher, what a player starts in a release ("DOA4
# Launcher.exe", runtime/launcher/).
set(GAME_PREFIX DOA4)
set(GAME_TITLE "Dead or Alive 4")
set(GAME_VERSION "Rev 1")
set(GAME_REGION "USA, Europe")
if (GAME_VERSION)
    set(GAME_DISC "${GAME_TITLE} (${GAME_VERSION}) (${GAME_REGION})")
else()
    set(GAME_DISC "${GAME_TITLE} (${GAME_REGION})")
endif()
string(REPLACE ", " "/" GAME_REGIONS "${GAME_REGION}")
set(GAME_ANY_DISC "${GAME_TITLE} (${GAME_REGIONS})")
string(TOLOWER "${GAME_PREFIX}" GAME_EXECUTABLE)
set(GAME_LAUNCHER "${GAME_PREFIX} Launcher")
# GAME_UTILITY_DRIVE: whether the hard disk has its raw Partition0, where XAPI keeps the header of the cache partition a
# title mounts as cache: (its secure utility drive), formatting a cache partition for it on first use. DOAX2 copies its
# archives there, as on a console. DOA4 would copy seven (chrone, chrtwo, chrthree, spr, snd, mot and cmn.afs: 2.07 GB)
# in the background as it plays, which a PC's disc image doesn't need, and which a netplay session's rollbacks would
# meet half done; without Partition0 its cache doesn't mount and it reads them from the disc (runtime/main.cpp).
set(GAME_UTILITY_DRIVE 0)
# GAME_SYSTEM_UI_NOTIFICATIONS: whether system UIs (answered at once, runtime/xam/ui.cpp) tell the game's listeners they
# opened and closed (XN_SYS_UI). DOAX2's XBOX LIVE menu waits for them. DOA4 doesn't, and a listener of XAPI's that it
# stops polling as Versus's first screen shows its message boxes, and polls again at the fight's start, would hear of
# them there and run the fight's intro 3 frames late, which a savestate taken there doesn't hold (the listeners' queues
# are the host's): its sync test failed.
set(GAME_SYSTEM_UI_NOTIFICATIONS 0)
# GAME_NETPLAY: whether the launcher offers netplay, which needs a game layer for it (one that registers
# netplay::GameState, runtime/netplay/game_state.h): DOA4 has one; DOAX2 doesn't (its online play would be an emulated
# Xbox Live: ANALYSIS.md, Phase 8), so its launcher just plays.
set(GAME_NETPLAY 1)
# GAME_SKIP_INTRO: whether the launcher's Options window offers skipping the intro ([game] skip_intro in settings.ini,
# runtime/settings.h), which needs a game layer that skips it: DOA4's starts at the title, without the warning screen and
# the Team NINJA movie (runtime/game/intro.cpp); DOAX2 has none.
set(GAME_SKIP_INTRO 1)
# GAME_SWIMSUITS: whether the launcher's Options window offers Dead or Alive Xtreme 2's swimsuits on the girls both games
# have, converted from the player's DOAX2 disc image at the game's start (settings.ini's [swimsuits],
# runtime/swimsuit/swimsuits.h; analysis/doax2_swimsuits.md): DOA4's; DOAX2 has none.
set(GAME_SWIMSUITS 1)
# GAME_ONLINE_ACHIEVEMENTS: the title's achievements that only play on Xbox Live earns, which the port doesn't have
# (IDs, and ranges first-last, with commas between): the launcher's Achievements window shows them apart. DOA4's are DOA
# Online's.
set(GAME_ONLINE_ACHIEVEMENTS "35-52")
# GAME_KEYBOARD_INPUTS: the controller's inputs the launcher's Keyboard tab offers keys for (runtime/keyboard.h), those
# the game's code reads (a key on another would do nothing): settings.ini's names, "dpad", "left_stick" and "right_stick"
# for their four directions. DOA4 reads all of them (ANALYSIS.md, Phase 5, The Keyboard tab): the right stick moves a
# fighter where neither the D-pad nor the left stick does and turns Watch mode's camera, the left stick's deflection
# moves that camera too, and the clicks are Sparring's and the camera's.
set(GAME_KEYBOARD_INPUTS "a b x y lb rb lt rt back start dpad left_stick left_stick_click right_stick right_stick_click")
# GAME_LAUNCHER_ICON: the launcher's icon, its file's and its windows' (runtime/launcher/launcher.rc.in), or empty for
# Windows' default. DOA4's is original art, a chrome 4.
set(GAME_LAUNCHER_ICON "${CMAKE_SOURCE_DIR}/runtime/launcher/launcher.ico")
# GAME_LAUNCHER_ART: whether the launcher's banner and background draw DOA4's motifs (runtime/launcher/theme.cpp:
# sakura petals, a crimson damask, ice-blue ribbons), or, 0, their gradients plain. Whether the launcher stays shared
# with DOAX2 or becomes each game's own is to be decided (ANALYSIS.md, Phase 5, Packaging, The launcher, The window,
# Its metallic look).
set(GAME_LAUNCHER_ART 1)

# The LZMA SDK's decoder (below) is C, which clang-cl compiles too: C's compiler is C++'s unless one is named (build.cmd
# names C++'s, and a build directory configured before C was one of the languages has only C++'s).
if (CMAKE_CXX_COMPILER AND NOT CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER "${CMAKE_CXX_COMPILER}")
endif()
project(${GAME_PREFIX}Recomp C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The C++ runtime is linked in, so the game needs no Visual C++ Redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# RelWithDebInfo is the everyday build: inline like Release (CMake's default /Ob1 only inlines
# functions marked inline, which leaves small helpers in hot runtime paths as calls).
string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")

if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "The generated code requires Clang (use clang-cl on Windows)")
endif()

get_filename_component(XENONRECOMP_SIBLING "${CMAKE_SOURCE_DIR}/../XenonRecomp" ABSOLUTE)
set(XENONRECOMP_ROOT "${XENONRECOMP_SIBLING}" CACHE PATH "XenonRecomp checkout (for simde headers)")
set(SIMDE_INCLUDE_DIR "${XENONRECOMP_ROOT}/thirdparty/simde")
if (NOT EXISTS "${SIMDE_INCLUDE_DIR}/x86/sse.h")
    message(FATAL_ERROR "simde not found at ${SIMDE_INCLUDE_DIR}; set XENONRECOMP_ROOT")
endif()
set(XXHASH_INCLUDE_DIR "${XENONRECOMP_ROOT}/thirdparty/xxHash")
if (NOT EXISTS "${XXHASH_INCLUDE_DIR}/xxhash.h")
    message(FATAL_ERROR "xxHash not found at ${XXHASH_INCLUDE_DIR}; set XENONRECOMP_ROOT")
endif()

# Recompiled game code (generated by XenonRecomp into ppc/, git-ignored), built into a module of its own below.
file(GLOB PPC_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/ppc/*.cpp")
if (NOT PPC_SOURCES)
    message(FATAL_ERROR "No generated code in ppc/; run XenonRecomp with config/${GAME_PREFIX}.toml first")
endif()

# The LZMA SDK's decoder (third_party/lzma: 7-Zip's LzmaDec.c, public domain, unmodified), which decompresses version
# patches' streams (runtime/version_patch.cpp): a library of its own for the runtime, the launcher and the tests, built
# without warnings, since its code isn't ours to change.
add_library(lzmadec STATIC third_party/lzma/LzmaDec.c)
target_include_directories(lzmadec PUBLIC third_party/lzma)
target_compile_options(lzmadec PRIVATE /w)

# The converter of DOAX2's swimsuits into DOA4's costume models (runtime/swimsuit/tnmodel.h: tools/tnmodel.py's convert
# in C++, byte for byte): bytes in, bytes out, a library of its own so that the launcher can link it too.
add_library(tnmodel STATIC runtime/swimsuit/tnmodel.cpp)
target_include_directories(tnmodel PUBLIC runtime)

# Runtime: everything except main(), shared by the game executable and the tests.
# An OBJECT library, not STATIC: import implementations override weak stubs, and a linker never
# pulls a static library member just to replace a weak definition, so they'd be silently dropped.
add_library(${GAME_PREFIX}Runtime OBJECT
    runtime/config.cpp
    runtime/settings.cpp
    runtime/settings_file.cpp
    runtime/keyboard.cpp
    runtime/disc_image.cpp
    runtime/version_patch.cpp
    runtime/crash_handler.cpp
    runtime/guest_memory.cpp
    runtime/guest_setjmp.cpp
    runtime/guest_traps.cpp
    runtime/imports.cpp
    runtime/module/crt_exports.cpp
    runtime/page_heap.cpp
    runtime/store_miss.cpp
    runtime/swimsuit/breasts.cpp
    runtime/swimsuit/highlights.cpp
    runtime/swimsuit/swimsuits.cpp
    runtime/kernel/crypt.cpp
    runtime/kernel/file_exports.cpp
    runtime/kernel/memory.cpp
    runtime/kernel/misc.cpp
    runtime/kernel/module.cpp
    runtime/kernel/objects.cpp
    runtime/kernel/printf.cpp
    runtime/kernel/rtl_string.cpp
    runtime/kernel/sync.cpp
    runtime/kernel/thread_exports.cpp
    runtime/kernel/threads.cpp
    runtime/kernel/time.cpp
    runtime/kernel/variables.cpp
    runtime/kernel/video.cpp
    runtime/kernel/xconfig.cpp
    runtime/netplay/fingerprint.cpp
    runtime/netplay/frame.cpp
    runtime/netplay/game_state.cpp
    runtime/netplay/heaps.cpp
    runtime/netplay/identity.cpp
    runtime/netplay/session.cpp
    runtime/netplay/input_log.cpp
    runtime/netplay/page_log.cpp
    runtime/netplay/replay.cpp
    runtime/netplay/rollback_test.cpp
    runtime/netplay/savestates.cpp
    runtime/netplay/state_census.cpp
    runtime/netplay/sync_test.cpp
    runtime/netplay/write_tracker.cpp
    runtime/gpu/command_processor.cpp
    runtime/gpu/d3d12/d3d12_renderer.cpp
    runtime/gpu/d3d12/device.cpp
    runtime/gpu/d3d12/overlay.cpp
    runtime/gpu/d3d12/pipelines.cpp
    runtime/gpu/d3d12/presenter.cpp
    runtime/gpu/d3d12/render_targets.cpp
    runtime/gpu/d3d12/resources.cpp
    runtime/gpu/d3d12/scaled_resolves.cpp
    runtime/gpu/d3d12/shader_compiler.cpp
    runtime/gpu/d3d12/shared_memory.cpp
    runtime/gpu/d3d12/texture_cache.cpp
    runtime/gpu/memory_watch.cpp
    runtime/gpu/sharp2d.cpp
    runtime/gpu/state_audit.cpp
    runtime/gpu/xenos.cpp
    runtime/gpu/shader/hlsl.cpp
    runtime/gpu/shader/shader.cpp
    runtime/ui/notices.cpp
    runtime/ui/panels.cpp
    runtime/ui/picker.cpp
    runtime/ui/window.cpp
    runtime/util/image.cpp
    runtime/util/memory_search.cpp
    runtime/util/memory_trace.cpp
    runtime/util/png.cpp
    runtime/util/profiler.cpp
    runtime/util/write_watch.cpp
    runtime/audio/audio_system.cpp
    runtime/audio/xma.cpp
    runtime/kernel/audio_exports.cpp
    runtime/xam/achievement_file.cpp
    runtime/xam/achievements.cpp
    runtime/xam/content.cpp
    runtime/xam/input.cpp
    runtime/xam/messages.cpp
    runtime/xam/misc.cpp
    runtime/xam/net.cpp
    runtime/xam/spa.cpp
    runtime/xam/ui.cpp
    runtime/xam/user.cpp
    runtime/xam/xmp.cpp
    runtime/vfs/host_device.cpp
    runtime/vfs/iso_device.cpp
    runtime/vfs/vfs.cpp)
target_include_directories(${GAME_PREFIX}Runtime PUBLIC runtime "${CMAKE_SOURCE_DIR}/ppc" "${SIMDE_INCLUDE_DIR}" "${XXHASH_INCLUDE_DIR}")
target_link_libraries(${GAME_PREFIX}Runtime PUBLIC xinput winmm xaudio2 ole32 d3d12 dxgi d3dcompiler dxguid dbghelp synchronization bcrypt ws2_32
    windowscodecs lzmadec tnmodel)
target_compile_options(${GAME_PREFIX}Runtime PUBLIC /arch:AVX "/FI${CMAKE_SOURCE_DIR}/runtime/ppc_overrides.h")
# The generated code's store map misses (preserve_all) must keep the YMM registers' upper halves: no vzeroupper on
# return (runtime/store_miss.cpp).
set_source_files_properties(runtime/store_miss.cpp PROPERTIES COMPILE_OPTIONS "/clang:-mno-vzeroupper")
target_compile_definitions(${GAME_PREFIX}Runtime PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    "GAME_PREFIX=\"${GAME_PREFIX}\"" "GAME_TITLE=\"${GAME_TITLE}\"" "GAME_VERSION=\"${GAME_VERSION}\"" "GAME_DISC=\"${GAME_DISC}\""
    "GAME_ANY_DISC=\"${GAME_ANY_DISC}\"" "GAME_EXECUTABLE=\"${GAME_EXECUTABLE}\"" "GAME_LAUNCHER=\"${GAME_LAUNCHER}.exe\""
    "GAME_SYSTEM_UI_NOTIFICATIONS=${GAME_SYSTEM_UI_NOTIFICATIONS}" "GAME_SWIMSUITS=${GAME_SWIMSUITS}"
    "GAME_KEYBOARD_INPUTS=\"${GAME_KEYBOARD_INPUTS}\"")
# The build's configuration, which netplay's handshake reports with the build (runtime/netplay/identity.h).
target_compile_definitions(${GAME_PREFIX}Runtime PRIVATE "GAME_BUILD_CONFIG=\"$<CONFIG>\"")

# FFmpeg's libavcodec decodes XMA audio and the music player's MP3s (libswresample converts those): a shared LGPL
# build in third_party/ffmpeg (tools\getffmpeg.ps1 fetches it). Without it everything builds and runs, but XMA audio
# and the music player are silent.
set(FFMPEG_ROOT "${CMAKE_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg shared build (include, lib, bin)")
file(GLOB FFMPEG_DLLS "${FFMPEG_ROOT}/bin/avcodec-*.dll" "${FFMPEG_ROOT}/bin/avutil-*.dll" "${FFMPEG_ROOT}/bin/swresample-*.dll")
if (EXISTS "${FFMPEG_ROOT}/include/libavcodec/avcodec.h" AND EXISTS "${FFMPEG_ROOT}/lib/avcodec.lib" AND FFMPEG_DLLS)
    target_include_directories(${GAME_PREFIX}Runtime PUBLIC "${FFMPEG_ROOT}/include")
    target_link_libraries(${GAME_PREFIX}Runtime PUBLIC "${FFMPEG_ROOT}/lib/avcodec.lib" "${FFMPEG_ROOT}/lib/avutil.lib"
        "${FFMPEG_ROOT}/lib/swresample.lib")
    target_compile_definitions(${GAME_PREFIX}Runtime PUBLIC HAVE_FFMPEG=1)
else()
    set(FFMPEG_DLLS "")
    message(WARNING "FFmpeg not found in ${FFMPEG_ROOT}: XMA audio will be silent (run tools\\getffmpeg.ps1)")
endif()

# The executable's own code: main(), the module's loader, and runtime/game/, which holds replacements for specific
# recompiled game functions (PPC_FUNC(sub_*) definitions, which the generated code's calls reach instead of its own)
# and the mid-asm hooks config/DOA4.toml places inside them, keyed by DOA4's addresses. An OBJECT library, so
# tools/moduledefs.py can read its objects before the executable links.
add_library(${GAME_PREFIX}Game OBJECT
    runtime/main.cpp
    runtime/module/loader.cpp
    runtime/game/breasts.cpp
    runtime/game/fibers.cpp
    runtime/game/fight.cpp
    runtime/game/frame_time.cpp
    runtime/game/frame_times.cpp
    runtime/game/heap.cpp
    runtime/game/help_bar.cpp
    runtime/game/intro.cpp
    runtime/game/journal.cpp
    runtime/game/main_loop.cpp
    runtime/game/menus.cpp
    runtime/game/netplay_state.cpp
    runtime/game/online.cpp
    runtime/game/quit_to_desktop.cpp
    runtime/game/random.cpp
    runtime/game/sharp2d.cpp
    runtime/game/swimsuits.cpp
    runtime/game/unlocks.cpp
    runtime/game/versus.cpp
    runtime/game/video_menu.cpp
    runtime/game/waits.cpp)
target_link_libraries(${GAME_PREFIX}Game PUBLIC ${GAME_PREFIX}Runtime)
# (main.cpp mounts the hard disk.)
target_compile_definitions(${GAME_PREFIX}Game PRIVATE "GAME_UTILITY_DRIVE=${GAME_UTILITY_DRIVE}")

# --- The game's code module: <executable>_ppc.dll ---
# The recompiled code isn't in the executable but in a module the executable loads (ANALYSIS.md, Phase 5, The game's
# code module), which a release ships beside it. It's built with clang and lld alone (no Visual Studio or Windows SDK
# headers or libraries: runtime/module/include's shims), with the commands of runtime/module/compile.rsp and link.rsp
# rather than CMake's compile rules, which would add the configuration's flags, and its objects link in name order, so
# the same inputs give the same file. The executable and the module import from each other through two .def files,
# which tools/moduledefs.py writes from the executable's objects: <executable>.def (what the executable exports: the
# runtime's functions the generated code calls, the imports' implementations, the replacements of game functions and
# the config's mid-asm hooks) and <module>.def (the generated functions the runtime calls).
# Release builds it without debug info, as a release ships it; the other configurations add a PDB (public symbols: the
# generated code has no debug info).
# The module's clang and lld-link are LLVM's own build when tools\getllvm.ps1 has put one in third_party\llvm, else
# Visual Studio's, the same version today, which builds the same module. llvm-nm, which only reads the executable's
# objects, is the compiler's.
get_filename_component(LLVM_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(LLVM_ROOT "${CMAKE_SOURCE_DIR}/third_party/llvm" CACHE PATH "LLVM that builds the game's code module (bin, lib/clang)")
if (EXISTS "${LLVM_ROOT}/bin/clang.exe" AND EXISTS "${LLVM_ROOT}/bin/lld-link.exe")
    set(MODULE_LLVM_BIN "${LLVM_ROOT}/bin")
else()
    message(STATUS "LLVM not found in ${LLVM_ROOT}: the game's code module is built with Visual Studio's clang and lld-link (tools\\getllvm.ps1 gets LLVM's own build)")
    set(MODULE_LLVM_BIN "${LLVM_BIN}")
endif()
set(MODULE_CLANG "${MODULE_LLVM_BIN}/clang.exe")
set(MODULE_LLD "${MODULE_LLVM_BIN}/lld-link.exe")
set(MODULE_NM "${LLVM_BIN}/llvm-nm.exe")
foreach (tool MODULE_CLANG MODULE_LLD MODULE_NM)
    if (NOT EXISTS "${${tool}}")
        message(FATAL_ERROR "${${tool}} not found: the game's code module is built with clang, lld-link and llvm-nm")
    endif()
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(MODULE_NAME "${GAME_EXECUTABLE}_ppc")
set(MODULE_DIR "${CMAKE_CURRENT_BINARY_DIR}/module")
set(MODULE_DLL "${CMAKE_CURRENT_BINARY_DIR}/${MODULE_NAME}.dll")
set(EXECUTABLE_DEF "${MODULE_DIR}/${GAME_EXECUTABLE}.def")
set(EXECUTABLE_IMPORTS "${MODULE_DIR}/${GAME_EXECUTABLE}.lib")
set(MODULE_DEF "${MODULE_DIR}/${MODULE_NAME}.def")
set(MODULE_IMPORTS "${MODULE_DIR}/${MODULE_NAME}.lib")
file(MAKE_DIRECTORY "${MODULE_DIR}")

# The .def files and the import libraries made from them.
file(GENERATE OUTPUT "${MODULE_DIR}/executable_objects.txt"
    CONTENT "$<JOIN:$<TARGET_OBJECTS:${GAME_PREFIX}Runtime>;$<TARGET_OBJECTS:${GAME_PREFIX}Game>,\n>\n")
add_custom_command(OUTPUT "${EXECUTABLE_DEF}" "${MODULE_DEF}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/moduledefs.py" --nm "${MODULE_NM}"
        --objects "${MODULE_DIR}/executable_objects.txt" --imports "${CMAKE_SOURCE_DIR}/runtime/imports.inc"
        --base "${CMAKE_SOURCE_DIR}/runtime/module/runtime_exports.def" --executable "${GAME_EXECUTABLE}.exe"
        --module "${MODULE_NAME}.dll" --out-executable "${EXECUTABLE_DEF}" --out-module "${MODULE_DEF}"
        --config "${CMAKE_SOURCE_DIR}/config/${GAME_PREFIX}.toml"
    DEPENDS $<TARGET_OBJECTS:${GAME_PREFIX}Runtime> $<TARGET_OBJECTS:${GAME_PREFIX}Game> "${MODULE_DIR}/executable_objects.txt"
        tools/moduledefs.py runtime/imports.inc runtime/module/runtime_exports.def "config/${GAME_PREFIX}.toml"
    COMMENT "Listing what the executable and the game's code module import from each other" VERBATIM)
add_custom_command(OUTPUT "${EXECUTABLE_IMPORTS}"
    COMMAND "${MODULE_LLD}" /lib /nologo "/def:${EXECUTABLE_DEF}" /machine:x64 "/out:${EXECUTABLE_IMPORTS}"
    DEPENDS "${EXECUTABLE_DEF}" VERBATIM)
add_custom_command(OUTPUT "${MODULE_IMPORTS}"
    COMMAND "${MODULE_LLD}" /lib /nologo "/def:${MODULE_DEF}" /machine:x64 "/out:${MODULE_IMPORTS}"
    DEPENDS "${MODULE_DEF}" VERBATIM)
add_custom_target(${GAME_PREFIX}ModuleImports DEPENDS "${EXECUTABLE_IMPORTS}" "${MODULE_IMPORTS}")

# The module's objects: the generated code and runtime/module/module.cpp, each compiled with the module's flags.
file(GLOB MODULE_SHIMS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/runtime/module/include/*")
file(GLOB PPC_HEADERS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/ppc/*.h")
file(GLOB SIMDE_HEADERS CONFIGURE_DEPENDS "${SIMDE_INCLUDE_DIR}/*.h" "${SIMDE_INCLUDE_DIR}/x86/*.h")
set(MODULE_HEADERS ${MODULE_SHIMS} ${PPC_HEADERS} ${SIMDE_HEADERS} "${CMAKE_SOURCE_DIR}/runtime/ppc_overrides.h"
    "${CMAKE_SOURCE_DIR}/runtime/module/module.h" "${CMAKE_SOURCE_DIR}/runtime/module/compile.rsp")
set(MODULE_SOURCES ${PPC_SOURCES} "${CMAKE_SOURCE_DIR}/runtime/module/module.cpp")
set(MODULE_OBJECTS "")
foreach (source ${MODULE_SOURCES})
    get_filename_component(name "${source}" NAME)
    set(object "${MODULE_DIR}/${name}.obj")
    add_custom_command(OUTPUT "${object}"
        COMMAND "${MODULE_CLANG}" --driver-mode=cl "@${CMAKE_SOURCE_DIR}/runtime/module/compile.rsp"
            "/FI${CMAKE_SOURCE_DIR}/runtime/ppc_overrides.h" "-I${CMAKE_SOURCE_DIR}/runtime/module/include"
            "-I${CMAKE_SOURCE_DIR}/ppc" "-I${SIMDE_INCLUDE_DIR}" -c "${source}" "/Fo${object}"
        DEPENDS "${source}" ${MODULE_HEADERS}
        COMMENT "Compiling the game's code: ${name}" VERBATIM)
    list(APPEND MODULE_OBJECTS "${object}")
endforeach()
# The objects in name order (ordinal), so every build links them the same way.
list(SORT MODULE_OBJECTS)
list(JOIN MODULE_OBJECTS "\n" MODULE_OBJECT_LINES)
file(WRITE "${MODULE_DIR}/objects.rsp.new" "${MODULE_OBJECT_LINES}\n")
file(COPY_FILE "${MODULE_DIR}/objects.rsp.new" "${MODULE_DIR}/objects.rsp" ONLY_IF_DIFFERENT)
if (CMAKE_BUILD_TYPE STREQUAL "Release")
    set(MODULE_DEBUG /DEBUG:NONE)
else()
    set(MODULE_DEBUG /DEBUG "/PDB:${CMAKE_CURRENT_BINARY_DIR}/${MODULE_NAME}.pdb" "/PDBALTPATH:${MODULE_NAME}.pdb")
endif()
add_custom_command(OUTPUT "${MODULE_DLL}"
    COMMAND "${MODULE_LLD}" "@${CMAKE_SOURCE_DIR}/runtime/module/link.rsp" ${MODULE_DEBUG} "@${MODULE_DIR}/objects.rsp"
        "/wholearchive:${EXECUTABLE_IMPORTS}" "/def:${MODULE_DEF}" "/out:${MODULE_DLL}"
    DEPENDS ${MODULE_OBJECTS} "${MODULE_DIR}/objects.rsp" "${EXECUTABLE_IMPORTS}" "${MODULE_DEF}"
        runtime/module/link.rsp
    COMMENT "Linking the game's code module ${MODULE_NAME}.dll" VERBATIM)
add_custom_target(${GAME_PREFIX}Ppc ALL DEPENDS "${MODULE_DLL}")

# The game's executable: the runtime and its own code, exporting what the module imports (<executable>.def) and
# delay-loading the module (its loader loads it first and checks it, module/loader.h).
add_executable(${GAME_EXECUTABLE} $<TARGET_OBJECTS:${GAME_PREFIX}Game>)
set_target_properties(${GAME_EXECUTABLE} PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(${GAME_EXECUTABLE} PRIVATE ${GAME_PREFIX}Runtime "${MODULE_IMPORTS}" delayimp)
add_dependencies(${GAME_EXECUTABLE} ${GAME_PREFIX}ModuleImports)
set_property(TARGET ${GAME_EXECUTABLE} APPEND PROPERTY LINK_DEPENDS "${EXECUTABLE_DEF}" "${MODULE_IMPORTS}")
target_link_options(${GAME_EXECUTABLE} PRIVATE "/DEF:${EXECUTABLE_DEF}" "/DELAYLOAD:${MODULE_NAME}.dll")
# Release builds are for playing: no console window (the log goes to <data>/doa4.log unless stderr is redirected).
target_link_options(${GAME_EXECUTABLE} PRIVATE $<$<CONFIG:Release>:/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup>)
# Every guest call is a host call, so deep guest call chains need a larger host stack.
target_link_options(${GAME_EXECUTABLE} PRIVATE /STACK:0x1000000)

# --- The launcher: "<GAME_LAUNCHER>.exe" ---
# What a player starts in a release (runtime/launcher/launcher.h; ANALYSIS.md, Phase 5, Packaging, The launcher): it
# checks the release's files and the player's disc image, remembers the disc image, and starts the game, on this PC or
# in a netplay session. A program of its own (the executable keeps its name, which the module imports from): the
# runtime's disc reader and version patch applier (a release plays the game's other versions' discs with one), its SPA
# reader, the achievements file's reader and its image decoder (the Achievements window: launcher/achievements.cpp), the
# swimsuits' disc check (GAME_SWIMSUITS: swimsuit/swimsuits.cpp, which tnmodel's converter is linked with) and
# nothing else of the runtime, the C runtime linked in, only Windows' own DLLs imported, and a manifest for the common
# controls' visual styles and per-monitor DPI awareness.
enable_language(RC)
set(LAUNCHER_MANIFEST "${CMAKE_SOURCE_DIR}/runtime/launcher/launcher.manifest")
# The icon's resource, where the game has one (GAME_LAUNCHER_ICON).
set(LAUNCHER_ICON_RESOURCE "")
if (GAME_LAUNCHER_ICON)
    set(LAUNCHER_ICON_RESOURCE "1 ICON \"${GAME_LAUNCHER_ICON}\"")
endif()
configure_file(runtime/launcher/launcher.rc.in "${CMAKE_CURRENT_BINARY_DIR}/launcher/launcher.rc" @ONLY)
add_executable(${GAME_PREFIX}Launcher WIN32
    runtime/launcher/achievements.cpp
    runtime/launcher/dialog.cpp
    runtime/launcher/files.cpp
    runtime/launcher/main.cpp
    runtime/launcher/options.cpp
    runtime/launcher/pad.cpp
    runtime/launcher/play.cpp
    runtime/launcher/theme.cpp
    runtime/launcher/window.cpp
    runtime/disc_image.cpp
    runtime/keyboard.cpp
    runtime/settings_file.cpp
    runtime/swimsuit/swimsuits.cpp
    runtime/util/image.cpp
    runtime/version_patch.cpp
    runtime/vfs/iso_device.cpp
    runtime/xam/achievement_file.cpp
    runtime/xam/spa.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/launcher/launcher.rc")
set_target_properties(${GAME_PREFIX}Launcher PROPERTIES OUTPUT_NAME "${GAME_LAUNCHER}")
set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/launcher/launcher.rc" APPEND PROPERTY OBJECT_DEPENDS "${LAUNCHER_MANIFEST}"
    ${GAME_LAUNCHER_ICON})
target_include_directories(${GAME_PREFIX}Launcher PRIVATE runtime)
target_compile_definitions(${GAME_PREFIX}Launcher PRIVATE $<$<COMPILE_LANGUAGE:CXX>:NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
    _CRT_SECURE_NO_WARNINGS "GAME_PREFIX=\"${GAME_PREFIX}\"" "GAME_TITLE=\"${GAME_TITLE}\"" "GAME_VERSION=\"${GAME_VERSION}\""
    "GAME_DISC=\"${GAME_DISC}\"" "GAME_ANY_DISC=\"${GAME_ANY_DISC}\"" "GAME_EXECUTABLE=\"${GAME_EXECUTABLE}\""
    "GAME_ONLINE_ACHIEVEMENTS=\"${GAME_ONLINE_ACHIEVEMENTS}\"" GAME_NETPLAY=${GAME_NETPLAY} GAME_SKIP_INTRO=${GAME_SKIP_INTRO}
    "GAME_KEYBOARD_INPUTS=\"${GAME_KEYBOARD_INPUTS}\"" GAME_SWIMSUITS=${GAME_SWIMSUITS}
    GAME_LAUNCHER_ART=${GAME_LAUNCHER_ART}>)
target_link_libraries(${GAME_PREFIX}Launcher PRIVATE advapi32 comctl32 dwmapi gdiplus ole32 shell32 shlwapi uuid uxtheme windowscodecs
    bcrypt ws2_32 lzmadec tnmodel)
# The manifest is the resource's (launcher.rc.in), not one the linker makes.
target_link_options(${GAME_PREFIX}Launcher PRIVATE /MANIFEST:NO)

# Runtime unit tests; doesn't link the generated game code, so it builds in seconds.
add_executable(runtime_tests runtime/tests/runtime_tests.cpp)
target_link_libraries(runtime_tests PRIVATE ${GAME_PREFIX}Runtime)

# The FFmpeg DLLs go next to the executables.
if (FFMPEG_DLLS)
    foreach (target ${GAME_EXECUTABLE} runtime_tests)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DLLS} "$<TARGET_FILE_DIR:${target}>")
    endforeach()
endif()
