// Windows functions needed by Visual Basic 3 programs (VBRUN300.DLL and custom controls):
// module management, and stubs for anything still missing.
#include <algorithm>
#include <cstring>

#include "apitable.h"
#include "emu.h"
#include "vfs.h"
#include "win16.h"

namespace w16 {

static std::string baseModName(const std::string& s) {
    std::string n = s;
    size_t bs = n.find_last_of("\\/:");
    if (bs != std::string::npos) n = n.substr(bs + 1);
    n = n.substr(0, n.find('.'));
    return upper(n);
}

void registerModuleApi(Emu& e) {
    auto K = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("KERNEL", ord, name, ab, fn); };
    K(47, "GetModuleHandle", 4, [](Emu& e, Args& a) {
        uint32_t p = a.l();
        Module* m = (p >> 16) == 0 ? e.findModule((uint16_t)p) : e.moduleByName(baseModName(e.str(p)));
        if (!m && (p >> 16)) {
            // built-in modules are always "loaded"
            std::string n = baseModName(e.str(p));
            for (auto& b : e.builtinModules)
                if (b == n) { std::string err; m = e.loadModule(n, err); break; }
        }
        e.retw(m ? m->hModule : 0);
        e.cpu->setdx(m ? m->hInstance() : 0);
    });
    K(48, "GetModuleUsage", 2, [](Emu& e, Args& a) {
        Module* m = e.findModule(a.w());
        e.retw(m ? (uint16_t)(m->library ? m->refCount : m->usage) : 0);
    });
    K(49, "GetModuleFileName", 8, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        uint32_t buf = a.l();
        int16_t n = a.sw();
        Module* m = e.findModule(h);
        if (!m) m = e.mainModule;
        std::string p = m->builtin ? "C:\\WINDOWS\\SYSTEM\\" + m->name + ".EXE" : m->path;
        e.wstr(buf, p, (size_t)std::max<int16_t>(n, 0));
        e.retw((uint16_t)std::min<size_t>(p.size(), (size_t)std::max<int16_t>(n - 1, 0)));
    });
    K(95, "LoadLibrary", 4, [](Emu& e, Args& a) {
        std::string name = e.str(a.l());
        std::string err;
        std::string dir = e.mainModule ? e.mainModule->path.substr(0, e.mainModule->path.rfind('\\')) : "";
        // A plain module name refers to an already loaded module (or a built-in one) first.
        Module* m = nullptr;
        if (name.find('.') == std::string::npos && name.find('\\') == std::string::npos) {
            m = e.moduleByName(name);
            if (m) m->refCount++;
        }
        if (!m) m = e.loadModule(name, err, dir);
        if (!m) { logf("LoadLibrary(%s) failed: %s", name.c_str(), err.c_str()); e.retw(2); return; }
        if (!e.initModule(m)) { e.freeModule(m); e.retw(20); return; }
        logf("LoadLibrary(%s) -> %04X", name.c_str(), m->hInstance());
        e.retw(m->hInstance());
    });
    K(96, "FreeLibrary", 2, [](Emu& e, Args& a) { e.freeModule(e.findModule(a.w())); e.retw(0); });
    K(46, "FreeModule", 2, [](Emu& e, Args& a) { e.freeModule(e.findModule(a.w())); e.retw(1); });
    K(50, "GetProcAddress", 6, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        uint32_t p = a.l();
        Module* m = e.findModule(h);
        std::string name = (p >> 16) ? e.str(p) : "";
        uint32_t r = e.procAddress(m, name, (int)(p & 0xffff));
        if (!r) logf("GetProcAddress(%s, %s) failed", m ? m->name.c_str() : "?", name.empty() ? std::to_string(p & 0xffff).c_str() : name.c_str());
        e.retl(r);
    });
    K(93, "GetCodeHandle", 4, [](Emu& e, Args& a) { uint32_t p = a.l(); e.retw((uint16_t)(p >> 16)); });
}

// Functions without an implementation are registered from the signature table so that a call
// returns 0 instead of stopping the program; each one is logged the first few times.
void registerStubs(Emu& e) {
    for (int i = 0; i < g_apiSigCount; i++) {
        const ApiSig& s = g_apiSigs[i];
        if (e.apiIndex.count({s.module, s.ordinal})) continue;
        std::string label = std::string(s.module) + "." + s.name;
        auto count = std::make_shared<int>(0);
        e.registerApi(s.module, s.ordinal, s.name, s.argBytes, [label, count](Emu& e, Args&) {
            if ((*count)++ < 3) logf("STUB %s (from %s)", label.c_str(), e.cpu->where().c_str());
            e.retl(0);
        });
        e.apis[e.apiIndex[{s.module, s.ordinal}]].stub = true;
    }
}

void registerUser2(Emu& e);
void registerGdi2(Emu& e);
void registerKernel2(Emu& e);
void registerChipsApi(Emu& e);

void registerExtra(Emu& e) {
    registerModuleApi(e);
    registerUser2(e);
    registerKernel2(e);
    registerGdi2(e);
    registerChipsApi(e);
    registerStubs(e);
}

}  // namespace w16
