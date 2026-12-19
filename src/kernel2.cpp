// More Windows 3.1 KERNEL functions: local heaps (Chip's Challenge and WEP4UTIL.DLL use LocalAlloc etc.),
// selectors, tasks, profiles, resources by file, directories.
#include <algorithm>
#include <cstring>
#include <filesystem>

#include "emu.h"
#include "host.h"
#include "vfs.h"
#include "win16.h"

namespace fs = std::filesystem;

namespace w16 {

std::string profilePath(const std::string& file);
int findResource(Emu& e, const std::string& name, const std::string& type, uint16_t hInst);
uint32_t resourceSize(Emu& e, int ref);

// ---------------------------------------------------------------------------
// Local heaps. Each heap lives inside a segment; blocks are tracked natively. Fixed blocks are
// addressed by their offset; moveable blocks by a handle that points at a 4-byte entry inside the
// heap whose first word is the block's current offset (as in Windows, so code may dereference it).
struct LocalHeap {
    uint32_t start = 0, end = 0;           // [start, end)
    std::map<uint32_t, uint32_t> used;     // offset -> size
    std::map<uint32_t, uint32_t> freeList; // offset -> size
    std::map<uint16_t, uint16_t> handles;  // handle entry offset -> block offset (moveable)
    std::map<uint16_t, uint16_t> flags;    // block offset -> allocation flags
};
static std::map<uint16_t, LocalHeap> g_heaps;  // keyed by selector | 7

static uint16_t heapKey(uint16_t sel) { return (uint16_t)(sel | 7); }

static void heapAddFree(LocalHeap& h, uint32_t off, uint32_t size) {
    auto nx = h.freeList.lower_bound(off);
    if (nx != h.freeList.end() && nx->first == off + size) { size += nx->second; h.freeList.erase(nx); }
    auto pv = h.freeList.lower_bound(off);
    if (pv != h.freeList.begin()) {
        --pv;
        if (pv->first + pv->second == off) { pv->second += size; return; }
    }
    h.freeList[off] = size;
}

static bool localInit(Emu& e, uint16_t sel, uint32_t start, uint32_t end) {
    const cpu::Desc* d = e.mem->desc(sel);
    if (!d) return false;
    uint32_t segSize = d->limit + 1;
    if (start == 0) {  // the heap occupies the end of the segment
        uint32_t size = end;
        end = segSize;
        start = size < segSize ? segSize - size : 16;
    }
    if (end > segSize) end = segSize;
    if (end > 0x10000) end = 0x10000;
    start = (start + 3) & ~3u;
    if (start + 16 > end) return false;
    LocalHeap h;
    h.start = start;
    h.end = end;
    h.freeList[start] = end - start;
    g_heaps[heapKey(sel)] = h;
    // DS:6 holds the local heap pointer in a Windows data segment; code tests it for non-zero.
    e.ww(segptr(sel, 6), (uint16_t)start);
    return true;
}

LocalHeap* heapFor(Emu& e, uint16_t sel) {
    auto it = g_heaps.find(heapKey(sel));
    if (it != g_heaps.end()) return &it->second;
    // A program's DGROUP gets its heap from InitTask; create one lazily above the stack.
    for (auto& m : e.modules)
        if (m->dgroup && heapKey(m->dgroup) == heapKey(sel)) {
            uint32_t start = m->library ? 0x100 : 0x8000;
            const cpu::Desc* d = e.mem->desc(sel);
            if (d && d->limit + 1 > start + 0x100 && localInit(e, sel, start, d->limit + 1)) return &g_heaps[heapKey(sel)];
        }
    return nullptr;
}

// Grows the heap's segment (up to 64K) so that at least `need` more bytes are free at its end.
static bool heapGrow(Emu& e, uint16_t sel, LocalHeap& h, uint32_t need) {
    GlobalBlock* b = e.global(sel);
    if (!b || h.end >= 0x10000) return false;
    uint32_t newEnd = std::min<uint32_t>(0x10000, std::max<uint32_t>(h.end + need + 0x400, h.end * 3 / 2));
    if (!e.globalReAlloc(b->sel, newEnd, 0x40)) return false;
    heapAddFree(h, h.end, newEnd - h.end);
    h.end = newEnd;
    return true;
}

static uint32_t heapAllocRaw(Emu& e, uint16_t sel, LocalHeap& h, uint32_t size, bool zero) {
    size = std::max<uint32_t>((size + 3) & ~3u, 4);
    for (int attempt = 0; attempt < 2; attempt++) {
        for (auto it = h.freeList.begin(); it != h.freeList.end(); ++it) {
            if (it->second < size) continue;
            uint32_t off = it->first, avail = it->second;
            h.freeList.erase(it);
            if (avail - size >= 8) h.freeList[off + size] = avail - size;
            else size = avail;
            h.used[off] = size;
            if (zero) for (uint32_t i = 0; i < size; i++) e.wb(segptr(sel, (uint16_t)(off + i)), 0);
            return off;
        }
        if (!heapGrow(e, sel, h, size)) break;
    }
    return 0;
}

static void heapFreeRaw(LocalHeap& h, uint32_t off) {
    auto it = h.used.find(off);
    if (it == h.used.end()) return;
    uint32_t size = it->second;
    h.used.erase(it);
    h.flags.erase((uint16_t)off);
    heapAddFree(h, off, size);
}

static uint16_t curDS(Emu& e) { return e.cpu->s[cpu::DS].sel; }

static uint16_t localAlloc(Emu& e, uint16_t sel, uint16_t flags, uint32_t size) {
    LocalHeap* h = heapFor(e, sel);
    if (!h) { logf("LocalAlloc: no heap in %04X (at %s)", sel, e.cpu->where().c_str()); return 0; }
    uint32_t off = heapAllocRaw(e, sel, *h, size ? size : 4, flags & 0x40);
    if (!off) { logf("LocalAlloc: heap %04X full (%u bytes)", sel, size); return 0; }
    if (flags & 0x02) {  // LMEM_MOVEABLE
        uint32_t ent = heapAllocRaw(e, sel, *h, 4, false);
        if (!ent) { heapFreeRaw(*h, off); return 0; }
        h->handles[(uint16_t)ent] = (uint16_t)off;
        e.ww(segptr(sel, (uint16_t)ent), (uint16_t)off);
        e.ww(segptr(sel, (uint16_t)(ent + 2)), 0);
        h->flags[(uint16_t)off] = flags;
        return (uint16_t)ent;
    }
    h->flags[(uint16_t)off] = flags;
    return (uint16_t)off;
}

// Resolves a local handle to the block offset (0 if invalid).
static uint16_t localDeref(LocalHeap* h, uint16_t hnd) {
    if (!h) return 0;
    auto it = h->handles.find(hnd);
    if (it != h->handles.end()) return it->second;
    return h->used.count(hnd) ? hnd : 0;
}

void registerKernel2(Emu& e) {
    auto K = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("KERNEL", ord, name, ab, fn); };

