<h1 align="center">Dead or Alive 4 for PC</h1>

<p align="center">
  An unofficial PC port of the Xbox 360 game, made by static recompilation.
</p>

<p align="center">
  <a href="https://github.com/tarball/doa4-recomp/releases/latest"><img src="https://img.shields.io/github/v/release/tarball/doa4-recomp?label=latest%20release" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/tarball/doa4-recomp" alt="License: GPL-3.0"></a>
</p>

---

This port runs Dead or Alive 4 natively on Windows. Instead of emulating the Xbox 360, the game's PowerPC code has been
translated ahead of time into a Windows program with [XenonRecomp](https://github.com/hedge-dev/XenonRecomp). Its
graphics run on Direct3D 12, with options the original didn't have: higher resolutions, more anti-aliasing, and sharper
texture filtering. Includes rollback netplay for Versus matches over LAN or the internet.

> [!IMPORTANT]
> This repository doesn't include any of the game's files. You need your own **Dead or Alive 4 (USA, Europe)** disc
> image to play. The original and Rev 1 discs are both supported.

**[Download the latest release](https://github.com/tarball/doa4-recomp/releases/latest)**

## Contents

- [Requirements](#requirements)
- [How to install](#how-to-install)
- [Playing](#playing)
- [Netplay](#netplay)
- [Updating](#updating)
- [FAQ](#faq)
- [Building from source](#building-from-source)
- [Credits](#credits)
- [License](#license)

## Requirements

- **Operating System:** Windows 10 (version 1803 or later, 64-bit) or Windows 11
- **CPU** with support for the AVX instruction set:
  - Intel: Sandy Bridge (2nd generation Core, 2011) or newer. Many Pentium and Celeron models don't have AVX.
  - AMD: Bulldozer (FX series, 2011) or newer, and every Ryzen
- **GPU** with support for Direct3D 12 (resource binding tier 2):
  - NVIDIA: Kepler (GeForce GTX 600 series, 2012) or newer
  - AMD: GCN (Radeon HD 7700 series, 2012) or newer
  - Intel: Skylake (HD Graphics 510 and up, 6th generation Core, 2015) or newer
- **Disk space:** about 400 MB
- **The game:** your Dead or Alive 4 (USA, Europe) disc image (`.iso`, a full dump or an XISO), the original or
  Rev 1. With the original disc, the game's Chinese and Korean text lacks many characters.
- **Optional:** your Dead or Alive Xtreme 2 (USA) disc image, for [DOAX2 Costumes](#doax2-costumes-swimsuits).

> [!NOTE]
> These are the oldest CPUs and GPUs with the features the port needs. It's been tested on much newer
> hardware, so the oldest of them may not run the game at full speed.

## How to install

1. Download the zip from the [latest release](https://github.com/tarball/doa4-recomp/releases/latest).
2. Extract it to a folder of its own that you can write to, such as one in Documents. Not Program Files: the game
   keeps its saves and settings in its own folder.
3. Run `DOA4 Launcher.exe`.
4. Select your disc image, choose **Play** or **Netplay**, then press **Launch**.

> [!TIP]
> If Windows says it protected your PC, choose **More info**, then **Run anyway**. The release isn't signed, so
> Windows doesn't recognize it.

> [!NOTE]
> Shaders are compiled the first time they're needed, so some objects or effects may briefly pop in during your first playthrough.

## Playing

### Controls

An Xbox controller or any XInput controller works. PlayStation controllers need a tool such as DS4Windows or Steam
Input.

<details>
<summary>Keyboard controls</summary>

The keyboard maps to Player 1's controller. You can customize any button, trigger, or stick in the launcher under
**Options > Keyboard**.

| Controller | Keyboard |
|-|-|
| D-pad | <kbd>↑</kbd> <kbd>↓</kbd> <kbd>←</kbd> <kbd>→</kbd> or <kbd>W</kbd> <kbd>A</kbd> <kbd>S</kbd> <kbd>D</kbd> |
| A | <kbd>Z</kbd>, <kbd>J</kbd> or <kbd>Space</kbd> |
| B | <kbd>X</kbd> or <kbd>K</kbd> |
| X | <kbd>C</kbd> or <kbd>U</kbd> |
| Y | <kbd>V</kbd> or <kbd>I</kbd> |
| Left and right bumpers | <kbd>Q</kbd> and <kbd>E</kbd> |
| Left and right triggers | <kbd>1</kbd> and <kbd>3</kbd> |
| Start | <kbd>Enter</kbd> |
| Back | <kbd>Backspace</kbd> |

</details>

On the title screen, **Back** (<kbd>Backspace</kbd> by default) quits to the desktop, as the bottom right of the screen
shows.

### Graphics options

**SETTINGS > VIDEO** has the PC's options above the game's own Gamma, Brightness and Contrast:

| Option | Choices |
|-|-|
| Fullscreen | Off or on (a borderless window). <kbd>Alt</kbd>+<kbd>Enter</kbd> switches too. |
| Resolution | 1x to 4x of the original 1280×720, up to 5120×2880 |
| Anti-Aliasing | 2x (the original), 4x or 8x MSAA |
| Alpha to Coverage | Off or on: smooths the edges of leaves and other cut-out shapes |
| Texture Filtering | Off (the original) or 2x to 16x anisotropic |
| Sharp Text | On or off (original): keeps text crisp at resolutions above 1x |
| Upscaled 2D Art | On or off (original): upscales icons, portraits, and menu art with sharper edges above 1x |

These settings are also available in the launcher under **Options > Graphics** and **Enhancements**. Under
**Enhancements**, setting **Intro Videos** to **Skip** boots straight to the title screen (skipping the warning screen
and Team NINJA intro).

### DOAX2 Costumes (Swimsuits)

With your own **Dead or Alive Xtreme 2 (USA)** disc image, the nine returning female fighters (Tina, Kasumi, Helena,
Kokoro, Lei Fang, Ayane, La Mariposa, Christie, and Hitomi) can wear swimsuits from DOAX2. To enable them, open
**Options > Enhancements** in the launcher, turn on **DOAX2 Costumes**, and select your DOAX2 disc image.

In Character Select:

- On a supported character's costume list, press **Left** or **Right** to open her DOAX2 swimsuits (shown on the bottom
  bar as **⇐ ⇒ DOAX2 Costumes**).
- Browse with **Left/Right**, switch designer tabs with **LB/RB**, confirm with **A**, or return to the standard
  costume list with **B**.
- Each character's menu reopens on her last-used swimsuit.
- Both players can pick the same character in different swimsuits, but neither can pick the exact swimsuit the other
  player is wearing—and if one player selects her base swimsuit slot as a normal costume, the other player can only
  browse her DOAX2 swimsuits.

Swimsuits are converted on the fly from your disc image, and menu thumbnails are generated and cached the first time you
open a character's menu (taking a few seconds). No DOAX2 assets are included in this release. Currently only the **USA**
disc is supported.

> [!NOTE]
> Netplay sessions always use the original costumes, whether DOAX2 Costumes is on or off.

### Achievements

Achievements unlock as you play with an on-screen notification. Click **Achievements** in the launcher to view all
achievements and unlock timestamps, or check **Show hidden achievements** to reveal secret ones early. DOA Online
achievements require Xbox Live (unavailable), and netplay sessions don't unlock achievements.

### Xbox Live

Xbox Live isn't available, so DOA Online can't connect. Use Netplay for Versus matches with another PC instead.

## Netplay

Netplay lets you play Versus with another PC over LAN or the internet. In the launcher, both players select **Netplay**:

- **The host** selects **Host** and a UDP port (7000 by default). For internet play, forward that port to the host's PC
  on the router.
- **The other player** selects **Join** and enters the host's address and port.
- **Both players** must choose the same **Netcode** mode: **Rollback** (default, best over the internet) or
  **Lockstep** (waits for both players' inputs every frame).

Once both games start, they go straight into Versus using the host's rules, with every character, costume, and stage
unlocked (your save is left untouched). Each player keeps their own button layout. To end a session, close the game;
the other player will be notified and their game will close automatically.

> [!NOTE]
> Both players must use the same release version. Original (1.0) and Rev 1 discs are compatible with each other.

## Updating

Extract a new release into the same folder, replacing the files there. Your saves and settings are kept.

> [!TIP]
> Saves, settings and the log (`doa4.log`) are in the `data` folder next to `DOA4 Launcher.exe`. Copy that folder
> to back up your saves, or to move them to a new install.

## FAQ

### The launcher says my disc image isn't supported

The port plays the original and Rev 1 discs of Dead or Alive 4 (USA, Europe). Check that the image is one of them,
that it's a `.iso` (a full dump or an XISO; not a zip or a folder of the disc's files), and that it
hasn't been modified. If it says the 1.0 disc's version patch is missing or damaged, extract the release again:
`doa4_1.0.vpatch` is part of it.

### How do I uninstall it?

Delete its folder. Everything the game writes is in its `data` folder.

### Something went wrong. How do I report it?

Open an [issue](https://github.com/tarball/doa4-recomp/issues) with the release's name, your Windows version and
graphics card, what you were doing, and `data\doa4.log`.

## Building from source

See [BUILD.md](BUILD.md).

## Credits

- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) by hedge-dev, which recompiles the game's code (this port
  uses [a fork](https://github.com/tarball/XenonRecomp) of it).
- [Xenia](https://github.com/xenia-project/xenia), the Xbox 360 emulator, whose research and code parts of this port
  follow.
- [FFmpeg](https://ffmpeg.org), which decodes the game's music, voices and effects.
- [SIMDe](https://github.com/simd-everywhere/simde), [xxHash](https://github.com/Cyan4973/xxHash) and the
  [LZMA SDK](https://www.7-zip.org/sdk.html).

## License

This project is licensed under the GNU General Public License, version 3: see [LICENSE](LICENSE). Releases include the
licenses of the libraries they ship.

This project isn't affiliated with or endorsed by Koei Tecmo, Team NINJA or Microsoft.
