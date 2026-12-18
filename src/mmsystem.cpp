// MMSYSTEM: wave output, timers, MCI.
#include <algorithm>
#include <cstring>
#include <deque>
#include <map>

#include "emu.h"
#include "host.h"
#include "vfs.h"
#include "win16.h"

namespace w16 {

std::string searchFile(const std::string& name);
bool mciSequencer(Emu& e, uint16_t dev, uint16_t msg, uint32_t flags, uint32_t parms, uint32_t& result);
void midiPoll();

struct WaveOut {
    uint16_t h = 0;
    uint32_t callback = 0, instance = 0, flags = 0;
    int rate = 11025, bits = 8, channels = 1;
    std::deque<std::pair<uint32_t, uint32_t>> pending;  // host id, WAVEHDR segptr
    uint64_t bytesWritten = 0;
};

static std::map<uint16_t, WaveOut> g_waves;
static uint16_t g_nextWave = 0x0100;

static void waveNotify(WaveOut& wo, uint16_t msg, uint32_t p1) {
    uint32_t type = wo.flags & 0x70000;
    if (type == 0x10000) postMessage((uint16_t)wo.callback, msg, wo.h, p1);
    else if (type == 0x30000 && wo.callback)
        g_emu->call16(wo.callback, {Emu::W(wo.h), Emu::W((uint16_t)(msg - 0x3bb + 0x3bb)), Emu::L(wo.instance), Emu::L(p1), Emu::L(0)});
}

static void markDone(WaveOut& wo, uint32_t hdr) {
    Emu& e = *g_emu;
    uint32_t fl = e.rd(hdr + 16);
    fl = (fl & ~0x10u) | 1u;
    e.wd(hdr + 16, fl);
    waveNotify(wo, MM_WOM_DONE, hdr);
}

// sndPlaySound: one sound at a time on the shared output stream.
struct SndState {
    bool open = false, playing = false, loop = false;
    int rate = 0, bits = 0, channels = 0;
    std::vector<uint8_t> data;
    uint32_t bufId = 0;
};
static SndState g_snd;

static void sndStop() {
    if (g_snd.playing) host::audioReset();
    g_snd.playing = false;
    g_snd.loop = false;
}

static void sndPoll() {
    if (!g_snd.playing) return;
    for (uint32_t id : host::audioDone()) {
        if (id != g_snd.bufId) continue;
        if (g_snd.loop) g_snd.bufId = host::audioQueue(g_snd.data.data(), g_snd.data.size());
        else g_snd.playing = false;
    }
}

// Parses a RIFF WAVE image; returns false if it isn't plain PCM.
static bool parseWav(const std::vector<uint8_t>& f, int& rate, int& bits, int& ch, std::vector<uint8_t>& pcm) {
    if (f.size() < 12 || memcmp(f.data(), "RIFF", 4) || memcmp(f.data() + 8, "WAVE", 4)) return false;
    size_t p = 12;
    bool haveFmt = false;
    auto r16 = [&](size_t o) { return (int)(f[o] | (f[o + 1] << 8)); };
    auto r32 = [&](size_t o) { return (uint32_t)(f[o] | (f[o + 1] << 8) | (f[o + 2] << 16) | ((uint32_t)f[o + 3] << 24)); };
    while (p + 8 <= f.size()) {
        uint32_t len = r32(p + 4);
        if (!memcmp(&f[p], "fmt ", 4) && p + 24 <= f.size()) {
            if (r16(p + 8) != 1) return false;
            ch = r16(p + 10);
            rate = (int)r32(p + 12);
            bits = r16(p + 22);
            haveFmt = true;
        } else if (!memcmp(&f[p], "data", 4)) {
            size_t n = std::min<size_t>(len, f.size() - (p + 8));
            pcm.assign(f.begin() + p + 8, f.begin() + p + 8 + n);
        }
        p += 8 + len + (len & 1);
    }
    return haveFmt && !pcm.empty() && (bits == 8 || bits == 16) && (ch == 1 || ch == 2);
}

bool sndPlay(const std::vector<uint8_t>& file, uint16_t flags) {
    int rate, bits, ch;
    std::vector<uint8_t> pcm;
    if (!parseWav(file, rate, bits, ch, pcm)) return false;
    if (!g_waves.empty()) return false;  // the wave device is in use
    if (g_snd.playing && (flags & 0x10)) return false;  // SND_NOSTOP
    sndStop();
    if (!g_snd.open || g_snd.rate != rate || g_snd.bits != bits || g_snd.channels != ch) {
        if (!host::audioOpen(rate, bits, ch)) return false;
        g_snd.open = true;
        g_snd.rate = rate;
        g_snd.bits = bits;
        g_snd.channels = ch;
    }
    host::audioDone();
    g_snd.data = std::move(pcm);
    g_snd.loop = flags & 8;
    g_snd.playing = true;
    g_snd.bufId = host::audioQueue(g_snd.data.data(), g_snd.data.size());
    if (!(flags & 1) && !(flags & 8)) {  // SND_SYNC: wait until it has played
        while (g_snd.playing && !g_emu->quit) { pumpHost(5); sndPoll(); }
    }
    return true;
}

void mmPoll() {
    midiPoll();
    sndPoll();
    if (g_waves.empty()) return;
    auto done = host::audioDone();
    for (uint32_t id : done) {
        for (auto& kv : g_waves) {
            auto& q = kv.second.pending;
            for (auto it = q.begin(); it != q.end(); ++it) {
                if (it->first == id) {
                    uint32_t hdr = it->second;
                    q.erase(it);
                    markDone(kv.second, hdr);
                    goto next;
                }
            }
        }
    next:;
    }
}

void registerMmsystem(Emu& e) {
    auto M = [&](int ord, const char* name, int ab, std::function<void(Emu&, Args&)> fn) { e.registerApi("MMSYSTEM", ord, name, ab, fn); };
    M(404, "waveOutOpen", 22, [](Emu& e, Args& a) {
        uint32_t ph = a.l();
        a.w();
        uint32_t fmt = a.l(), cb = a.l(), inst = a.l(), flags = a.l();
        uint16_t tag = e.rw(fmt), ch = e.rw(fmt + 2);
        uint32_t rate = e.rd(fmt + 4);
        uint16_t bits = tag == 1 ? e.rw(fmt + 14) : 8;
        if (tag != 1 || (bits != 8 && bits != 16) || ch < 1 || ch > 2) { e.retw(32); return; }  // WAVERR_BADFORMAT
        if (flags & 1) { e.retw(0); return; }  // WAVE_FORMAT_QUERY
        if (!g_waves.empty()) { e.retw(4); return; }  // MMSYSERR_ALLOCATED
    sndStop();
    g_snd.open = false;
        logf("waveOutOpen: %u Hz, %d-bit, %d channel(s)", rate, bits, ch);
        if (!host::audioOpen((int)rate, bits, ch)) { e.retw(2); return; }  // MMSYSERR_BADDEVICEID
        WaveOut wo;
        wo.h = g_nextWave++;
        wo.callback = cb;
        wo.instance = inst;
        wo.flags = flags;
        wo.rate = (int)rate;
        wo.bits = bits;
        wo.channels = ch;
        g_waves[wo.h] = wo;
        if (ph) e.ww(ph, wo.h);
        waveNotify(g_waves[wo.h], MM_WOM_OPEN, 0);
        e.retw(0);
    });
    M(405, "waveOutClose", 2, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        auto it = g_waves.find(h);
        if (it == g_waves.end()) { e.retw(5); return; }
        if (!it->second.pending.empty()) { e.retw(33); return; }  // WAVERR_STILLPLAYING
        WaveOut wo = it->second;
        g_waves.erase(it);
        host::audioClose();
        waveNotify(wo, MM_WOM_CLOSE, 0);
        e.retw(0);
    });
    M(406, "waveOutPrepareHeader", 8, [](Emu& e, Args& a) {
        a.w();
        uint32_t hdr = a.l();
        a.w();
        e.wd(hdr + 16, e.rd(hdr + 16) | 2);
        e.retw(0);
    });
    M(407, "waveOutUnprepareHeader", 8, [](Emu& e, Args& a) {
        a.w();
        uint32_t hdr = a.l();
        a.w();
        uint32_t fl = e.rd(hdr + 16);
        if (fl & 0x10) { e.retw(33); return; }
        e.wd(hdr + 16, fl & ~2u);
        e.retw(0);
    });
    M(408, "waveOutWrite", 8, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        uint32_t hdr = a.l();
        a.w();
        auto it = g_waves.find(h);
        if (it == g_waves.end()) { e.retw(5); return; }
        uint32_t data = e.rd(hdr), len = e.rd(hdr + 4);
        uint32_t lin = e.lin(data);
        if (lin + len > e.mem->ram.size()) len = 0;
        uint32_t id = host::audioQueue(len ? e.mem->ptr(lin) : nullptr, len);
        e.wd(hdr + 16, (e.rd(hdr + 16) & ~1u) | 0x10);
        it->second.pending.push_back({id, hdr});
        it->second.bytesWritten += len;
        e.retw(0);
    });
    M(411, "waveOutReset", 2, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        auto it = g_waves.find(h);
        if (it == g_waves.end()) { e.retw(5); return; }
        host::audioReset();
        auto q = it->second.pending;
        it->second.pending.clear();
        for (auto& p : q) markDone(it->second, p.second);
        e.retw(0);
    });
    M(412, "waveOutGetPosition", 8, [](Emu& e, Args& a) {
        uint16_t h = a.w();
        uint32_t mmt = a.l();
        a.w();
        auto it = g_waves.find(h);
        if (it == g_waves.end()) { e.retw(5); return; }
        uint64_t bytes = host::audioPlayedBytes();
        int bpf = it->second.bits / 8 * it->second.channels;
        uint16_t type = e.rw(mmt);
        if (type == 1) e.wd(mmt + 2, (uint32_t)(bytes * 1000 / ((uint64_t)it->second.rate * bpf)));
        else if (type == 2) e.wd(mmt + 2, (uint32_t)(bytes / bpf));
        else { e.ww(mmt, 4); e.wd(mmt + 2, (uint32_t)bytes); }
        e.retw(0);
    });
    M(416, "waveOutSetVolume", 6, [](Emu& e, Args& a) {
        a.w();
        uint32_t v = a.l();
        host::audioSetVolume((v & 0xffff) / 65535.0f, (v >> 16) / 65535.0f);
        e.retw(0);
    });
    M(2, "sndPlaySound", 6, [](Emu& e, Args& a) {
        uint32_t p = a.l();
        uint16_t flags = a.w();
        if (!p) { sndStop(); e.retw(1); return; }
        std::vector<uint8_t> file;
        if (flags & 4) {  // SND_MEMORY
            uint32_t len = e.rd(p + 4) + 8;
            if (len > (1u << 24)) len = 0;
            file.resize(len);
            e.rdbuf(p, file.data(), len);
        } else {
            std::string name = e.str(p);
            std::string found = searchFile(name);
            int fh = found.empty() ? -1 : g_vfs.open(found, 0, false, false);
            if (fh < 0) {
                bool found;
                std::string alias = iniGet(g_vfs.toHost("C:\\WINDOWS\\WIN.INI"), "sounds", name, found);
                if (found) fh = g_vfs.open(alias.substr(0, alias.find(',')), 0, false, false);
            }
            if (fh < 0) { logf("sndPlaySound: %s not found", name.c_str()); e.retw(0); return; }
            Vfs::File* f = g_vfs.get(fh);
            fseek(f->f, 0, SEEK_END);
            long n = ftell(f->f);
            fseek(f->f, 0, SEEK_SET);
            file.resize((size_t)std::max(0L, n));
            file.resize(fread(file.data(), 1, file.size(), f->f));
            g_vfs.close(fh);
        }
        e.retw(sndPlay(file, flags) ? 1 : 0);
    });
    M(607, "timeGetTime", 0, [](Emu& e, Args&) { e.retl(nowMs()); });
    M(701, "mciSendCommand", 12, [](Emu& e, Args& a) {
        uint16_t dev = a.w(), msg = a.w();
        uint32_t flags = a.l(), parms = a.l();
        logf("mciSendCommand(dev %d, msg %04X, flags %08X, parms %08X)", dev, msg, flags, parms);
        uint32_t r;
        if (mciSequencer(e, dev, msg, flags, parms, r)) { e.retl(r); return; }
        if (msg == 0x803 && parms) {
            // MCI_OPEN: report that no MCI device is available
            e.retl(0x10a);  // MCIERR_CANNOT_LOAD_DRIVER
            return;
        }
        e.retl(0x101);  // MCIERR_INVALID_DEVICE_ID
    });
}

}  // namespace w16
