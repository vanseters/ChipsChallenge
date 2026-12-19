# Chip's Challenge: native port

**Chip's Challenge** for Windows 3.1 (Microsoft Entertainment Pack 4, 1992) for modern **macOS (Apple Silicon)**
and **Windows 10/11**, built by reverse-engineering the original 16-bit Windows release.

![Level 4 of Chip's Challenge, running in the port](docs/screenshot.jpg)

*Level 4, running in the port. Game artwork © Epyx and Microsoft.*

**You need your own copy of the game.** Apart from the screenshot above, nothing from the game is included in this
repository or in the downloads. On first launch the app asks for your game files (the .zip, or the folder with
`CHIPS.EXE`, `CHIPS.DAT` and `WEP4UTIL.DLL`) and copies them.

**Tested on:** macOS on Apple Silicon (confirmed working, 2026-12-19: game, music and sound effects).

## Play it

### What you need

* A Mac with Apple Silicon (M1 or newer) running macOS 11 Big Sur or later, **or** a 64-bit Windows 10/11 PC.
* Your *Chip's Challenge* files for Windows 3.1, from Microsoft Entertainment Pack 4 or The Best of Microsoft
  Entertainment Pack: `CHIPS.EXE`, `CHIPS.DAT`, `WEP4UTIL.DLL`, and ideally `CHIPS.HLP` and the `.WAV`/`.MID` files.

### Download and install

Get the latest release from the [Releases page](https://github.com/vanseters/ChipsChallenge/releases/latest).

**Mac**
1. Download **ChipsChallenge-Mac.dmg** and open it.
2. Drag **Chip's Challenge** onto the **Applications** folder, then open it from Applications.
3. The first time, macOS says it can't verify the app. Click **Done**, open **System Settings → Privacy & Security**,
   scroll down and click **Open Anyway**. You only need to do this once.

**Windows**
1. Download **ChipsChallenge-Windows.exe** (if your browser warns about it, choose **Keep**). There is nothing to
   install.
2. Double-click it. If a blue "Windows protected your PC" box appears, click **More info → Run anyway**. You only
   need to do this once.

### First launch: import your game files

Click **Choose game files…** and select the .zip, or `CHIPS.EXE` in the game's folder (you can also drag either onto
the window). The files are copied in a moment, then the game starts.

The game also uses two files from Windows 3.1 itself: `CHIMES.WAV` (the chip socket) and `CANYON.MID` (one of the
three songs). If they're in the folder or .zip you import, they're placed in the game's own `C:\WINDOWS`. Without
them those sounds are silent and the game plays its other songs, as on a PC that lacked them.

**A private, ready-to-play copy:** game files placed in `Chip's Challenge.app/Contents/Resources/Game` (Mac; re-sign
the app afterwards with `codesign --force --deep -s - "Chip's Challenge.app"`) or in a `Game` folder next to the
program (Windows) are imported on first launch without asking. Don't share such a copy: it contains the game.

The app has no artwork of its own. Once the files are imported, it uses the game's icon of Chip from your
`CHIPS.EXE` for its window, the Dock and the taskbar. On the Mac it also gives **Chip's Challenge.app** that icon in
Finder.

## Playing

* Move Chip with the **arrow keys**. Holding a key keeps him walking, at the original Windows 3.1 pace.
* **Music and sound effects start switched off**, as in the original: turn them on in the **Options** menu.
* The **Game**, **Options**, **Level** and **Help** menus are the originals: passwords and **Go To**, **Best Times**,
  **Pause**, colour on/off, and the original help file in a built-in viewer.

### Where your data lives

The imported game files, your progress, passwords and best times (`C/WINDOWS/ENTPACK.INI`) and a log file
(`chips.log`) are kept in:

* Mac: `~/Library/Application Support/Microsoft Entertainment Pack/Chips Challenge/` (in Finder: **Go → Go to
  Folder…** and paste the path)
* Windows: `%APPDATA%\Microsoft Entertainment Pack\Chips Challenge\` (paste into the File Explorer address bar)

## Troubleshooting

* **Mac: "Chip's Challenge is damaged and can't be opened."** macOS says this about some downloaded apps that aren't
  signed with a paid certificate. Open **Terminal** and run `xattr -cr "/Applications/Chip's Challenge.app"`, then
  open the app again.
* **No music or sound:** switch on **Options → Background Music** and **Options → Sound Effects**.
* **"Could not import the game files."** Choose the .zip of *Chip's Challenge* for Windows 3.1, or `CHIPS.EXE` in
  its folder. The DOS version's files (`.PAC`/`.PAK`) can't be used.
* **Start over / re-import the game:** quit the game and delete the folder above (back up `ENTPACK.INI` first if you
  want to keep your progress), then launch the game again.
* **Other problems:** [report it here](https://github.com/vanseters/ChipsChallenge/issues/new/choose). The form asks
  for `chips.log` from the folder above. Please don't attach game files.

## How it works

Chip's Challenge is a 16-bit Windows 3.1 program (`CHIPS.EXE`) with a helper DLL shared by the Entertainment Pack
games (`WEP4UTIL.DLL`: About box, help, gray dialogs). It draws its tiles from RLE-compressed bitmaps, paces the game
with a 110 ms Windows timer and plays MIDI music through the MCI sequencer.

Instead of a rewrite of the game's logic, this port runs the **game's own code from your copy** inside a small,
purpose-built 16-bit Windows: an x86 interpreter plus native reimplementations of the parts of Windows 3.1 the game
uses (KERNEL, USER, GDI, MMSYSTEM and WinHelp), drawn with SDL2. That keeps every level and rule exactly as shipped,
including the well-known quirks of the Microsoft ruleset.

What makes it play like the original:

* **Timing:** Windows 3.1 drove timers from the PC's 18.2 Hz clock tick (54.925 ms), so the game's 110 ms timer fired
  every two ticks: an in-game second lasted 1.0985 s. The port follows the same tick model. Later Windows versions ran
  the game at a different speed.
* **Keyboard:** Chip moves on keyboard auto-repeat. The port repeats keys the way a PC under Windows 3.1 did (the
  Control Panel delay and rate), not at the Mac's own repeat rate, and honours the game's request for the shortest
  delay while it's in front.
* **Music:** the MIDI songs play through the system's General MIDI synthesizer (Apple's built-in synth on the Mac),
  set up like the Windows 3.1 MIDI Mapper's "Extended MIDI" setup: channels 1–10 are played. Microsoft's files carry
  each part twice, on 1–10 for General MIDI and on 13–16 for FM sound cards.
* **Help:** a viewer for the game's WinHelp 3.0 file, with its jumps and the Help menu's keyword lookups.

### What's different from the original

* The help viewer is simpler than Windows 3.1's WinHelp window (no Search, History or Bookmark menus).
* Menus, dialogs and system text use the Windows 3.1 look with open-licensed fonts instead of the Windows system
  fonts.
* The window shows only the game (its menu bar and play area), scaled up with sharp pixels. ⌘Q quits; Ctrl+⌘F
  switches full screen.

## Building from source

```sh
# macOS (Apple Silicon): needs the Xcode command line tools (xcode-select --install)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build -j
open build/ChipsChallenge.app

# Windows: Visual Studio 2022 (Desktop development with C++) or the VS Build Tools
cmake -S . -B build -A x64
cmake --build build --config Release
build\Release\ChipsChallenge.exe

# Linux: needs the SDL2 build dependencies (see .github/workflows/build.yml); music is silent on Linux
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

SDL2 and FreeType are downloaded and built automatically.

Command-line options:

| Option | Meaning |
|---|---|
| `--import <.zip, folder or CHIPS.EXE>` | import the game files (a bare `.zip` path works too, e.g. drag onto the app) |
| `--data <folder>` | keep the imported game, progress and log in this folder instead of the default |
| `--scale <n>` | initial window scale |

For testing and bug reports: `--headless` (no window or sound), `--script <file>` (scripted input, one
`<milliseconds> <command>` per line: `click x y`, `move x y`, `key <vk>`, `down <vk>`, `up <vk>`, `type <text>`,
`menu Level/Go To`, `shot file.ppm`, `tree`, `quit`), `--max-ms <ms>`, `--timescale <x>` (run the clock faster),
`--trace` and `--trace-api <Name,Name,…>` (log Windows calls to `chips.log`).

Every push is built for macOS, Windows and Linux by GitHub Actions (`.github/workflows/build.yml`). To publish a
release, raise the version in `CMakeLists.txt` and add a section for it to `CHANGELOG.md` in the same push: the build
then creates release `vX.Y.Z` with the Mac and Windows downloads. Pushes that only change documentation aren't built.

### Repository layout

```
src/        the 16-bit Windows runtime and platform layer (C++17, SDL2, FreeType)
  cpu.*       386 + x87 interpreter          ne.cpp      NE program and DLL loader
  kernel*.cpp KERNEL, DOS calls, local heaps user.cpp    windows, messages, timers, keyboard
  gdi.cpp     drawing, palettes, DIBs        font.cpp    TrueType text
  menu.cpp    menus                          controls.cpp, dialog.cpp  dialogs
  mmsystem.cpp, midi.cpp  sound, MCI sequencer   host_midi.cpp  system MIDI synth
  winhelp.cpp help files and viewer          chipsapi.cpp  functions added for this game
  importer.cpp, welcome.cpp  game import and first-run screen
  gameicon.cpp  the game's icon from your copy   platform*.cpp/.mm  file picker, Finder icon
res/        Windows resources (version from CMakeLists.txt), macOS Info.plist
fonts/      open-licensed UI fonts (SIL OFL 1.1)
docs/       screenshot.jpg
```

## License and legal

The source code in this repository is licensed under the **GNU General Public License v3.0** (see [LICENSE](LICENSE)).
SDL2 is used under the zlib license and FreeType under the FreeType License. The fonts in `fonts/` are renamed
subsets of the Liberation fonts, under the SIL Open Font License 1.1.

This is an unofficial fan project. It is not affiliated with or endorsed by Microsoft, Epyx, or any current rights
holder. *Chip's Challenge* is a trademark of its respective owner. Apart from the screenshot in `docs/`, the
repository and downloads contain no original game material; you need your own copy of the game to play.