    // ---- local heap
    K(4, "LocalInit", 6, [](Emu& e, Args& a) {
        uint16_t seg = a.w(), start = a.w(), end = a.w();
        if (!seg) seg = curDS(e);
        e.retw(localInit(e, seg, start, end ? end : 0x10000) ? 1 : 0);
    });
    K(5, "LocalAlloc", 4, [](Emu& e, Args& a) {
        uint16_t f = a.w(), n = a.w();
        e.retw(localAlloc(e, curDS(e), f, n));
    });
    K(6, "LocalReAlloc", 6, [](Emu& e, Args& a) {
        uint16_t hnd = a.w(), n = a.w(), f = a.w();
        uint16_t sel = curDS(e);
        LocalHeap* h = heapFor(e, sel);
        uint16_t off = localDeref(h, hnd);
        if (!off) { e.retw(0); return; }
        if (f & 0x80) { e.retw(hnd); return; }  // LMEM_MODIFY
        uint32_t old = h->used[off];
        uint32_t want = std::max<uint32_t>((n + 3u) & ~3u, 4);
        bool moveable = h->handles.count(hnd);
        if (want <= old) {
            if (old - want >= 8) {
                h->used[off] = want;
                heapAddFree(*h, off + want, old - want);
            }
            e.retw(hnd);
            return;
        }
        // grow in place if the following block is free
        auto nx = h->freeList.find(off + old);
        if (nx != h->freeList.end() && old + nx->second >= want) {
            uint32_t avail = nx->second;
            h->freeList.erase(nx);
            uint32_t extra = want - old;
            if (avail - extra >= 8) h->freeList[off + want] = avail - extra;
            else want = old + avail;
            if (f & 0x40) for (uint32_t i = old; i < want; i++) e.wb(segptr(sel, (uint16_t)(off + i)), 0);
            h->used[off] = want;
            e.retw(hnd);
            return;
        }
        if (!moveable && !(f & 0x02)) { e.retw(0); return; }
        uint32_t no = heapAllocRaw(e, sel, *h, want, false);
        if (!no) { e.retw(0); return; }
        h = heapFor(e, sel);  // the heap may have grown
        std::vector<uint8_t> tmp(old);
        e.rdbuf(segptr(sel, off), tmp.data(), old);
        e.wrbuf(segptr(sel, (uint16_t)no), tmp.data(), old);
        if (f & 0x40) for (uint32_t i = old; i < h->used[no]; i++) e.wb(segptr(sel, (uint16_t)(no + i)), 0);
        uint16_t fl = h->flags[off];
        heapFreeRaw(*h, off);
        h->flags[(uint16_t)no] = fl;
        if (moveable) {
            h->handles[hnd] = (uint16_t)no;
            e.ww(segptr(sel, hnd), (uint16_t)no);
            e.retw(hnd);
        } else {
            e.retw((uint16_t)no);
        }
    });
    K(7, "LocalFree", 2, [](Emu& e, Args& a) {
        uint16_t hnd = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        uint16_t off = localDeref(h, hnd);
        if (!off) { e.retw(hnd); return; }
        heapFreeRaw(*h, off);
        auto it = h->handles.find(hnd);
        if (it != h->handles.end()) { h->handles.erase(it); heapFreeRaw(*h, hnd); }
        e.retw(0);
    });
    K(8, "LocalLock", 2, [](Emu& e, Args& a) {
        uint16_t hnd = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        uint16_t off = localDeref(h, hnd);
        if (off && h->handles.count(hnd)) {
            uint32_t ent = segptr(curDS(e), (uint16_t)(hnd + 2));
            e.ww(ent, (uint16_t)(e.rw(ent) + 1));
        }
        e.retw(off);
    });
    K(9, "LocalUnlock", 2, [](Emu& e, Args& a) {
        uint16_t hnd = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        if (h && h->handles.count(hnd)) {
            uint32_t ent = segptr(curDS(e), (uint16_t)(hnd + 2));
            uint16_t c = e.rw(ent);
            if (c) e.ww(ent, (uint16_t)(c - 1));
            e.retw(c > 1);
            return;
        }
        e.retw(0);
    });
    K(10, "LocalSize", 2, [](Emu& e, Args& a) {
        uint16_t hnd = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        uint16_t off = localDeref(h, hnd);
        e.retw(off ? (uint16_t)h->used[off] : 0);
    });
    K(11, "LocalHandle", 2, [](Emu& e, Args& a) {
        uint16_t p = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        if (h) for (auto& kv : h->handles) if (kv.second == p) { e.retw(kv.first); return; }
        e.retw(p);
    });
    K(12, "LocalFlags", 2, [](Emu& e, Args& a) {
        uint16_t hnd = a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        if (h && h->handles.count(hnd)) { e.retw(e.rw(segptr(curDS(e), (uint16_t)(hnd + 2))) & 0xff); return; }
        e.retw(0);
    });
    K(13, "LocalCompact", 2, [](Emu& e, Args& a) {
        a.w();
        LocalHeap* h = heapFor(e, curDS(e));
        uint32_t best = 0;
        if (h) for (auto& kv : h->freeList) best = std::max(best, kv.second);
        e.retw((uint16_t)std::min<uint32_t>(best, 0xffff));
    });
    K(161, "LocalCountFree", 0, [](Emu& e, Args&) {
        LocalHeap* h = heapFor(e, curDS(e));
        uint32_t t = 0;
        if (h) for (auto& kv : h->freeList) t += kv.second;
        e.retw((uint16_t)std::min<uint32_t>(t, 0xffff));
    });
    K(162, "LocalHeapSize", 0, [](Emu& e, Args&) {
        LocalHeap* h = heapFor(e, curDS(e));
        e.retw(h ? (uint16_t)(h->end - h->start) : 0);
    });
    K(14, "LocalNotify", 4, [](Emu& e, Args& a) { a.l(); e.retl(0); });

