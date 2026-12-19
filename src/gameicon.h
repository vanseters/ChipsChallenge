// The game's icon, read from the imported CHIPS.EXE each launch (nothing from the game is built in).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Icon {
    int w = 0, h = 0;
    std::vector<uint32_t> argb;  // 0xAARRGGBB, top row first
};

bool loadGameIcon(const std::string& exePath, Icon& icon);  // the first icon of a Windows 3.x (NE) program
Icon scaleIcon(const Icon& src, int factor);                // nearest-neighbour, keeps the pixel art crisp
// macOS: the icon as a rounded tile on Apple's icon grid (824 of 1024 px). The tile is filled with the icon's
// frame colour, so the rounded corners don't cut into the picture.
Icon macTile(const Icon& src);
