# Building from source

Most players don't need to build the game: the [releases](https://github.com/tarball/doa4-recomp/releases/latest)
have everything but the disc image. Building it yourself recompiles the game's code from your own copy of the game,
with the same tools a release is made with.

## 1. What you need

**The game's files:**

- Your **Dead or Alive 4 (Rev 1) (USA, Europe)** disc image (`.iso`).

> [!IMPORTANT]
> A build from source plays the Rev 1 disc only. Prebuilt releases also play the original 1.0 disc, using a version
> patch generated from both discs during release packaging.

**The tools** (about 10 GB, plus a few GB for the build):

- [Visual Studio 2026](https://visualstudio.microsoft.com/downloads/) (Build Tools or any edition), with:
  - the **Desktop development with C++** workload
  - its optional components **C++ Clang tools for Windows** and **C++ CMake tools for Windows**
- [Python 3](https://www.python.org/downloads/)
- [Git](https://git-scm.com/downloads)

> [!TIP]
> When installing Python, select **Add python.exe to PATH**. The setup runs `python`, and without it Windows may open
> the Microsoft Store instead.

## 2. Clone the repositories

Clone this repository and the XenonRecomp fork side by side, in the same folder:

```
git clone https://github.com/tarball/doa4-recomp.git doa4-recomp
git clone --recursive --branch doa4 https://github.com/tarball/XenonRecomp.git XenonRecomp
```

> [!NOTE]
> If XenonRecomp is somewhere else, set the environment variable `XENONRECOMP_ROOT` to its folder.

## 3. Run the setup

From the `doa4-recomp` folder:

```
cd doa4-recomp
powershell -ExecutionPolicy Bypass -File setup.ps1
```

The setup:

1. asks for your disc image (unless it's in the `doa4-recomp` folder),
2. extracts the game's executable from it and checks that it's Rev 1's,
3. builds XenonRecomp the first time, and recompiles the game's code,
4. offers to download FFmpeg (about 90 MB), which decodes the game's music, voices and effects,
5. builds the game and puts it in the `game` folder.

The first run takes a while, as it also builds XenonRecomp.

| Option | What it does |
|-|-|
| `-Iso <path>` | The disc image, instead of asking |
| `-Destination <folder>` | Where to put the game, instead of `game` |

## 4. Play

Start `game\Dead or Alive 4.lnk`. Saves, settings and the log (`doa4.log`) are in `game\data`.

> [!NOTE]
> The setup remembers where your disc image is. If you move it, run the setup again with `-Iso <path>`.

### DOAX2 Costumes (Swimsuits)

A build from source supports DOAX2 swimsuits too (see the README): the returning female fighters can wear swimsuits from
your own **Dead or Alive Xtreme 2 (USA)** disc image, chosen in Character Select. The setup script doesn't copy the
launcher into `game\`, but it is built in `build\Release`. To configure **DOAX2 Costumes** (under **Options >
Enhancements**) or keyboard bindings (**Options > Keyboard**) for your source build, run the launcher pointed at
`game\data`:

```
build\Release\"DOA4 Launcher.exe" --data game\data
```

Both the launcher and source builds read from the same `game\data\settings.ini`.

To enable DOAX2 Costumes without the launcher, add these lines to `game\data\settings.ini` with the path to your disc
image:

```
[swimsuits]
swimsuits = 1
doax2_disc_image = D:\Games\Dead or Alive Xtreme 2 (USA).iso
```

No DOAX2 assets are included in the build, and netplay sessions always use the original costumes.

## Updating

Run `git pull` in both folders, then run the setup again. Your saves and settings are kept.

To build an earlier release, check out its tag in `doa4-recomp` and the matching `XenonRecomp` commit listed in that
release's notes (then run `git submodule update --recursive`).

## Troubleshooting

| The setup says | What to do |
|-|-|
| Needs Visual Studio 2026 ... | Install Visual Studio with the components in [What you need](#1-what-you-need). |
| Needs Python 3 | Install Python and add it to PATH. |
| Needs the XenonRecomp checkout ... | Clone XenonRecomp next to `doa4-recomp`, with `--recursive`, or set `XENONRECOMP_ROOT`. |
| Can't read default.xex from ... | The file isn't an Xbox 360 disc image: use a `.iso`, a full dump or an XISO. |
| This disc's default.xex ... isn't the one this project supports | The disc image isn't Rev 1 (USA, Europe), or has been modified. The original 1.0 disc is only supported in prebuilt releases. |
| Can't build XenonRecomp. | Check that XenonRecomp was cloned with `--recursive` (or run `git submodule update --init --recursive` in it). |