    // ---- global memory and selectors
    K(21, "GlobalHandle", 2, [](Emu& e, Args& a) {
        uint16_t sel = a.w();
        for (auto& kv : e.globals) {
            const GlobalBlock& b = kv.second;
            if ((sel >> 3) >= (b.sel >> 3) && (sel >> 3) < (b.sel >> 3) + std::max(1, b.nsel)) {
                e.retl(((uint32_t)b.sel << 16) | b.sel);
                return;
            }
        }
        // code and data segments of modules are global blocks too; anything else is unknown
        e.retl(0);
    });
    K(24, "UnlockSegment", 2, [](Emu& e, Args& a) { a.w(); e.retw(0); });
    K(26, "GlobalFreeAll", 2, [](Emu& e, Args& a) { a.w(); e.retw(0); });
    K(197, "GlobalFix", 2, [](Emu& e, Args& a) { a.w(); e.retw(0); });
    K(198, "GlobalUnfix", 2, [](Emu& e, Args& a) { a.w(); e.retw(1); });
    K(191, "GlobalPageLock", 2, [](Emu& e, Args& a) { a.w(); e.retw(1); });
    K(192, "GlobalPageUnlock", 2, [](Emu& e, Args& a) { a.w(); e.retw(0); });
    K(169, "GetFreeSpace", 2, [](Emu& e, Args& a) { a.w(); e.retl(16u << 20); });
    K(199, "SetHandleCount", 2, [](Emu& e, Args& a) { e.retw(a.w()); });
    K(175, "AllocSelector", 2, [](Emu& e, Args& a) {
        uint16_t src = a.w();
        uint16_t sel = e.allocSelectors(1);
        if (sel && src) {
            const cpu::Desc* d = e.mem->desc(src);
            if (d) e.setSelector(sel, d->base, d->limit, d->code);
        }
        e.retw(sel);
    });
    K(176, "FreeSelector", 2, [](Emu& e, Args& a) { e.freeSelector(a.w()); e.retw(0); });
    K(171, "AllocDStoCSAlias", 2, [](Emu& e, Args& a) {
        uint16_t src = a.w();
        const cpu::Desc* d = e.mem->desc(src);
        uint16_t sel = e.allocSelectors(1);
        if (sel && d) e.setSelector(sel, d->base, d->limit, true);
        e.retw(sel);
    });
    K(170, "AllocCStoDSAlias", 2, [](Emu& e, Args& a) {
        uint16_t src = a.w();
        const cpu::Desc* d = e.mem->desc(src);
        uint16_t sel = e.allocSelectors(1);
        if (sel && d) e.setSelector(sel, d->base, d->limit, false);
        e.retw(sel);
    });
    K(177, "PrestoChangoSelector", 4, [](Emu& e, Args& a) {
        uint16_t src = a.w(), dst = a.w();
        const cpu::Desc* d = e.mem->desc(src);
        if (d) e.setSelector(dst, d->base, d->limit, !d->code);
        e.retw(dst);
    });
    K(186, "GetSelectorBase", 2, [](Emu& e, Args& a) {
        const cpu::Desc* d = e.mem->desc(a.w());
        e.retl(d ? d->base : 0);
    });
    K(187, "SetSelectorBase", 6, [](Emu& e, Args& a) {
        uint16_t sel = a.w();
        uint32_t base = a.l();
        const cpu::Desc* d = e.mem->desc(sel);
        e.setSelector(sel, base, d ? d->limit : 0xffff, d ? d->code : false);
        e.retw(sel);
    });
    K(188, "GetSelectorLimit", 2, [](Emu& e, Args& a) {
        const cpu::Desc* d = e.mem->desc(a.w());
        e.retl(d ? d->limit : 0);
    });
    K(189, "SetSelectorLimit", 6, [](Emu& e, Args& a) {
        uint16_t sel = a.w();
        uint32_t lim = a.l();
        const cpu::Desc* d = e.mem->desc(sel);
        if (d) e.setSelector(sel, d->base, lim, d->code);
        e.retw(0);
    });
    K(184, "GlobalDOSAlloc", 4, [](Emu& e, Args& a) {
        uint32_t n = a.l();
        uint16_t sel = e.globalAlloc(0x40, n);
        e.retl(((uint32_t)sel << 16) | sel);
    });
    K(185, "GlobalDOSFree", 2, [](Emu& e, Args& a) { uint16_t s = a.w(); e.globalFree(s); e.retw(0); });

