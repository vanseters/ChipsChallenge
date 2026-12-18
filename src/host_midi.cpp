// MIDI output to the system's General MIDI synthesizer.
#include <cstdint>
#include <mutex>

#include "host.h"

namespace w16 { void logf(const char* fmt, ...); }

#if defined(__APPLE__)
// Apple's DLS music device (the General MIDI synthesizer built into macOS, with its GS sound set),
// played through the default output device.
#include <AudioToolbox/AudioToolbox.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
namespace host {
static AUGraph g_graph = nullptr;
static AudioUnit g_synth = nullptr;
static std::mutex g_mx;

bool midiOpen() {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_synth) return true;
    AUNode synthNode = 0, outNode = 0;
    AudioComponentDescription cd = {};
    cd.componentManufacturer = kAudioUnitManufacturer_Apple;
    OSStatus st = NewAUGraph(&g_graph);
    if (st == noErr) {
        cd.componentType = kAudioUnitType_MusicDevice;
        cd.componentSubType = kAudioUnitSubType_DLSSynth;
        st = AUGraphAddNode(g_graph, &cd, &synthNode);
    }
    if (st == noErr) {
        cd.componentType = kAudioUnitType_Output;
        cd.componentSubType = kAudioUnitSubType_DefaultOutput;
        st = AUGraphAddNode(g_graph, &cd, &outNode);
    }
    if (st == noErr) st = AUGraphOpen(g_graph);
    if (st == noErr) st = AUGraphConnectNodeInput(g_graph, synthNode, 0, outNode, 0);
    if (st == noErr) st = AUGraphNodeInfo(g_graph, synthNode, nullptr, &g_synth);
    if (st == noErr) st = AUGraphInitialize(g_graph);
    if (st == noErr) st = AUGraphStart(g_graph);
    if (st != noErr) {
        w16::logf("MIDI: could not start the DLS synthesizer (OSStatus %d)", (int)st);
        if (g_graph) { DisposeAUGraph(g_graph); g_graph = nullptr; }
        g_synth = nullptr;
        return false;
    }
    w16::logf("MIDI: Apple DLS synthesizer started");
    return true;
}

void midiShort(uint32_t msg) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_synth) return;
    uint8_t status = (uint8_t)msg, d1 = (uint8_t)(msg >> 8), d2 = (uint8_t)(msg >> 16);
    MusicDeviceMIDIEvent(g_synth, status, d1, d2, 0);
}

void midiClose() {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_graph) return;
    AUGraphStop(g_graph);
    DisposeAUGraph(g_graph);
    g_graph = nullptr;
    g_synth = nullptr;
}
}  // namespace host
#pragma clang diagnostic pop

#elif defined(_WIN32)
// The Windows MIDI Mapper (Microsoft GS Wavetable Synth unless the user chose another device).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

namespace host {
static HMIDIOUT g_out = nullptr;
static std::mutex g_mx;

bool midiOpen() {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_out) return true;
    MMRESULT r = midiOutOpen(&g_out, MIDI_MAPPER, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) { g_out = nullptr; w16::logf("MIDI: midiOutOpen failed (%u)", (unsigned)r); return false; }
    return true;
}
void midiShort(uint32_t msg) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_out) midiOutShortMsg(g_out, msg);
}
void midiClose() {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_out) return;
    midiOutReset(g_out);
    midiOutClose(g_out);
    g_out = nullptr;
}
}  // namespace host

#else
// Other systems: no synthesizer is used; the music is silent but plays (and notifies) normally.
// CHIPS_MIDILOG=path records the messages, for testing.
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace host {
static FILE* g_log = nullptr;
static std::chrono::steady_clock::time_point g_t0;
bool midiOpen() {
    if (!g_log && getenv("CHIPS_MIDILOG")) { g_log = fopen(getenv("CHIPS_MIDILOG"), "w"); g_t0 = std::chrono::steady_clock::now(); }
    return true;
}
void midiShort(uint32_t msg) {
    if (!g_log) return;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count();
    fprintf(g_log, "%lld %06X\n", (long long)ms, (unsigned)msg);
    fflush(g_log);
}
void midiClose() { if (g_log) { fclose(g_log); g_log = nullptr; } }
}  // namespace host
#endif
