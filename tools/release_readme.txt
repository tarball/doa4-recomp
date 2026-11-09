Dead or Alive 4 for PC ({{VERSION}})

An unofficial PC port of the Xbox 360 game, made by static recompilation. It doesn't include any of the game's
files: you need your own Dead or Alive 4 disc image to play, Dead or Alive 4 (Rev 1) (USA, Europe), or the original
1.0 disc, which this release updates to Rev 1 as it plays.


HOW TO INSTALL

1. Keep this folder somewhere you can write to, such as in Documents. Not Program Files: the game keeps its saves
   and settings in its own folder.
2. Run "DOA4 Launcher.exe". If Windows says it protected your PC, choose More info, then Run anyway. The release
   isn't signed, so Windows doesn't recognize it.
3. Select your disc image, choose Play or Netplay, then press Launch.

The game compiles its shaders the first time it needs them, so some scenes can appear a moment late until then.


REQUIREMENTS

- Operating System: Windows 10 (version 1803 or later, 64-bit) or Windows 11
- CPU with support for the AVX instruction set:
  - Intel: Sandy Bridge (2nd generation Core, 2011) or newer. Many Pentium and Celeron models don't have AVX.
  - AMD: Bulldozer (FX series, 2011) or newer, and every Ryzen
- GPU with support for Direct3D 12 (resource binding tier 2):
  - NVIDIA: Kepler (GeForce GTX 600 series, 2012) or newer
  - AMD: GCN (Radeon HD 7700 series, 2012) or newer
  - Intel: Skylake (HD Graphics 510 and up, 6th generation Core, 2015) or newer
- Disk space: about 400 MB
- The game: your Dead or Alive 4 disc image (.iso, a full dump or an XISO): Dead or Alive 4 (Rev 1) (USA, Europe),
  or the original 1.0 disc. With the 1.0 disc, the game's Chinese and Korean text lacks many characters.


CONTROLS

An Xbox controller or any XInput controller works. PlayStation controllers need a tool such as DS4Windows or Steam
Input.

  Controller                Keyboard
  D-pad                     Arrow keys or W A S D
  A                         Z, J or Space
  B                         X or K
  X                         C or U
  Y                         V or I
  Left and right bumpers    Q and E
  Left and right triggers   1 and 3
  Start                     Enter
  Back                      Backspace


GRAPHICS OPTIONS

SETTINGS > VIDEO has the PC's options above the game's own Gamma, Brightness and Contrast:

  Fullscreen          Off or on (a borderless window). Alt+Enter switches too.
  Resolution          1x to 4x of the original 1280x720, up to 5120x2880
  Anti-Aliasing       2x (the original), 4x or 8x MSAA
  Alpha to Coverage   Off or on: smooths the edges of leaves and other cut-out shapes
  Texture Filtering   Off (the original) or 2x to 16x anisotropic

Xbox Live isn't available, so DOA Online can't connect. Netplay plays Versus with another PC instead.


NETPLAY

Netplay plays Versus with another PC, over the internet or a local network. In the launcher, both players choose
Netplay:

- The host chooses Host and a UDP port (7000 unless changed). To play over the internet, forward that port to the
  host's PC on its router.
- The other player chooses Join and types the host's address and port.
- Both choose the same for Fights: Rollback, the default, which plays better over the internet, or Lockstep, which
  waits for both players' moves every frame.

Once both games have started, they go straight into Versus, with the host's rules and every character, costume and
stage unlocked (your save is left as it is). Each player keeps their own button layout. To stop, close the game: the
other player's game says so and closes too.

Both players need the same release. A 1.0 disc and a Rev 1 disc play each other.


UPDATING

Extract a new release into this folder, replacing the files here. Your saves and settings are kept.

Saves, settings and the log (doa4.log) are in the data folder here. Copy that folder to back up your saves, or to
move them to a new install. To uninstall, delete this folder.


FAQ

The launcher says my disc image isn't supported:
  The port plays the Rev 1 (USA, Europe) disc and the original 1.0 disc. Check that the image is of Dead or Alive 4
  (USA, Europe), that it's a .iso (a full dump or an XISO; not a zip or a folder of the disc's files), and that it
  hasn't been modified. If it says the 1.0 disc's version patch is missing or damaged, extract the release again:
  doa4_1.0.vpatch is part of it.

Something went wrong. How do I report it?
  Open an issue at https://github.com/tarball/doa4-recomp/issues with the release's name ({{VERSION}}), your
  Windows version and graphics card, what you were doing, and data\doa4.log.


MORE

Source: {{SOURCE}}
Recompiled with XenonRecomp (https://github.com/hedge-dev/XenonRecomp), through a fork of it:
https://github.com/tarball/XenonRecomp

License: GPL-3.0 (licenses\doa4-recomp (GPL-3.0).txt). The licenses folder also has those of the libraries
included.

This project isn't affiliated with or endorsed by Koei Tecmo, Team NINJA or Microsoft.
