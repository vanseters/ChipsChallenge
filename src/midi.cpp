// MCI "sequencer" device: plays Standard MIDI Files through the host's MIDI synthesizer, the way
// Windows 3.1's MCISEQ.DRV played them through the MIDI Mapper.
//
// The Mapper is set up as for a General MIDI synthesizer ("Extended MIDI"): channels 1-10 are
// played and 11-16 are dropped. Microsoft-authored MIDI files (Chip's Challenge's included) carry
// each part twice, on channels 1-10 for such synthesizers and on 13-16 for base-level FM cards,
// so playing every channel would double them.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include "emu.h"
#include "host.h"
#include "vfs.h"
#include "win16.h"

namespace w16 {

std::string searchFile(const std::string& name);

namespace {

struct Event {
    uint64_t us;   // time from the start of the song
    uint32_t msg;  // short MIDI message (status | data1 << 8 | data2 << 16)
};

bool parseSmf(const std::vector<uint8_t>& d, std::vector<Event>& out, std::string& err) {
    auto be16 = [&](size_t o) { return (uint32_t)(d[o] << 8 | d[o + 1]); };
    auto be32 = [&](size_t o) { return (uint32_t)(d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]); };
    size_t p = 0;
    // RIFF RMID wrapper
    if (d.size() >= 20 && !memcmp(d.data(), "RIFF", 4) && !memcmp(d.data() + 8, "RMID", 4)) {
        for (p = 12; p + 8 <= d.size();) {
            uint32_t len = d[p + 4] | d[p + 5] << 8 | d[p + 6] << 16 | (uint32_t)d[p + 7] << 24;
            if (!memcmp(&d[p], "data", 4)) { p += 8; break; }
            p += 8 + len + (len & 1);
        }
    }
    if (p + 14 > d.size() || memcmp(&d[p], "MThd", 4)) { err = "not a MIDI file"; return false; }
    uint32_t hlen = be32(p + 4);
    int ntracks = (int)be16(p + 10);
    uint16_t div = (uint16_t)be16(p + 12);
    p += 8 + hlen;
    struct Raw { uint64_t tick; int order; uint32_t msg; uint32_t tempo; };  // tempo != 0: tempo change
    std::vector<Raw> raw;
    int order = 0;
    for (int t = 0; t < ntracks && p + 8 <= d.size(); t++) {
        if (memcmp(&d[p], "MTrk", 4)) { err = "damaged track"; return false; }
        size_t q = p + 8, end = std::min<size_t>(d.size(), q + be32(p + 4));
        p = end;
        uint64_t tick = 0;
        uint8_t rs = 0;
        auto vlq = [&](uint32_t& v) {
            v = 0;
            for (int i = 0; i < 4 && q < end; i++) { uint8_t b = d[q++]; v = v << 7 | (b & 0x7f); if (!(b & 0x80)) return true; }
            return false;
        };
        while (q < end) {
            uint32_t delta;
            if (!vlq(delta)) break;
            tick += delta;
            if (q >= end) break;
            uint8_t st = d[q];
            if (st & 0x80) q++; else st = rs;
            if (st == 0xff) {
                if (q >= end) break;
                uint8_t type = d[q++];
                uint32_t len;
                if (!vlq(len) || q + len > end) break;
                if (type == 0x51 && len == 3) raw.push_back({tick, order++, 0, (uint32_t)(d[q] << 16 | d[q + 1] << 8 | d[q + 2])});
                q += len;
                if (type == 0x2f) break;
                continue;
            }
            if (st == 0xf0 || st == 0xf7) {
                uint32_t len;
                if (!vlq(len)) break;
                q += len;  // system exclusive: the Mapper doesn't pass it on
                continue;
            }
            if (!(st & 0x80)) break;  // data byte with no running status: give up on the track
            rs = st;
            int n = ((st >> 4) == 0xc || (st >> 4) == 0xd) ? 1 : 2;
            if (q + n > end) break;
            uint32_t msg = st | (uint32_t)d[q] << 8 | (n == 2 ? (uint32_t)d[q + 1] << 16 : 0);
            q += n;
            raw.push_back({tick, order++, msg, 0});
        }
    }
    std::stable_sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.tick < b.tick; });
    // ticks -> microseconds
    double usPerTick;
    bool smpte = div & 0x8000;
    if (smpte) {
        int fps = -(int8_t)(div >> 8), sub = div & 0xff;
        usPerTick = 1e6 / ((fps == 29 ? 29.97 : fps) * std::max(1, sub));
    } else usPerTick = 500000.0 / std::max<int>(1, div);
    double us = 0;
    uint64_t last = 0;
    for (auto& r : raw) {
        us += (double)(r.tick - last) * usPerTick;
        last = r.tick;
        if (r.tempo) { if (!smpte) usPerTick = (double)r.tempo / std::max<int>(1, div); continue; }
        out.push_back({(uint64_t)us, r.msg});
    }
    return true;
}