    // ---- tasks (a single task until multitasking is added)
    K(36, "GetCurrentTask", 0, [](Emu& e, Args&) {
        uint16_t t = e.current ? e.current->hTask : 0;
        e.retw(t);
        e.cpu->setdx(e.tasks.empty() ? 0 : e.tasks.front()->hTask);  // head of the task list
    });
    K(320, "IsTask", 2, [](Emu& e, Args& a) { e.retw(e.taskByHandle(a.w()) ? 1 : 0); });
    K(166, "WinExec", 6, [](Emu& e, Args& a) {
        std::string cmd = e.str(a.l());
        uint16_t show = a.w();
        size_t sp = cmd.find(' ');
        std::string prog = cmd.substr(0, sp), tail = sp == std::string::npos ? "" : cmd.substr(sp + 1);
        if (prog.find('.') == std::string::npos) prog += ".EXE";
        std::string err;
        Module* m = e.loadModule(prog, err, "");
        if (!m || m->library) { logf("WinExec(%s) failed: %s", cmd.c_str(), err.c_str()); e.retw(2); return; }
        for (auto& mod : e.modules)
            if (mod->library && !mod->builtin && !mod->initialized) e.initModule(mod.get());
        Task* t = e.createTask(m, tail, show);
        logf("WinExec(%s) -> %04X", cmd.c_str(), m->hInstance());
        (void)t;
        e.retw(m->hInstance());
    });
    K(37, "GetCurrentPDB", 0, [](Emu& e, Args&) { e.retw(e.pspSel); e.cpu->setdx(0); });
    K(132, "GetWinFlags", 0, [](Emu& e, Args&) { e.retl(0x0425); });
    K(107, "SetErrorMode", 2, [](Emu& e, Args& a) {
        static uint16_t mode = 0;
        uint16_t old = mode;
        mode = a.w();
        e.retw(old);
    });
    K(29, "Yield", 0, [](Emu& e, Args&) { e.retw(0); });

