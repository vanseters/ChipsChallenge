// Chip's Challenge - native runtime entry point: runs the original Windows 3.1 CHIPS.EXE.
#include <SDL.h>
#include <thread>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "emu.h"
#include "gameicon.h"
#include "host.h"
#include "importer.h"
#include "vfs.h"
#include "win16.h"

#ifndef CHIPS_VERSION
#define CHIPS_VERSION "dev"
#endif

namespace fs = std::filesystem;
using namespace w16;

namespace w16 {
void userInit();
void registerDialogApi(Emu& e);
void setLogFile(FILE* f);
void writeScreenshot(const std::string& path);
bool runWelcome(const std::string& dataDir, std::string& error);
Wnd* mainAppWindow();
void registerExtra(Emu& e);
void userTaskExit(uint16_t task);
void midiShutdown();
extern int g_kbDelay, g_kbSpeed;
}  // namespace w16

static std::string g_dataDir;

// The game's own icon from the imported CHIPS.EXE: on the Mac a rounded tile for the Dock and the .app in
// Finder; elsewhere the 32x32 picture at twice its size for the window and taskbar.
static void applyGameIcon(const std::string& exePath) {
    Icon icon;
    if (!loadGameIcon(exePath, icon)) return;
#ifdef __APPLE__
    Icon tile = macTile(icon);
    host::setIcon(tile.argb.data(), tile.w, tile.h);
    host::setAppFileIcon(tile.argb.data(), tile.w, tile.h);
#else
    Icon big = scaleIcon(icon, 2);
    host::setIcon(big.argb.data(), big.w, big.h);
#endif
}

namespace w16 { void composeFrame(std::vector<uint32_t>& rgba); }
static void writePPM(const std::string& path) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    std::vector<uint32_t> rgba;
    composeFrame(rgba);
    fprintf(f, "P6\n%d %d\n255\n", Sys::W, Sys::H);
    for (uint32_t p : rgba) { uint8_t c[3] = {(uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p}; fwrite(c, 1, 3, f); }
    fclose(f);
}
void w16::writeScreenshot(const std::string& path) { writePPM(path); }

struct ScriptStep {
    uint32_t t;
    std::string cmd;
    int a = 0, b = 0;
    std::string s;
};

