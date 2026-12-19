// First-run screen: asks for the game files (a .zip, or the folder with CHIPS.EXE) and imports them.
#include <SDL.h>

#include <algorithm>
#include <filesystem>
#include <thread>
#include <atomic>

#include "host.h"
#include "importer.h"
#include "win16.h"

namespace fs = std::filesystem;

namespace w16 {

void present();

static void drawCentered(int y, const std::string& s, uint8_t color, FontInst* f) {
    int w = f->textWidth(s);
    drawTextScreen((Sys::W - w) / 2, y, s, color, f, Rect(0, 0, Sys::W, Sys::H));
}

static void drawScreen(const std::string& status, float progress, bool busy, const Rect& button, bool hover) {
    // palette: use static colours only
    uint8_t bg = C_DKBLUE, fg = C_WHITE;
    fillRectScreen(Rect(0, 0, Sys::W, Sys::H), bg);
    uint8_t lf[50] = {};
    auto mk = [&](int h, int weight, const char* face) {
        memset(lf, 0, sizeof lf);
        lf[0] = (uint8_t)(-h); lf[1] = 0xff;
        lf[8] = (uint8_t)weight; lf[9] = (uint8_t)(weight >> 8);
        strncpy((char*)&lf[18], face, 31);
        return fontCreate(lf);
    };
    static auto title = mk(40, 700, "Arial");
    static auto body = mk(15, 400, "Arial");
    static auto bold = mk(15, 700, "Arial");
    drawCentered(70, "Chip's Challenge", C_YELLOW, title.get());
    drawCentered(130, "Welcome! This runs the original Windows 3.1 game from Microsoft Entertainment Pack 4.", fg, body.get());
    drawCentered(165, "To play, choose your copy of the game: its .zip archive,", fg, body.get());
    drawCentered(187, "or the CHIPS.EXE file in its folder.", fg, body.get());
    if (!busy) {
        fillRectScreen(button, hover ? C_LTGRAY : C_WHITE);
        frameRectScreen(button, C_BLACK);
        frameRectScreen(button.inflate(-1), C_DKGRAY);
        int tw = bold->textWidth("Choose game files...");
        drawTextScreen(button.l + (button.w() - tw) / 2, button.t + (button.h() - bold->height) / 2, "Choose game files...",
                       C_BLACK, bold.get(), button);
        drawCentered(button.b + 16, "You can also drag the .zip or the folder onto this window.", C_SKYBLUE, body.get());
    } else {
        Rect bar(170, 260, 470, 280);
        frameRectScreen(bar, C_WHITE);
        fillRectScreen(Rect(bar.l + 2, bar.t + 2, bar.l + 2 + (int)((bar.w() - 4) * progress), bar.b - 2), C_YELLOW);
    }
    if (!status.empty()) {
        // wrap status at ~70 chars per line
        int y = 330;
        std::string s = status, line;
        size_t p = 0;
        while (p < s.size()) {
            size_t nl = s.find('\n', p);
            std::string seg = s.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
            p = nl == std::string::npos ? s.size() : nl + 1;
            while (!seg.empty()) {
                std::string piece = seg;
                while (body->textWidth(piece) > 560) {
                    size_t sp = piece.rfind(' ');
                    if (sp == std::string::npos) break;
                    piece = piece.substr(0, sp);
                }
                drawCentered(y, piece, C_WHITE, body.get());
                y += body->height + 2;
                seg = seg.size() > piece.size() ? seg.substr(piece.size() + 1) : "";
            }
        }
    }
    drawCentered(440, "Chip's Challenge is (C) Epyx and Microsoft. This program needs your own copy of the game.", C_SKYBLUE, body.get());
}

bool runWelcome(const std::string& dataDir, std::string& error) {
    g_sys.cursor = 0;
    Rect button(220, 220, 420, 252);
    std::string status;
    auto doImport = [&](const std::string& path) -> bool {
        std::atomic<float> prog{0};
        std::atomic<bool> fin{false};
        bool ok = false;
        std::string err;
        std::thread t([&] {
            ok = importGame(path, dataDir, err);
            prog = 1;
            fin = true;
        });
        while (!fin) {
            host::Event ev;
            while (host::poll(ev)) {}
            drawScreen("Copying the game files...", prog, true, button, false);
            present();
            host::wait(30);
        }
        t.join();
        if (!ok) status = err;
        return ok;
    };
    bool hover = false;
    for (;;) {
        host::Event ev;
        while (host::poll(ev)) {
            if (ev.type == host::Event::Quit) return false;
            if (ev.type == host::Event::MouseMove) { g_sys.mouseX = ev.x; g_sys.mouseY = ev.y; hover = button.contains(ev.x, ev.y); }
            if (ev.type == host::Event::Drop) { if (doImport(ev.text)) return true; }
            if ((ev.type == host::Event::MouseUp && ev.button == 1 && button.contains(ev.x, ev.y)) ||
                (ev.type == host::Event::KeyDown && ev.vk == 0x0d)) {
                std::string p = host::pickFile("Choose the Chip's Challenge .zip or CHIPS.EXE");
                if (!p.empty() && doImport(p)) return true;
            }
        }
        drawScreen(status, 0, false, button, hover);
        present();
        host::wait(30);
    }
    (void)error;
}

}  // namespace w16