// One open sequencer device.
struct Seq {
    uint16_t id = 0;
    std::string file;
    std::vector<Event> events;
    uint64_t lengthUs = 0;
    // playback (shared with the player thread)
    std::mutex mx;
    std::condition_variable cv;
    std::thread thread;
    bool playing = false, paused = false, quitThread = false;
    bool pausedState = false;  // stopped by MCI_PAUSE (status reports "paused")
    size_t next = 0;           // next event to send
    uint64_t posUs = 0;        // position when not playing
    uint64_t toUs = UINT64_MAX;
    std::chrono::steady_clock::time_point startedAt;  // wall time of position 0 while playing
    std::atomic<bool> finished{false};
    // pending MCI_NOTIFY of the last MCI_PLAY
    uint16_t notifyWnd = 0;
    bool notifyPending = false;
    bool notesOn[16][128] = {};

    uint64_t positionUs() {
        if (!playing || paused) return posUs;
        auto el = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - startedAt).count();
        return std::min<uint64_t>((uint64_t)std::max<int64_t>(0, el), lengthUs);
    }
    void silence() {
        for (int c = 0; c < 16; c++) {
            for (int n = 0; n < 128; n++)
                if (notesOn[c][n]) { host::midiShort((uint32_t)(0x80 | c) | (uint32_t)n << 8); notesOn[c][n] = false; }
            host::midiShort((uint32_t)(0xb0 | c) | 64u << 8);   // sustain off
            host::midiShort((uint32_t)(0xb0 | c) | 123u << 8);  // all notes off
        }
    }
    void send(uint32_t m) {
        int ch = m & 15;
        if (ch >= 10) return;  // MIDI Mapper "Extended MIDI" setup: channels 11-16 are not used
        int kind = (m >> 4) & 15, note = (m >> 8) & 127, vel = (m >> 16) & 127;
        if (kind == 9 && vel) notesOn[ch][note] = true;
        else if (kind == 8 || kind == 9) notesOn[ch][note] = false;
        host::midiShort(m);
    }
    void run() {
        std::unique_lock<std::mutex> lk(mx);
        while (!quitThread) {
            if (!playing || paused) { cv.wait(lk); continue; }
            if (next >= events.size() || events[next].us >= toUs) {
                // end of the song (or of the MCI_TO range)
                posUs = next >= events.size() ? lengthUs : toUs;
                playing = false;
                silence();
                finished = true;
                continue;
            }
            auto due = startedAt + std::chrono::microseconds(events[next].us);
            if (std::chrono::steady_clock::now() < due) { cv.wait_until(lk, due); continue; }
            send(events[next++].msg);
        }
    }
    void startAt(uint64_t us) {  // mx held
        posUs = std::min(us, lengthUs);
        next = (size_t)(std::lower_bound(events.begin(), events.end(), posUs, [](const Event& e, uint64_t v) { return e.us < v; }) - events.begin());
        // bring controllers and programs up to date, as the sequencer does when it seeks
        if (posUs > 0)
            for (size_t i = 0; i < next; i++) {
                int k = (events[i].msg >> 4) & 15;
                if (k == 0xb || k == 0xc || k == 0xe) send(events[i].msg);
            }
        startedAt = std::chrono::steady_clock::now() - std::chrono::microseconds(posUs);
        playing = true;
        paused = false;
        pausedState = false;
        finished = false;
        cv.notify_all();
    }
    void stop() {  // mx held
        if (playing) posUs = positionUs();
        playing = false;
        paused = false;
        silence();
        cv.notify_all();
    }
};

