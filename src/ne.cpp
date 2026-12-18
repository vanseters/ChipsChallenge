// NE (Windows 3.x "New Executable") loader: programs, DLLs and VBX custom controls.
#include <algorithm>
#include <cstring>

#include "emu.h"
#include "vfs.h"

namespace w16 {

static uint16_t rw16(const std::vector<uint8_t>& d, size_t o) { return o + 1 < d.size() ? (uint16_t)(d[o] | (d[o + 1] << 8)) : 0; }
static uint32_t rd32(const std::vector<uint8_t>& d, size_t o) { return rw16(d, o) | ((uint32_t)rw16(d, o + 2) << 16); }

static std::string upperStr(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

// Constants exported by KERNEL.
static bool kernelConstant(int ord, uint16_t& value) {
    switch (ord) {
        case 113: value = 3; return true;        // __AHSHIFT
        case 114: value = 8; return true;        // __AHINCR
        case 178: value = 0x0425; return true;   // __WINFLAGS: PMODE|CPU386|ENHANCED|80x87
        case 173: value = 0xf000; return true;   // __ROMBIOS
        case 174: value = 0xa000; return true;   // __A000H
        case 181: value = 0xb000; return true;
        case 182: value = 0xb800; return true;
        case 183: value = 0x0000; return true;   // __0000H
        case 193: value = 0x0040; return true;   // __0040H
        case 194: value = 0xf000; return true;
        case 195: value = 0xc000; return true;
    }
    return false;
}

uint32_t Module::entryPoint(int ordinal) const {
    if (ordinal < 1 || ordinal > (int)entries.size()) return 0;
    auto e = entries[ordinal - 1];
    if (!e.first) return 0;
    if (e.first == 0xfe) return e.second;  // constant
    if (e.first >= segSel.size()) return 0;
    return segptr(segSel[e.first], e.second);
}

uint32_t Emu::entryPoint(int ordinal) const { return mainModule ? mainModule->entryPoint(ordinal) : 0; }

Module* Emu::findModule(uint16_t h) {
    if (!h) return nullptr;
    for (auto& m : modules)
        if (m->hModule == h || (m->dgroup && (m->dgroup | 7) == (h | 7))) return m.get();
    return moduleOfSelector(h);
}

Module* Emu::moduleByName(const std::string& name) {
    std::string n = upperStr(name);
    for (auto& m : modules)
        if (m->name == n && m->refCount > 0) return m.get();
    return nullptr;
}

Module* Emu::moduleOfSelector(uint16_t sel) {
    if (!sel) return nullptr;
    for (auto& m : modules)
        for (size_t i = 1; i < m->segSel.size(); i++)
            if ((m->segSel[i] | 7) == (sel | 7)) return m.get();
    return nullptr;
}

int Emu::apiByName(const std::string& mod, const std::string& name) {
    std::string n = upperStr(name);
    for (auto& a : apis)
        if (mod == a.module && upperStr(a.name) == n) return a.ordinal;
    return -1;
}

uint32_t Emu::procAddress(Module* m, const std::string& name, int ordinal) {
    if (!m) return 0;
    if (m->builtin) {
        int ord = name.empty() ? ordinal : apiByName(m->name, name);
        if (ord < 0) return 0;
        uint16_t cv;
        if (m->name == "KERNEL" && kernelConstant(ord, cv)) return cv;
        if (apiIndex.find({m->name, ord}) == apiIndex.end()) {
            logf("GetProcAddress: %s.%d (%s) is not implemented", m->name.c_str(), ord, name.c_str());
            return 0;
        }
        return segptr(thunkSel, thunkFor(m->name, ord));
    }
    int ord = ordinal;
    if (!name.empty()) {
        auto it = m->exportNames.find(upperStr(name));
        if (it == m->exportNames.end()) return 0;
        ord = it->second;
    }
    return m->entryPoint(ord);
}

// Parses an NE image into a new module: segments, entry table, names and resources. Imports and
// relocations are resolved afterwards by the caller.
static bool parseImage(Emu& e, Module& m, std::string& err) {
    const auto& d = m.image;
    if (d.size() < 0x40 || d[0] != 'M' || d[1] != 'Z') { err = "not an executable"; return false; }
    uint32_t ne = rd32(d, 0x3c);
    if (ne + 0x40 > d.size() || d[ne] != 'N' || d[ne + 1] != 'E') { err = "not a Windows executable"; return false; }
    auto H = [&](int o) { return rw16(d, ne + o); };
    uint16_t flags = H(0x0c);
    m.library = flags & 0x8000;
    int nseg = H(0x1c);
    uint32_t segtab = ne + H(0x22), restab = ne + H(0x24), resnames = ne + H(0x26);
    uint32_t enttab = ne + H(0x04);
    uint32_t nonres = rd32(d, ne + 0x2c);
    int nonresLen = H(0x20);
    int shift = H(0x32);
    m.autodata = (flags & 3) ? H(0x0e) : 0;
    m.heapSize = H(0x10);
    m.stackSize = H(0x12);

    // names: the first resident name is the module name
    // The first entry of each table is the module name (resident) or the description (non-resident).
    auto readNames = [&](uint32_t p, uint32_t end, bool resident) {
        bool first = true;
        while (p < end && p < d.size() && d[p]) {
            int n = d[p];
            std::string nm((const char*)&d[p + 1], n);
            uint16_t ord = rw16(d, p + 1 + n);
            if (first) { if (resident) m.name = upperStr(nm); first = false; }
            else m.exportNames[upperStr(nm)] = ord;
            p += 3 + n;
        }
    };
    readNames(resnames, (uint32_t)d.size(), true);
    if (nonres) readNames(nonres, nonres + nonresLen, false);

    m.segSel.assign(nseg + 1, 0);
    m.segFlags.assign(nseg + 1, 0);
    for (int i = 1; i <= nseg; i++) {
        uint32_t o = segtab + 8 * (i - 1);
        uint32_t off = (uint32_t)rw16(d, o) << shift;
        uint32_t len = rw16(d, o + 2);
        uint16_t sflags = rw16(d, o + 4);
        uint32_t minalloc = rw16(d, o + 6);
        if (len == 0 && off != 0) len = 0x10000;
        if (minalloc == 0) minalloc = 0x10000;
        bool code = !(sflags & 1);
        uint32_t size = std::max(minalloc, len);
        if (i == m.autodata) size = 0x10000;  // DGROUP gets a full 64K (local heap and, for programs, the stack)
        uint16_t sel = e.globalAlloc(0x40, size, code);
        if (!sel) { err = "out of memory"; return false; }
        e.global(sel)->owner = 0;  // module memory is not owned by a task
        m.segSel[i] = sel;
        m.segFlags[i] = sflags;
        if (off && len && off + len <= d.size()) memcpy(e.mem->ptr(e.global(sel)->base), &d[off], std::min<uint32_t>(len, size));
    }
    m.dgroup = m.autodata ? m.segSel[m.autodata] : 0;

    // entry table
    uint32_t p = enttab;
    while (p < d.size()) {
        int cnt = d[p];
        if (!cnt) break;
        int ind = d[p + 1];
        p += 2;
        for (int i = 0; i < cnt; i++) {
            if (ind == 0) { m.entries.push_back({0, 0}); m.entryFlags.push_back(0); }
            else if (ind == 0xff) { m.entries.push_back({d[p + 3], rw16(d, p + 4)}); m.entryFlags.push_back(d[p]); p += 6; }
            else { m.entries.push_back({(uint8_t)ind, rw16(d, p + 1)}); m.entryFlags.push_back(d[p]); p += 3; }
        }
    }

    // resources
    if (H(0x24) != H(0x26)) {
        uint32_t rp = restab;
        int rshift = rw16(d, rp);
        rp += 2;
        while (rp + 8 <= d.size()) {
            uint16_t t = rw16(d, rp);
            if (!t) break;
            int cnt = rw16(d, rp + 2);
            rp += 8;
            for (int k = 0; k < cnt; k++) {
                Resource r;
                if (t & 0x8000) r.typeId = t & 0x7fff;
                else r.typeName = std::string((const char*)&d[restab + t + 1], d[restab + t]);
                r.fileOff = (uint32_t)rw16(d, rp) << rshift;
                r.size = (uint32_t)rw16(d, rp + 2) << rshift;
                uint16_t id = rw16(d, rp + 6);
                if (id & 0x8000) r.id = id & 0x7fff;
                else r.name = std::string((const char*)&d[restab + id + 1], d[restab + id]);
                m.resources.push_back(r);
                rp += 12;
            }
        }
    }
    m.entryCs = H(0x16);
    m.entryIp = H(0x14);
    m.entrySs = H(0x1a);
    m.entrySp = H(0x18);
    return true;
}

// Resolves imports (loading dependent DLLs) and applies the segment relocations.
static bool relocate(Emu& e, Module& m, std::string& err, const std::string& dir) {
    const auto& d = m.image;
    uint32_t ne = rd32(d, 0x3c);
    auto H = [&](int o) { return rw16(d, ne + o); };
    int nmod = H(0x1e), nseg = H(0x1c), shift = H(0x32);
    uint32_t segtab = ne + H(0x22), modtab = ne + H(0x28), impn = ne + H(0x2a);
    std::vector<std::string> mods;
    std::vector<Module*> modPtr;
    for (int i = 0; i < nmod; i++) {
        uint32_t o = impn + rw16(d, modtab + 2 * i);
        std::string name = upperStr(std::string((const char*)&d[o + 1], d[o]));
        mods.push_back(name);
        Module* dep = nullptr;
        if (std::find(e.builtinModules.begin(), e.builtinModules.end(), name) == e.builtinModules.end()) {
            dep = e.loadModule(name, err, dir);
            if (!dep) { err = m.name + " needs " + name + ": " + err; return false; }
        }
        modPtr.push_back(dep);
    }

    for (int i = 1; i <= nseg; i++) {
        uint32_t o = segtab + 8 * (i - 1);
        uint32_t off = (uint32_t)rw16(d, o) << shift;
        uint32_t len = rw16(d, o + 2);
        uint16_t sflags = rw16(d, o + 4);
        if (len == 0 && off) len = 0x10000;
        if (!(sflags & 0x100) || !off) continue;
        uint32_t r = off + len;
        int n = rw16(d, r);
        uint32_t segBase = e.global(m.segSel[i])->base;
        for (int j = 0; j < n; j++) {
            uint32_t rp = r + 2 + 8 * j;
            uint8_t stype = d[rp], rflags = d[rp + 1];
            uint16_t at0 = rw16(d, rp + 2), t1 = rw16(d, rp + 4), t2 = rw16(d, rp + 6);
            bool additive = rflags & 4;
            int ttype = rflags & 3;
            if (ttype == 3) continue;  // OSFIXUP (FP emulator) - interpreted natively
            uint16_t tsel = 0, toff = 0;
            bool isConst = false;
            if (ttype == 0) {
                if ((t1 & 0xff) == 0xff) {
                    uint32_t ep = m.entryPoint(t2);
                    if (t2 >= 1 && t2 <= (int)m.entries.size() && m.entries[t2 - 1].first == 0xfe) isConst = true;
                    tsel = (uint16_t)(ep >> 16);
                    toff = (uint16_t)ep;
                    if (isConst) tsel = toff;
                } else {
                    tsel = m.segSel[t1 & 0xff];
                    toff = t2;
                }
            } else {
                const std::string& mod = mods[t1 - 1];
                Module* dep = modPtr[t1 - 1];
                std::string nm;
                int ord = 0;
                if (ttype == 1) ord = t2;
                else {
                    uint32_t no = impn + t2;
                    nm = std::string((const char*)&d[no + 1], d[no]);
                }
                if (dep) {
                    if (!nm.empty()) {
                        auto it = dep->exportNames.find(upperStr(nm));
                        ord = it == dep->exportNames.end() ? 0 : it->second;
                    }
                    if (ord >= 1 && ord <= (int)dep->entries.size() && dep->entries[ord - 1].first == 0xfe) {
                        isConst = true;
                        tsel = toff = dep->entries[ord - 1].second;
                    } else {
                        uint32_t ep = dep->entryPoint(ord);
                        if (!ep) logf("%s: import %s.%d (%s) not found", m.name.c_str(), mod.c_str(), ord, nm.c_str());
                        tsel = (uint16_t)(ep >> 16);
                        toff = (uint16_t)ep;
                    }
                } else {
                    if (!nm.empty()) {
                        ord = e.apiByName(mod, nm);
                        if (ord < 0) { logf("import by name %s.%s not supported", mod.c_str(), nm.c_str()); ord = 0; }
                    }
                    uint16_t cv;
                    if (mod == "KERNEL" && kernelConstant(ord, cv)) {
                        isConst = true;
                        tsel = toff = cv;
                    } else {
                        tsel = e.thunkSel;
                        toff = e.thunkFor(mod, ord);
                    }
                }
            }
            auto apply = [&](uint32_t at, uint16_t cur) {
                uint8_t* p = e.mem->ptr(segBase + at);
                auto put16 = [&](uint32_t o2, uint16_t v) { p[o2] = (uint8_t)v; p[o2 + 1] = (uint8_t)(v >> 8); };
                switch (stype & 0x7f) {
                    case 0: p[0] = (uint8_t)(additive ? p[0] + toff : toff); break;
                    case 2: put16(0, additive ? (uint16_t)(cur + tsel) : tsel); break;
                    case 3:
                        if (isConst) { put16(0, toff); break; }
                        put16(0, additive ? (uint16_t)(cur + toff) : toff);
                        put16(2, tsel);
                        break;
                    case 5: put16(0, additive ? (uint16_t)(cur + toff) : toff); break;
                    default: logf("unsupported reloc source type %d", stype); break;
                }
            };
            if (additive) {
                uint16_t cur = (uint16_t)(e.mem->ptr(segBase + at0)[0] | (e.mem->ptr(segBase + at0)[1] << 8));
                apply(at0, cur);
            } else {
                uint32_t at = at0;
                int guard = 0;
                while (at < 0x10000 && guard++ < 0x10000) {
                    uint8_t* p = e.mem->ptr(segBase + at);
                    uint16_t next = (uint16_t)(p[0] | (p[1] << 8));
                    apply(at, 0);
                    if (next == 0xffff) break;
                    at = next;
                }
            }
        }
    }

    // Like Windows, patch the prologs of exported library functions to load their own DGROUP.
    if (m.library && m.dgroup) {
        for (size_t i = 0; i < m.entries.size(); i++) {
            auto en = m.entries[i];
            if (!en.first || en.first == 0xfe || !(m.entryFlags[i] & 1)) continue;
            uint8_t* p = e.mem->ptr(e.global(m.segSel[en.first])->base + en.second);
            if ((p[0] == 0x1e && p[1] == 0x58 && p[2] == 0x90) || (p[0] == 0x8c && p[1] == 0xd8 && p[2] == 0x90)) {
                p[0] = 0xb8;
                p[1] = (uint8_t)m.dgroup;
                p[2] = (uint8_t)(m.dgroup >> 8);
            }
        }
    }
    return true;
}

Module* Emu::loadModule(const std::string& nameOrPath, std::string& err, const std::string& fromDir) {
    std::string base = nameOrPath;
    size_t bs = base.find_last_of("\\/:");
    std::string file = bs == std::string::npos ? base : base.substr(bs + 1);
    std::string modName = upperStr(file.substr(0, file.find('.')));
    // already loaded?
    if (Module* m = moduleByName(modName)) {
        if (!m->builtin || bs == std::string::npos) { m->refCount++; return m; }
    }
    for (auto& b : builtinModules)
        if (b == modName && bs == std::string::npos) {
            auto mp = std::make_unique<Module>();
            mp->name = modName;
            mp->builtin = true;
            mp->library = true;
            mp->refCount = 1;
            mp->hModule = globalAlloc(0x40, 0x40);
            modules.push_back(std::move(mp));
            return modules.back().get();
        }
    std::string path = searchModuleFile ? searchModuleFile(nameOrPath, fromDir) : "";
    if (path.empty()) { err = "file " + nameOrPath + " not found"; return nullptr; }
    int fh = g_vfs.open(path, 0, false, false);
    if (fh < 0) { err = "cannot open " + path; return nullptr; }
    std::vector<uint8_t> img;
    {
        Vfs::File* f = g_vfs.get(fh);
        fseek(f->f, 0, SEEK_END);
        long sz = ftell(f->f);
        fseek(f->f, 0, SEEK_SET);
        img.resize((size_t)std::max(sz, 0L));
        size_t got = fread(img.data(), 1, img.size(), f->f);
        img.resize(got);
        g_vfs.close(fh);
    }
    auto mp = std::make_unique<Module>();
    Module* m = mp.get();
    m->image = std::move(img);
    m->path = g_vfs.absolute(path);
    if (!parseImage(*this, *m, err)) return nullptr;
    if (Module* other = moduleByName(m->name)) {  // loaded under another file name
        other->refCount++;
        return other;
    }
    m->hModule = globalAlloc(0x40, 0x40);
    global(m->hModule)->owner = 0;
    m->refCount = 1;
    modules.push_back(std::move(mp));
    std::string dir = m->path.substr(0, m->path.rfind('\\'));
    if (!relocate(*this, *m, err, dir)) {
        m->refCount = 0;
        return nullptr;
    }
    logf("loaded %s (%s): %zu segments, DGROUP %04X, hModule %04X, %zu resources", m->name.c_str(), m->path.c_str(),
         m->segSel.size() - 1, m->dgroup, m->hModule, m->resources.size());
    return m;
}

// Runs a DLL's initialization routine (LibEntry) on the current stack.
bool Emu::initModule(Module* m) {
    if (!m || m->builtin || m->initialized || !m->library) return true;
    m->initialized = true;
    if (!m->entryCs) return true;
    CPU& c = *cpu;
    uint32_t save[8];
    memcpy(save, c.r, sizeof save);
    cpu::SegReg segs[6];
    memcpy(segs, c.s, sizeof segs);
    uint32_t saveEip = c.eip, saveFlags = c.flags;
    c.setw(cpu::EDI, m->hInstance());
    c.setw(cpu::ECX, m->heapSize);
    c.setw(cpu::ESI, 0);
    c.loadSeg(cpu::ES, 0);
    c.loadSeg(cpu::DS, m->dgroup ? m->dgroup : 0);
    c.callFar(m->segSel[m->entryCs], m->entryIp);
    uint16_t ok = c.ax();
    memcpy(c.r, save, sizeof save);
    for (int i = 0; i < 6; i++) c.loadSeg(i, segs[i].sel);
    c.eip = saveEip;
    c.flags = saveFlags;
    logf("initialized %s -> %d", m->name.c_str(), ok);
    return ok != 0;
}

void Emu::freeModule(Module* m) {
    if (!m || m->refCount <= 0) return;
    if (--m->refCount > 0) return;
    // Code may still be referenced (window procedures, hooks); keep the memory and just forget the name.
    logf("unloaded %s", m->name.c_str());
}

bool Emu::loadNE(const std::vector<uint8_t>& image, const std::string& dosPath) {
    (void)image;
    std::string err;
    Module* m = loadModule(dosPath, err);
    if (!m) { logf("cannot load %s: %s", dosPath.c_str(), err.c_str()); return false; }
    Task* t = createTask(m, "", 1);
    enterTask(t);
    exe = m->image;
    segSel = m->segSel;
    entries = m->entries;
    resources = m->resources;
    loadCpu(t->ctx);
    // initialize the libraries in load order (dependencies first), on the program's stack
    for (auto& mod : modules)
        if (mod.get() != m && mod->library && !mod->builtin && !initModule(mod.get())) {
            logf("%s failed to initialize", mod->name.c_str());
            return false;
        }
    loadCpu(t->ctx);
    logf("started %s: entry %04X:%04X, SS:SP %04X:%04X, %zu thunks", m->name.c_str(), cpu->s[cpu::CS].sel, cpu->eip,
         cpu->s[cpu::SS].sel, cpu->sp(), thunkApi.size());
    return true;
}

}  // namespace w16