int main(int argc, char** argv) {
    bool headless = false;
    std::string importPath, scriptPath, program;
    int scale = 0;
    uint32_t maxMs = 0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--headless") headless = true;
        else if (a == "--trace") g_trace = true;
        else if (a == "--trace-api" && i + 1 < argc) {
            std::stringstream ss(argv[++i]);
            std::string n;
            while (std::getline(ss, n, ',')) g_traceApis.insert(n);
        }
        else if (a == "--data" && i + 1 < argc) g_dataDir = argv[++i];
        else if (a == "--import" && i + 1 < argc) importPath = argv[++i];
        else if (a == "--run" && i + 1 < argc) program = argv[++i];
        else if (a == "--script" && i + 1 < argc) scriptPath = argv[++i];
        else if (a == "--scale" && i + 1 < argc) scale = atoi(argv[++i]);
        else if (a == "--max-ms" && i + 1 < argc) maxMs = (uint32_t)atoi(argv[++i]);
        else if (a == "--timescale" && i + 1 < argc) host::setTimeScale(atof(argv[++i]));
        else if (a.size() > 4 && (a.substr(a.size() - 4) == ".zip" || a.substr(a.size() - 4) == ".ZIP"))
            importPath = a;  // a .zip opened with the app
    }
    if (g_dataDir.empty()) {
        char* pp = SDL_GetPrefPath("Microsoft Entertainment Pack", "Chips Challenge");
        g_dataDir = pp ? pp : "./chips-data/";
        if (pp) SDL_free(pp);
    }
    while (!g_dataDir.empty() && (g_dataDir.back() == '/' || g_dataDir.back() == '\\')) g_dataDir.pop_back();
    fs::create_directories(g_dataDir);
    FILE* lf = fopen((g_dataDir + "/chips.log").c_str(), "w");
    if (lf && !headless) setLogFile(lf);

    if (!host::init("Chip's Challenge", headless, scale)) {
        fprintf(stderr, "could not initialise video: %s\n", SDL_GetError());
        return 1;
    }

    fontInit();
    setStaticColors();

    // first-run import of the game files
    if (!importPath.empty()) {
        std::string err;
        if (!importGame(importPath, g_dataDir, err)) {
            host::errorBox("Chip's Challenge", "Could not import the game files:\n" + err);
            if (headless) return 1;
        }
    }
    // A private build can carry the game files: Contents/Resources/Game in the Mac app, or a Game
    // folder next to the program elsewhere. They are imported on first launch like a chosen copy.
    if (!gameImported(g_dataDir) && importPath.empty()) {
        if (char* b = SDL_GetBasePath()) {
            std::string bundled = std::string(b) + "Game";
            SDL_free(b);
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::u8path(bundled) / "CHIPS.EXE", ec)) {
                std::string err;
                if (!importGame(bundled, g_dataDir, err)) logf("bundled game files: %s", err.c_str());
            }
        }
    }
    if (!gameImported(g_dataDir)) {
        if (headless) { fprintf(stderr, "game not imported (use --import)\n"); return 1; }
        std::string err;
        if (!runWelcome(g_dataDir, err)) { host::shutdown(); return 0; }
    }
    prepareDrives(g_dataDir);
    g_vfs.drives['C'] = g_dataDir + "/C";
    {
        bool found = false;
        std::string ini = g_dataDir + "/C/WINDOWS/WIN.INI";
        std::string v = iniGet(ini, "windows", "KeyboardDelay", found);
        if (found) g_kbDelay = std::max(0, std::min(3, atoi(v.c_str())));
        v = iniGet(ini, "windows", "KeyboardSpeed", found);
        if (found) g_kbSpeed = std::max(0, std::min(31, atoi(v.c_str())));
    }
    if (program.empty()) program = "C:\\WEP4\\CHIPS.EXE";
    program = g_vfs.absolute(program);
    g_vfs.curDrive = program[0];
    g_vfs.curDir[program[0]] = program.substr(2, program.rfind('\\') - 2);
    if (g_vfs.curDir[program[0]].empty()) g_vfs.curDir[program[0]] = "\\";
    {
        std::string host = g_vfs.toHost(program);
        std::ifstream f(host, std::ios::binary);
        std::vector<uint8_t> image((std::istreambuf_iterator<char>(f)), {});
        uint32_t fnv = 2166136261u;  // identifies the game build in problem reports
        for (uint8_t c : image) fnv = (fnv ^ c) * 16777619u;
        logf("Chip's Challenge port %s; CHIPS.EXE %zu bytes, FNV-1a %08x", CHIPS_VERSION, image.size(), fnv);
        applyGameIcon(host);
    }

    Emu emu;
    emu.builtinModules = {"KERNEL", "USER", "GDI", "KEYBOARD", "MMSYSTEM", "WIN87EM", "COMMDLG", "SOUND", "SYSTEM", "SHELL", "TOOLHELP", "DISPLAY", "MOUSE"};
    emu.searchModuleFile = [&](const std::string& name, const std::string& fromDir) -> std::string {
        auto tryPath = [](const std::string& p) -> std::string {
            if (g_vfs.exists(p) && !g_vfs.isDir(p)) return g_vfs.absolute(p);
            if (p.find('.', p.find_last_of("\\:") + 1) == std::string::npos) {
                for (const char* ext : {".DLL", ".EXE"}) if (g_vfs.exists(p + ext)) return g_vfs.absolute(p + ext);
            }
            return "";
        };
        if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos) return tryPath(name);
        std::vector<std::string> dirs = {"", "C:\\WINDOWS", "C:\\WINDOWS\\SYSTEM"};
        if (!fromDir.empty()) dirs.insert(dirs.begin(), fromDir);
        if (emu.mainModule) dirs.push_back(emu.mainModule->path.substr(0, emu.mainModule->path.rfind('\\')));
        for (auto& d : dirs) {
            std::string r = tryPath(d.empty() ? name : d + "\\" + name);
            if (!r.empty()) return r;
        }
        return "";
    };
    registerKernel(emu);
    registerUser(emu);
    registerDialogApi(emu);
    registerGdi(emu);
    registerMmsystem(emu);
    registerCommdlg(emu);
    registerExtra(emu);
    gdiInitStock();
    userInit();

    if (!emu.loadNE({}, program)) {
        host::errorBox("Chip's Challenge", program + " could not be loaded. Details are in chips.log in:\n" + g_dataDir);
        return 1;
    }

    // headless scripting / frame capture
    std::vector<ScriptStep> script;
    if (!scriptPath.empty()) {
        std::ifstream sf(scriptPath);
        std::string line;
        while (std::getline(sf, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream is(line);
            ScriptStep st;
            is >> st.t >> st.cmd;
            if (st.cmd == "click" || st.cmd == "rclick" || st.cmd == "move") is >> st.a >> st.b;
            else if (st.cmd == "key" || st.cmd == "down" || st.cmd == "up") is >> st.a;
            else if (st.cmd == "type" || st.cmd == "shot" || st.cmd == "menu") { std::getline(is, st.s); if (!st.s.empty() && st.s[0] == ' ') st.s = st.s.substr(1); }
            script.push_back(st);
        }
    }
    size_t scriptPos = 0;
    emu.idleHook = [&]() {
        uint32_t t = nowMs();
        while (scriptPos < script.size() && script[scriptPos].t <= t) {
            ScriptStep& st = script[scriptPos++];
            host::Event ev;
            if (st.cmd == "click" || st.cmd == "rclick") {
                ev.type = host::Event::MouseMove; ev.x = st.a; ev.y = st.b; host::inject(ev);
                ev.type = host::Event::MouseDown; ev.button = st.cmd == "click" ? 1 : 2; host::inject(ev);
                ev.type = host::Event::MouseUp; host::inject(ev);
            } else if (st.cmd == "down" || st.cmd == "up") {  // hold / release a key
                ev.type = st.cmd == "down" ? host::Event::KeyDown : host::Event::KeyUp; ev.vk = st.a; host::inject(ev);
            } else if (st.cmd == "move") {
                ev.type = host::Event::MouseMove; ev.x = st.a; ev.y = st.b; host::inject(ev);
            } else if (st.cmd == "key") {
                ev.type = host::Event::KeyDown; ev.vk = st.a; host::inject(ev);
                ev.type = host::Event::KeyUp; host::inject(ev);
            } else if (st.cmd == "type") {
                for (char c : st.s) {
                    ev = host::Event();
                    ev.type = host::Event::KeyDown;
                    ev.vk = toupper((unsigned char)c);
                    if (c == ' ') ev.vk = 0x20;
                    host::inject(ev);
                    host::Event tx; tx.type = host::Event::Text; tx.text = std::string(1, c); host::inject(tx);
                    ev.type = host::Event::KeyUp; host::inject(ev);
                }
            } else if (st.cmd == "shot") {  // shot <file.ppm>
                writePPM(st.s);
            } else if (st.cmd == "menu") {
                // "menu Help/Help Contents" - chooses a menu command by name
                Wnd* mw = mainAppWindow();
                Menu* bar = mw ? menuGet(mw->hmenu) : nullptr;
                auto norm = [](std::string t) {
                    std::string o;
                    for (char c : t) { if (c == '\t') break; if (c != '&' && c != '.') o.push_back((char)tolower((unsigned char)c)); }
                    while (!o.empty() && o.back() == ' ') o.pop_back();
                    return o;
                };
                size_t sl = st.s.find('/');
                std::string top = norm(st.s.substr(0, sl)), item = norm(st.s.substr(sl + 1));
                bool done = false;
                if (bar) {
                    sendMessage(mw->h, WM_INITMENU, mw->hmenu, 0);
                    for (size_t i = 0; i < bar->items.size() && !done; i++) {
                        if (norm(bar->items[i].text) != top) continue;
                        sendMessage(mw->h, WM_INITMENUPOPUP, bar->items[i].popup, (uint32_t)i);
                        Menu* pm = menuGet(bar->items[i].popup);
                        if (pm) for (auto& it : pm->items) if (norm(it.text) == item) { postMessage(mw->h, WM_COMMAND, it.id, 0); done = true; break; }
                    }
                }
                if (!done) logf("script: menu item '%s' not found", st.s.c_str());
            } else if (st.cmd == "tree") {
                std::function<void(uint16_t, int)> dump = [&](uint16_t h, int d) {
                    Wnd* w = wndGet(h);
                    if (!w) return;
                    logf("%*s%04X %s '%s' style %08X wr %d,%d-%d,%d cr %d,%d-%d,%d id %d inv %zu", d * 2, "", h,
                         w->cls ? w->cls->name.c_str() : "?", w->text.c_str(), w->style, w->wr.l, w->wr.t, w->wr.r, w->wr.b,
                         w->cr.l, w->cr.t, w->cr.r, w->cr.b, w->id, w->invalid.rects.size());
                    for (uint16_t c : w->children) dump(c, d + 1);
                };
                dump(g_sys.desktop, 0);
                logf("focus %04X active %04X capture %04X", g_sys.focus, g_sys.active, g_sys.capture);
            } else if (st.cmd == "quit") {
                emu.quit = true;
            }
        }
        if (maxMs && t > maxMs) emu.quit = true;
    };

    uint32_t quitAt = 0;
    emu.cpu->periodic = [&]() {
        uint32_t t = nowMs();
        if (maxMs && t > maxMs + 3000) {
            logf("watchdog: still running at %s, stopping", emu.cpu->where().c_str());
            emu.cpu->halted = true;
        }
        if (emu.quit && !quitAt) quitAt = t;
        (void)quitAt;
    };
    emu.onTaskExit = userTaskExit;
    {
        // The programs run on threads of their own (the first one too); this thread looks after the
        // window, which macOS only allows from the main thread.
        std::string fault;
        std::thread first([&] {
            emu.cpu->run();
            fault = emu.cpu->fault;
            emu.finishTask();
        });
        host::serveMainThread([&] {
            std::lock_guard<std::mutex> lk(emu.taskMx);
            return emu.current == nullptr;
        });
        first.join();
        for (auto& t : emu.tasks) if (t->thread.joinable()) t->thread.join();
        if (!fault.empty()) emu.cpu->fault = fault;
    }
    if (!emu.cpu->fault.empty() && !emu.quit) {
        logf("emulation stopped: %s", emu.cpu->fault.c_str());
        host::errorBox("Chip's Challenge", "The game stopped unexpectedly:\n" + emu.cpu->fault +
                                          "\n\nDetails are in chips.log in:\n" + g_dataDir);
    }
    midiShutdown();
    host::shutdown();
    if (lf) fclose(lf);
    return emu.exitCode;
}