std::map<uint16_t, std::unique_ptr<Seq>> g_seqs;
uint16_t g_nextSeq = 1;
bool g_midiOpen = false;

enum : uint32_t {
    MCI_NOTIFY = 1, MCI_WAIT = 2, MCI_FROM = 4, MCI_TO = 8, MCI_TRACK = 0x10,
    MCI_OPEN_SHAREABLE = 0x100, MCI_OPEN_ELEMENT = 0x200, MCI_OPEN_ALIAS = 0x400, MCI_OPEN_TYPE_ID = 0x1000, MCI_OPEN_TYPE = 0x2000,
    MCI_SEEK_TO_START = 0x100, MCI_SEEK_TO_END = 0x200, MCI_STATUS_ITEM = 0x100,
};
enum : uint16_t {
    MCI_OPEN = 0x803, MCI_CLOSE = 0x804, MCI_PLAY = 0x806, MCI_SEEK = 0x807, MCI_STOP = 0x808, MCI_PAUSE = 0x809,
    MCI_INFO = 0x80a, MCI_GETDEVCAPS = 0x80b, MCI_SET = 0x80d, MCI_STATUS = 0x814, MCI_RESUME = 0x855,
};
enum : uint16_t { NOTIFY_SUCCESSFUL = 1, NOTIFY_SUPERSEDED = 2, NOTIFY_ABORTED = 4, NOTIFY_FAILURE = 8 };
enum : uint32_t {
    MCIERR_INVALID_DEVICE_ID = 257, MCIERR_UNRECOGNIZED_COMMAND = 261, MCIERR_INVALID_DEVICE_NAME = 263,
    MCIERR_FILE_NOT_FOUND = 275, MCIERR_INVALID_FILE = 296, MCIERR_SEQ_NOMIDIPRESENT = 256 + 87,
};

void notify(Seq& s, uint16_t code) {
    if (!s.notifyPending) return;
    s.notifyPending = false;
    if (s.notifyWnd) postMessage(s.notifyWnd, MM_MCINOTIFY, code, s.id);
}

void notifyCommand(uint32_t flags, uint32_t parms, uint16_t id, uint16_t code = NOTIFY_SUCCESSFUL) {
    if ((flags & MCI_NOTIFY) && parms) postMessage((uint16_t)g_emu->rd(parms), MM_MCINOTIFY, code, id);
}

void closeSeq(Seq& s) {
    {
        std::lock_guard<std::mutex> lk(s.mx);
        s.stop();
        s.quitThread = true;
        s.cv.notify_all();
    }
    if (s.thread.joinable()) s.thread.join();
}

}  // namespace

// Called from the message loop: reports songs that have finished playing.
void midiPoll() {
    for (auto& kv : g_seqs) {
        Seq& s = *kv.second;
        if (s.finished.exchange(false)) notify(s, NOTIFY_SUCCESSFUL);
    }
}

void midiShutdown() {
    for (auto& kv : g_seqs) closeSeq(*kv.second);
    g_seqs.clear();
    if (g_midiOpen) host::midiClose();
    g_midiOpen = false;
}

