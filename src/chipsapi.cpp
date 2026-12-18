// Windows 3.1 functions used by Chip's Challenge and WEP4UTIL.DLL that the runtime didn't have yet.
#include <algorithm>
#include <cstring>

#include "emu.h"
#include "vfs.h"
#include "win16.h"

namespace w16 {

extern int g_kbDelay, g_kbSpeed;
int findResource(Emu& e, const std::string& name, const std::string& type, uint16_t hInst = 0);
std::vector<uint8_t> resourceData(Emu& e, int idx);

// Same frame sizes as the window manager's non-client layout (user.cpp).
static void adjustRect(Rect& r, uint32_t style, uint32_t exStyle, bool menu) {
    int border = 0, caption = 0;
    bool dlgFrame = (exStyle & 1) || ((style & WS_DLGFRAME) && !(style & WS_BORDER));
    if (style & WS_THICKFRAME) border = 4;
    else if (dlgFrame) border = 4;
    else if (style & WS_BORDER) border = 1;
    if ((style & WS_CAPTION) == WS_CAPTION) caption = 19;
    r.l -= border;
    r.r += border;
    r.t -= border + caption + (menu ? menuBarHeight(nullptr) : 0);
    r.b += border;
}

void registerChipsApi(Emu& e) {
    auto K = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("KERNEL", ord, name, ab, fn); };
    auto U = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("USER", ord, name, ab, fn); };
    auto M = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("MMSYSTEM", ord, name, ab, fn); };

    K(83, "_lcreat", 6, [](Emu& e, Args& a) {
        std::string name = e.str(a.l());
        a.w();  // attributes
        int h = g_vfs.open(name, 2, true, true);
        e.retw(h < 0 ? 0xffff : (uint16_t)h);
    });
    K(115, "OutputDebugString", 4, [](Emu& e, Args& a) { logf("debug: %s", e.str(a.l()).c_str()); });

    U(150, "LoadMenu", 6, [](Emu& e, Args& a) {
        uint16_t inst = a.w();
        uint32_t name = a.l();
        std::string n = (name >> 16) ? upper(e.str(name)) : "#" + std::to_string(name & 0xffff);
        int ri = findResource(e, n, "#4", inst);
        e.retw(ri < 0 ? 0 : menuLoad(resourceData(e, ri)));
    });
    U(102, "AdjustWindowRect", 10, [](Emu& e, Args& a) {
        uint32_t rp = a.l();
        uint32_t style = a.l();
        bool menu = a.w() != 0;
        Rect r((int16_t)e.rw(rp), (int16_t)e.rw(rp + 2), (int16_t)e.rw(rp + 4), (int16_t)e.rw(rp + 6));
        adjustRect(r, style, 0, menu);
        e.ww(rp, (uint16_t)r.l); e.ww(rp + 2, (uint16_t)r.t); e.ww(rp + 4, (uint16_t)r.r); e.ww(rp + 6, (uint16_t)r.b);
    });
    U(454, "AdjustWindowRectEx", 14, [](Emu& e, Args& a) {
        uint32_t rp = a.l();
        uint32_t style = a.l();
        bool menu = a.w() != 0;
        uint32_t ex = a.l();
        Rect r((int16_t)e.rw(rp), (int16_t)e.rw(rp + 2), (int16_t)e.rw(rp + 4), (int16_t)e.rw(rp + 6));
        adjustRect(r, style, ex, menu);
        e.ww(rp, (uint16_t)r.l); e.ww(rp + 2, (uint16_t)r.t); e.ww(rp + 4, (uint16_t)r.r); e.ww(rp + 6, (uint16_t)r.b);
    });
    U(127, "ValidateRect", 6, [](Emu& e, Args& a) {
        Wnd* w = wndGet(a.w());
        uint32_t rp = a.l();
        if (!w) return;
        if (!rp) { w->invalid = Region(); w->erase = false; return; }
        Rect r((int16_t)e.rw(rp), (int16_t)e.rw(rp + 2), (int16_t)e.rw(rp + 4), (int16_t)e.rw(rp + 6));
        w->invalid = w->invalid.subtract(r);
        if (w->invalid.empty()) w->erase = false;
    });
    U(176, "LoadString", 10, [](Emu& e, Args& a) {
        uint16_t inst = a.w(), id = a.w();
        uint32_t buf = a.l();
        int max = a.sw();
        int ri = findResource(e, "#" + std::to_string((id >> 4) + 1), "#6", inst);
        if (ri < 0 || max <= 0) { e.retw(0); return; }
        auto d = resourceData(e, ri);
        size_t p = 0;
        for (int i = 0; i < (id & 15) && p < d.size(); i++) p += 1 + d[p];
        if (p >= d.size()) { e.retw(0); return; }
        int len = std::min<int>(d[p], max - 1);
        if (p + 1 + len > d.size()) len = (int)(d.size() - p - 1);
        std::string s((const char*)&d[p + 1], (size_t)len);
        e.wstr(buf, s, (size_t)max);
        e.retw((uint16_t)len);
    });
    U(95, "GetDlgItemInt", 10, [](Emu& e, Args& a) {
        uint16_t dlg = a.w(), id = a.w();
        uint32_t trans = a.l();
        bool sign = a.w() != 0;
        Wnd* d = wndGet(dlg);
        std::string t;
        if (d)
            for (uint16_t c : d->children) {
                Wnd* cw = wndGet(c);
                if (cw && cw->id == id) {
                    char buf[256] = {};
                    uint32_t mark = e.scratchTop;
                    uint32_t sp = e.scratchAlloc(256);
                    sendMessage(c, WM_GETTEXT, 256, sp);
                    e.rdbuf(sp, buf, 255);
                    e.scratchRelease(mark);
                    t = buf;
                    break;
                }
            }
        // Windows: leading spaces allowed, then digits only (and a minus sign when signed)
        size_t i = 0;
        while (i < t.size() && t[i] == ' ') i++;
        bool neg = false;
        if (sign && i < t.size() && t[i] == '-') { neg = true; i++; }
        bool ok = i < t.size();
        long v = 0;
        for (; i < t.size() && ok; i++) {
            if (t[i] < '0' || t[i] > '9') { if (t[i] == ' ') { while (i < t.size() && t[i] == ' ') i++; ok = i == t.size(); } else ok = false; break; }
            v = v * 10 + (t[i] - '0');
            if (v > (sign ? 32767 : 65535)) ok = false;
        }
        if (neg) v = -v;
        if (trans) e.ww(trans, ok ? 1 : 0);
        e.retw(ok ? (uint16_t)v : 0);
    });
    U(483, "SystemParametersInfo", 10, [](Emu& e, Args& a) {
        uint16_t action = a.w(), param = a.w();
        uint32_t pv = a.l();
        a.w();
        (void)param;
        switch (action) {
            case 10: if (pv) e.ww(pv, (uint16_t)g_kbSpeed); e.retw(1); return;  // SPI_GETKEYBOARDSPEED
            case 11: g_kbSpeed = std::min<int>(param, 31); e.retw(1); return;     // SPI_SETKEYBOARDSPEED
            case 22: if (pv) e.ww(pv, (uint16_t)g_kbDelay); e.retw(1); return;  // SPI_GETKEYBOARDDELAY
            case 23: g_kbDelay = std::min<int>(param, 3); e.retw(1); return;      // SPI_SETKEYBOARDDELAY
            case 1: if (pv) e.ww(pv, 1); e.retw(1); return;    // SPI_GETBEEP
            case 5: if (pv) e.ww(pv, 3); e.retw(1); return;    // SPI_GETBORDER
            case 16: if (pv) e.ww(pv, 0); e.retw(1); return;   // SPI_GETSCREENSAVEACTIVE
            case 14: if (pv) e.ww(pv, 600); e.retw(1); return; // SPI_GETSCREENSAVETIMEOUT
            case 24: if (pv) e.ww(pv, 75); e.retw(1); return;  // SPI_ICONHORIZONTALSPACING
            case 25: if (pv) e.ww(pv, 0); e.retw(1); return;   // SPI_GETICONTITLEWRAP
        }
        logf("SystemParametersInfo(%d, %d) not handled", action, param);
        e.retw(1);
    });

    M(201, "midiOutGetNumDevs", 0, [](Emu& e, Args&) { e.retw(1); });
    M(401, "waveOutGetNumDevs", 0, [](Emu& e, Args&) { e.retw(1); });
    M(706, "mciGetErrorString", 10, [](Emu& e, Args& a) {
        uint32_t err = a.l();
        uint32_t buf = a.l();
        uint16_t n = a.w();
        std::string s;
        switch (err) {
            case 0: s = "The specified command was carried out."; break;
            case 263: s = "The specified device is not open or is not recognized by MCI."; break;
            case 275: s = "Cannot find the specified file. Make sure the path and filename are correct."; break;
            case 266: s = "The specified device is not open or is not recognized by MCI."; break;
            default: s = "An unknown problem occurred."; break;
        }
        if (buf && n) e.wstr(buf, s, n);
        e.retw(1);
    });
}

}  // namespace w16