    // ---- strings
    K(88, "lstrcpy", 8, [](Emu& e, Args& a) {
        uint32_t d = a.l(), s = a.l();
        std::string v = e.str(s, 65535);
        e.wstr(d, v, v.size() + 1);
        e.retl(d);
    });

    // ---- profiles (WIN.INI)
    K(57, "GetProfileInt", 10, [](Emu& e, Args& a) {
        std::string app = e.str(a.l()), key = e.str(a.l());
        int16_t def = a.sw();
        bool found;
        std::string v = iniGet(profilePath("WIN.INI"), app, key, found);
        e.retw(found ? (uint16_t)atoi(v.c_str()) : (uint16_t)def);
    });
    K(58, "GetProfileString", 18, [](Emu& e, Args& a) {
        uint32_t pApp = a.l(), pKey = a.l(), pDef = a.l(), buf = a.l();
        uint16_t size = a.w();
        std::string path = profilePath("WIN.INI");
        std::string app = e.str(pApp);
        if (!pKey) {
            std::string out;
            for (auto& k : iniKeys(path, app)) { if (out.size() + k.size() + 2 > size) break; out += k; out.push_back('\0'); }
            out.push_back('\0');
            e.wrbuf(buf, out.data(), std::min<size_t>(out.size(), size));
            e.retw((uint16_t)(out.size() >= 2 ? out.size() - 2 : 0));
            return;
        }
        bool found;
        std::string v = iniGet(path, app, e.str(pKey), found);
        if (!found) v = e.str(pDef);
        e.wstr(buf, v, size);
        e.retw((uint16_t)std::min<size_t>(v.size(), size ? size - 1 : 0));
    });
    K(59, "WriteProfileString", 12, [](Emu& e, Args& a) {
        uint32_t pApp = a.l(), pKey = a.l(), pStr = a.l();
        std::string val = e.str(pStr);
        iniSet(profilePath("WIN.INI"), e.str(pApp), pKey ? e.str(pKey) : "", pStr ? val.c_str() : nullptr);
        e.retw(1);
    });