// mciSendCommand for the sequencer. Returns false for devices that aren't sequencers.
bool mciSequencer(Emu& e, uint16_t dev, uint16_t msg, uint32_t flags, uint32_t parms, uint32_t& result) {
    result = 0;
    if (msg == MCI_OPEN) {
        if (!parms) { result = 0x10a; return true; }
        std::string type, element;
        if (flags & MCI_OPEN_TYPE) {
            uint32_t tp = e.rd(parms + 8);
            if (!(flags & MCI_OPEN_TYPE_ID) && tp) type = e.str(tp);
            else if ((tp & 0xffff) == 523) type = "sequencer";  // MCI_DEVTYPE_SEQUENCER
        }
        if (flags & MCI_OPEN_ELEMENT) element = e.str(e.rd(parms + 12));
        std::string lt = upper(type);
        std::string le = upper(element);
        bool isSeq = lt == "SEQUENCER" || (lt.empty() && le.size() > 4 && (le.substr(le.size() - 4) == ".MID" || le.substr(le.size() - 4) == ".RMI"));
        if (!isSeq) return false;
        if (element.empty()) { result = MCIERR_INVALID_FILE; return true; }
        std::string path = (element.find('\\') != std::string::npos || element.find(':') != std::string::npos)
                               ? element : g_vfs.absolute(element);
        int fh = g_vfs.exists(path) && !g_vfs.isDir(path) ? g_vfs.open(path, 0, false, false) : -1;
        if (fh < 0) { logf("MCI sequencer: %s not found", element.c_str()); result = MCIERR_FILE_NOT_FOUND; return true; }
        std::vector<uint8_t> data;
        {
            Vfs::File* f = g_vfs.get(fh);
            fseek(f->f, 0, SEEK_END);
            long n = ftell(f->f);
            fseek(f->f, 0, SEEK_SET);
            data.resize((size_t)std::max(0L, n));
            data.resize(fread(data.data(), 1, data.size(), f->f));
            g_vfs.close(fh);
        }
        auto s = std::make_unique<Seq>();
        std::string err;
        if (!parseSmf(data, s->events, err)) { logf("MCI sequencer: %s: %s", element.c_str(), err.c_str()); result = MCIERR_INVALID_FILE; return true; }
        s->lengthUs = s->events.empty() ? 0 : s->events.back().us;
        if (!g_midiOpen) {
            if (!host::midiOpen()) { result = MCIERR_SEQ_NOMIDIPRESENT; return true; }
            g_midiOpen = true;
        }
        s->id = g_nextSeq++;
        if (g_nextSeq == 0) g_nextSeq = 1;
        s->file = element;
        Seq* sp = s.get();
        s->thread = std::thread([sp] { sp->run(); });
        e.ww(parms + 4, s->id);
        logf("MCI sequencer: opened %s as %d (%zu events, %.1f s)", element.c_str(), s->id, s->events.size(), s->lengthUs / 1e6);
        uint16_t id = s->id;
        g_seqs[id] = std::move(s);
        notifyCommand(flags, parms, id);
        return true;
    }
    if (dev == 0xffff && msg == MCI_CLOSE) {  // MCI_ALL_DEVICE_ID
        for (auto& kv : g_seqs) { notify(*kv.second, NOTIFY_ABORTED); closeSeq(*kv.second); }
        g_seqs.clear();
        return false;  // let other device types close too
    }
    auto it = g_seqs.find(dev);
    if (it == g_seqs.end()) return false;
    Seq& s = *it->second;
    switch (msg) {
        case MCI_CLOSE:
            notify(s, NOTIFY_ABORTED);
            closeSeq(s);
            notifyCommand(flags, parms, dev);
            g_seqs.erase(it);
            return true;
        case MCI_PLAY: {
            uint64_t from = UINT64_MAX, to = UINT64_MAX;
            if (parms && (flags & MCI_FROM)) from = (uint64_t)e.rd(parms + 4) * 1000;  // milliseconds
            if (parms && (flags & MCI_TO)) to = (uint64_t)e.rd(parms + 8) * 1000;
            notify(s, NOTIFY_SUPERSEDED);
            {
                std::lock_guard<std::mutex> lk(s.mx);
                uint64_t at = from != UINT64_MAX ? from : (s.playing ? s.positionUs() : s.posUs);
                if (at >= s.lengthUs && from == UINT64_MAX) at = s.lengthUs;
                s.toUs = to;
                if (s.playing) s.silence();
                s.startAt(at);
            }
            if (flags & MCI_NOTIFY) { s.notifyWnd = parms ? (uint16_t)e.rd(parms) : 0; s.notifyPending = true; }
            if (flags & MCI_WAIT) {
                while (!s.finished && !e.quit) pumpHost(5);
                s.finished = false;
                notify(s, NOTIFY_SUCCESSFUL);
            }
            return true;
        }
        case MCI_STOP:
        case MCI_PAUSE: {
            std::lock_guard<std::mutex> lk(s.mx);
            s.stop();
            s.pausedState = msg == MCI_PAUSE;
        }
            notify(s, NOTIFY_ABORTED);
            notifyCommand(flags, parms, dev);
            return true;
        case MCI_RESUME: {
            std::lock_guard<std::mutex> lk(s.mx);
            if (!s.playing) s.startAt(s.posUs);
        }
            notifyCommand(flags, parms, dev);
            return true;
        case MCI_SEEK: {
            std::lock_guard<std::mutex> lk(s.mx);
            s.stop();
            if (flags & MCI_SEEK_TO_START) s.posUs = 0;
            else if (flags & MCI_SEEK_TO_END) s.posUs = s.lengthUs;
            else if (flags & MCI_TO && parms) s.posUs = std::min<uint64_t>((uint64_t)e.rd(parms + 4) * 1000, s.lengthUs);
        }
            notify(s, NOTIFY_ABORTED);
            notifyCommand(flags, parms, dev);
            return true;
        case MCI_STATUS: {
            if (!parms || !(flags & MCI_STATUS_ITEM)) { result = 0x112; return true; }  // MCIERR_MISSING_PARAMETER
            uint32_t item = e.rd(parms + 8), v = 0;
            std::lock_guard<std::mutex> lk(s.mx);
            switch (item) {
                case 1: v = (uint32_t)(s.lengthUs / 1000); break;                       // LENGTH (ms)
                case 2: v = (uint32_t)(s.positionUs() / 1000); break;                   // POSITION
                case 3: v = 1; break;                                                   // NUMBER_OF_TRACKS
                case 4: v = s.playing ? 526 : s.pausedState ? 529 : 525; break;         // MODE: play/pause/stop
                case 5: v = 1; break;                                                   // MEDIA_PRESENT
                case 6: v = 3; break;                                                   // TIME_FORMAT: milliseconds
                case 7: v = 1; break;                                                   // READY
                case 8: v = 1; break;                                                   // CURRENT_TRACK
                case 0x4002: v = 120; break;                                            // SEQ_STATUS_TEMPO
                case 0x4003: v = 0xffff; break;                                         // SEQ_STATUS_PORT: MIDI_MAPPER
                case 0x4004: case 0x4005: v = 0x4003 + 0; break;                       // SLAVE/MASTER: MCI_SEQ_NONE
                case 0x4006: v = 0; break;                                              // SEQ_STATUS_OFFSET
                case 0x4007: v = 0x4000; break;                                         // DIVTYPE: PPQN
                default: logf("MCI sequencer: status item %X not handled", item); result = MCIERR_UNRECOGNIZED_COMMAND; break;
            }
            e.wd(parms + 4, v);
            notifyCommand(flags, parms, dev);
            return true;
        }
        case MCI_SET:
        case MCI_GETDEVCAPS:
        case MCI_INFO:
            if (msg == MCI_GETDEVCAPS && parms) e.wd(parms + 4, 0);
            notifyCommand(flags, parms, dev);
            return true;
    }
    result = MCIERR_UNRECOGNIZED_COMMAND;
    return true;
}

}  // namespace w16
