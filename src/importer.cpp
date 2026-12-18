// Imports the game files of Chip's Challenge (Microsoft Entertainment Pack 4 for Windows 3.1)
// from the user's own copy: a .zip archive, the folder holding CHIPS.EXE, or CHIPS.EXE itself.
// The files go to C:\WEP4 on the emulated drive C:, as the Entertainment Pack's setup put them.
#include "importer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

extern "C" int stbi_zlib_decode_noheader_buffer(char* obuffer, int olen, const char* ibuffer, int ilen);

namespace fs = std::filesystem;

namespace {

std::string upperName(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::string lowerExt(const fs::path& p) {
    std::string e = p.extension().string();
    for (auto& c : e) c = (char)tolower((unsigned char)c);
    return e;
}

bool readFile(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool writeFile(const fs::path& p, const std::vector<uint8_t>& d) {
    fs::path tmp = p;
    tmp += ".part";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) return false;
        o.write((const char*)d.data(), (std::streamsize)d.size());
        if (!o) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    return !ec;
}

// The 8.3 file names of the game, keyed by upper-case name -> contents.
using FileSet = std::map<std::string, std::vector<uint8_t>>;

bool is83(const std::string& n) {
    size_t dot = n.find('.');
    std::string base = n.substr(0, dot), ext = dot == std::string::npos ? "" : n.substr(dot + 1);
    return !base.empty() && base.size() <= 8 && ext.size() <= 3 && ext.find('.') == std::string::npos;
}

// Reads every file in a zip archive whose name is a plain 8.3 name, from the folder that holds
// CHIPS.EXE (archives sometimes put the game in a sub-folder).
bool readZip(const fs::path& zipPath, FileSet& files, std::string& err) {
    std::vector<uint8_t> z;
    if (!readFile(zipPath, z)) { err = "Could not open " + zipPath.string(); return false; }
    auto r16 = [&](size_t o) { return o + 2 <= z.size() ? (uint32_t)(z[o] | (z[o + 1] << 8)) : 0u; };
    auto r32 = [&](size_t o) { return r16(o) | (r16(o + 2) << 16); };
    // end of central directory
    size_t eocd = std::string::npos;
    for (size_t i = z.size() >= 22 ? z.size() - 22 : 0; i + 1 > 0 && i + 65557 >= z.size(); i--) {
        if (r32(i) == 0x06054b50) { eocd = i; break; }
        if (i == 0) break;
    }
    if (eocd == std::string::npos) { err = "This file isn't a zip archive."; return false; }
    uint32_t count = r16(eocd + 10), cdOff = r32(eocd + 16);
    struct Ent { std::string dir, name; uint32_t method, csize, usize, local; };
    std::vector<Ent> ents;
    size_t p = cdOff;
    for (uint32_t i = 0; i < count && p + 46 <= z.size() && r32(p) == 0x02014b50; i++) {
        uint32_t nlen = r16(p + 28), xlen = r16(p + 30), clen = r16(p + 32);
        std::string full((const char*)&z[p + 46], std::min<size_t>(nlen, z.size() - p - 46));
        std::replace(full.begin(), full.end(), '\\', '/');
        size_t sl = full.rfind('/');
        Ent e{sl == std::string::npos ? "" : full.substr(0, sl), sl == std::string::npos ? full : full.substr(sl + 1),
              r16(p + 10), r32(p + 20), r32(p + 24), r32(p + 42)};
        if (!e.name.empty()) ents.push_back(e);
        p += 46 + nlen + xlen + clen;
    }
    std::string gameDir;
    bool found = false;
    for (auto& e : ents)
        if (upperName(e.name) == "CHIPS.EXE") { gameDir = e.dir; found = true; break; }
    if (!found) { err = "This archive doesn't contain Chip's Challenge (CHIPS.EXE was not found)."; return false; }
    for (auto& e : ents) {
        if (e.dir != gameDir || !is83(upperName(e.name))) continue;
        size_t lh = e.local;
        if (lh + 30 > z.size() || r32(lh) != 0x04034b50) { err = "The archive is damaged."; return false; }
        size_t data = lh + 30 + r16(lh + 26) + r16(lh + 28);
        if (data + e.csize > z.size()) { err = "The archive is damaged (it may be incomplete)."; return false; }
        std::vector<uint8_t> out(e.usize);
        if (e.method == 0) {
            if (e.csize != e.usize) { err = "The archive is damaged."; return false; }
            memcpy(out.data(), &z[data], e.usize);
        } else if (e.method == 8) {
            int n = stbi_zlib_decode_noheader_buffer((char*)out.data(), (int)out.size(), (const char*)&z[data], (int)e.csize);
            if (n != (int)e.usize) { err = "Could not unpack " + e.name + " from the archive."; return false; }
        } else {
            err = e.name + " is packed with a compression method this program can't read. Unzip the archive and choose the folder instead.";
            return false;
        }
        files[upperName(e.name)] = std::move(out);
    }
    return true;
}

bool readFolder(const fs::path& dir, FileSet& files, std::string& err) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        std::string n = upperName(e.path().filename().string());
        if (!is83(n)) continue;
        std::vector<uint8_t> d;
        if (!readFile(e.path(), d)) { err = "Could not read " + e.path().string(); return false; }
        files[n] = std::move(d);
    }
    if (!files.count("CHIPS.EXE")) { err = "This folder doesn't contain Chip's Challenge (CHIPS.EXE was not found)."; return false; }
    return true;
}

}  // namespace

