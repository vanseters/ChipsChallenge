// Imports the game files from the user's own copy of Chip's Challenge (.zip, folder or CHIPS.EXE).
#pragma once
#include <string>

bool importGame(const std::string& sourcePath, const std::string& dataDir, std::string& error);
bool gameImported(const std::string& dataDir);
std::string gameDir(const std::string& dataDir);  // host folder that is C:\WEP4
void prepareDrives(const std::string& dataDir);   // creates WIN.INI etc.
