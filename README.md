# Chip's Challenge for macOS (Apple Silicon) and Windows

A native port of **Chip's Challenge** for Windows 3.1 (Microsoft Entertainment Pack 4, 1992) to
macOS on Apple Silicon, with Windows and Linux builds from the same source.

It is not a remake. The port runs the original `CHIPS.EXE` and `WEP4UTIL.DLL` from your own copy
of the game in a purpose-built Windows 3.1 runtime, so the levels, the rules (including every
quirk of the Microsoft ruleset), the graphics, the dialogs and the timing are the original game's.
Nothing from the game is included here: the first launch asks for your copy.

**Downloads:** see the [Releases page](../../releases/latest).

## What you need

Your *Chip's Challenge* files: the .zip archive, or the folder holding `CHIPS.EXE`, `CHIPS.DAT`
and `WEP4UTIL.DLL` (the .WAV and .MID files and `CHIPS.HLP` are used too). On first launch choose
the .zip or `CHIPS.EXE`, or drag either onto the window. The files are copied into the app's data
folder (`~/Library/Application Support/Microsoft Entertainment Pack/Chips Challenge` on a Mac), as
drive `C:\WEP4`.

The game also uses two files from Windows 3.1 itself: `CHIMES.WAV` (socket and "sound on" sounds)
and `CANYON.MID` (one of the three songs). If they are in the folder or .zip you import, they are
placed in the emulated `C:\WINDOWS`; without them those sounds are silent and the game plays its
other songs, as it would on a PC that lacked them.

For a private copy, the game files can also travel inside the app: put them in
`Chip's Challenge.app/Contents/Resources/Game` (re-sign the app afterwards, e.g.
`codesign --force --deep -s - "Chip's Challenge.app"`), or in a `Game` folder next to the program
on Windows/Linux. They are imported on first launch.

Music and sound effects start off, as in the original; switch them on in the **Options** menu.
Your progress, passwords and best times are kept in `C:\WINDOWS\ENTPACK.INI` in the data folder.

## How it works

- **CPU:** an interpreter for the 16-bit x86 code (real/protected-mode 286/386 instructions used
  by Windows 3.1 programs), running the game's own code segments.
- **Windows 3.1:** native KERNEL, USER, GDI, MMSYSTEM and WinHelp written for this runtime: NE
  module loader (the game loads its `WEP4UTIL.DLL` and `MMSYSTEM.DLL` like on Windows), window
  manager, menus, dialogs and controls with the Windows 3.1 look, GDI on a 640×480 256-colour
  screen (DIBs including RLE4/RLE8), private profile (INI) files.
- **Timing:** USER timers follow Windows 3.1's model: they are driven by the PC timer tick
  (18.2 Hz, 54.925 ms) and fire on tick boundaries, so the game's 110 ms timer gives an in-game
  second of 1.0985 s, exactly as under Windows 3.1 (later versions of Windows ran the game at
  different speeds). `GetTickCount` advances once per tick, as it did.
- **Keyboard:** key autorepeat is generated the way the PC keyboard did under Windows 3.1, with the
  Control Panel delay and rate (`KeyboardDelay`/`KeyboardSpeed` in WIN.INI) rather than the Mac's
  repeat settings. The game shortens the delay while it is active through
  `SystemParametersInfo`, exactly as it did on Windows.
- **Sound:** `sndPlaySound` for the effects; the MCI sequencer plays the MIDI songs. They go
  through the system's General MIDI synthesizer (Apple's DLS synth on macOS, the MIDI Mapper on
  Windows) set up like the Windows 3.1 MIDI Mapper's "Extended MIDI" setup: channels 1–10 are
  played and 11–16 are not. (Microsoft's MIDI files carry each part twice, on 1–10 for General MIDI
  synths and on 13–16 for FM cards.)
- **Help:** a WinHelp viewer that reads the game's WinHelp 3.0 `CHIPS.HLP` (topics, jumps,
  keyword lookups from the Help menu).

The window shows the game's own window (menu bar and play area) scaled up with sharp pixels.
⌘Q quits; Ctrl+⌘F switches full screen.

## Building

Needs CMake 3.20+ and a C++17 compiler. SDL2 and FreeType are downloaded and built automatically.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 8
```

On a Mac this gives `build/ChipsChallenge.app` (arm64 by default on Apple Silicon).

Developer options: `--data DIR` (data folder), `--import PATH`, `--headless`, `--script FILE`
(timed input and screenshots), `--frames DIR`, `--trace-api A,B`, `--timescale N`.

## Licence

GPL-3.0. The UI fonts are renamed subsets of the Liberation fonts (SIL Open Font Licence).
*Chip's Challenge* is © Epyx and Microsoft; this project is not affiliated with either and contains
none of the game's files.