    // ---- resources
    K(64, "AccessResource", 4, [](Emu& e, Args& a) {
        uint16_t inst = a.w(), hres = a.w();
        (void)inst;
        if (!hres || hres > e.resRefs.size()) { e.retw(0xffff); return; }
        Module* m = e.resRefs[hres - 1].first;
        const Resource& r = m->resources[e.resRefs[hres - 1].second];
        int fh = g_vfs.open(m->path, 0, false, false);
        if (fh < 0) { e.retw(0xffff); return; }
        fseek(g_vfs.get(fh)->f, (long)r.fileOff, SEEK_SET);
        e.retw((uint16_t)fh);
    });
    K(65, "SizeofResource", 4, [](Emu& e, Args& a) {
        a.w();
        uint16_t hres = a.w();
        e.retl(hres ? resourceSize(e, hres - 1) : 0);
    });

    // ---- files and drives
    K(134, "GetWindowsDirectory", 6, [](Emu& e, Args& a) {
        uint32_t buf = a.l();
        uint16_t n = a.w();
        e.wstr(buf, "C:\\WINDOWS", n);
        e.retw(10);
    });
    K(135, "GetSystemDirectory", 6, [](Emu& e, Args& a) {
        uint32_t buf = a.l();
        uint16_t n = a.w();
        e.wstr(buf, "C:\\WINDOWS\\SYSTEM", n);
        e.retw(17);
    });
    K(92, "GetTempDrive", 2, [](Emu& e, Args& a) { a.w(); e.retw('C'); });
    K(97, "GetTempFileName", 12, [](Emu& e, Args& a) {
        a.w();
        std::string prefix = e.str(a.l());
        uint16_t unique = a.w();
        uint32_t buf = a.l();
        static uint16_t counter = 1;
        uint16_t n = unique ? unique : counter++;
        char name[64];
        snprintf(name, sizeof name, "C:\\WINDOWS\\TEMP\\~%.3s%04X.TMP", prefix.c_str(), n);
        if (!unique) {
            int fh = g_vfs.open(name, 2, true, true);
            if (fh >= 0) g_vfs.close(fh);
        }
        e.wstr(buf, name, 144);
        e.retw(n);
    });
    K(136, "GetDriveType", 2, [](Emu& e, Args& a) {
        uint16_t d = a.w();
        if (d == 2) e.retw(3);                    // C: fixed
        else if (d == 3) e.retw(4);               // D: the CD (Windows 3.1 reports CD-ROMs as remote)
        else e.retw(0);
    });
}

}  // namespace w16