std::string gameDir(const std::string& dataDir) { return (fs::path(dataDir) / "C" / "WEP4").string(); }

bool gameImported(const std::string& dataDir) {
    std::error_code ec;
    fs::path d = gameDir(dataDir);
    return fs::exists(d / "CHIPS.EXE", ec) && fs::exists(d / "CHIPS.DAT", ec) && fs::exists(d / "WEP4UTIL.DLL", ec);
}

bool importGame(const std::string& sourcePath, const std::string& dataDir, std::string& error) {
    fs::path src = fs::u8path(sourcePath);
    std::error_code ec;
    FileSet files;
    if (fs::is_directory(src, ec)) {
        if (!readFolder(src, files, error)) return false;
    } else if (lowerExt(src) == ".zip") {
        if (!readZip(src, files, error)) return false;
    } else if (upperName(src.filename().string()) == "CHIPS.EXE") {
        if (!readFolder(src.parent_path(), files, error)) return false;
    } else {
        error = "Choose the zip archive of Chip's Challenge, or the CHIPS.EXE file from its folder.";
        return false;
    }
    for (const char* need : {"CHIPS.EXE", "CHIPS.DAT", "WEP4UTIL.DLL"})
        if (!files.count(need)) {
            error = std::string("Your copy of Chip's Challenge is missing ") + need + ".";
            return false;
        }
    // The game files only: the pack's other programs, if present, aren't needed.
    fs::path dst = gameDir(dataDir);
    fs::create_directories(dst, ec);
    for (auto& kv : files) {
        const std::string& n = kv.first;
        std::string ext = n.substr(n.find('.') == std::string::npos ? n.size() : n.find('.'));
        bool want = n.rfind("CHIP", 0) == 0 || n == "WEP4UTIL.DLL" || ext == ".WAV" || ext == ".MID";
        if (n == "CHIMES.WAV" || n == "CANYON.MID") want = false;  // Windows files, see below
        if (!want) continue;
        if (!writeFile(dst / n, kv.second)) { error = "Could not write " + (dst / n).string(); return false; }
    }
    // Windows 3.1's own CHIMES.WAV and CANYON.MID (the game uses both) go to C:\WINDOWS if supplied
    prepareDrives(dataDir);
    for (const char* sysFile : {"CHIMES.WAV", "CANYON.MID"})
        if (files.count(sysFile)) writeFile(fs::path(dataDir) / "C" / "WINDOWS" / sysFile, files[sysFile]);
    return gameImported(dataDir);
}

void prepareDrives(const std::string& dataDir) {
    fs::path win = fs::path(dataDir) / "C" / "WINDOWS";
    std::error_code ec;
    fs::create_directories(win / "SYSTEM", ec);
    fs::create_directories(win / "TEMP", ec);
    fs::path wini = win / "WIN.INI";
    if (!fs::exists(wini, ec)) {
        std::ofstream f(wini, std::ios::binary);
        // as Windows 3.1 Setup wrote it (the keyboard settings are the Control Panel defaults)
        f << "[windows]\r\nBeep=yes\r\nBorderWidth=3\r\nCursorBlinkRate=530\r\nDoubleClickSpeed=452\r\n"
             "KeyboardDelay=2\r\nKeyboardSpeed=31\r\n\r\n[sounds]\r\n\r\n";
    }
}
