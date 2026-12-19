# Changelog

## 1.0.1 (2026-12-19)
- The game's own icon (Chip, read from your CHIPS.EXE) is used for the window, the Dock and the taskbar, and on
  the Mac for the app in Finder.
- The first launch asks you to choose your game files. It no longer searches your Downloads, Desktop and
  Documents folders and imports what it finds.
- Game files placed inside the app (`Chip's Challenge.app/Contents/Resources/Game`, or a `Game` folder next to the
  program on Windows) are imported on first launch, for a private copy that's ready to play.
- Each launch writes the port version and the game build to the first line of `chips.log`, to help with problem
  reports.
- The Windows `.exe` shows its real version in Properties.
- Repository tidy-up: development-only test tools and code left over from other ports removed. The game plays the
  same.

## 1.0.0 (2026-12-18)
- First release.
