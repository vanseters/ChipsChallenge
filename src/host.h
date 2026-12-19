// Platform layer (SDL2 or headless).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace host {

struct Event {
    enum Type { None, Quit, MouseMove, MouseDown, MouseUp, KeyDown, KeyUp, Text, Drop } type = None;
    int x = 0, y = 0;     // virtual screen coordinates
    int button = 0;       // 1 left, 2 right
    int vk = 0;           // Windows virtual key code
    bool repeat = false;
    bool alt = false, shift = false, ctrl = false;
    std::string text;
};

bool init(const std::string& title, bool headless, int scale);
void shutdown();
bool poll(Event& ev);
// Runs on the main thread while the Windows programs run on their own threads, carrying out their
// window-system calls, until finished() is true.
void serveMainThread(const std::function<bool()>& finished);
void wait(int ms);
uint64_t ticks();
void setTimeScale(double s);  // headless testing: run the clock faster
// presents the sub-rectangle (cx,cy,cw,ch) of a w*h 0xAARRGGBB frame
void present(const uint32_t* rgba, int w, int h, int cx, int cy, int cw, int ch);
void setTitle(const std::string& t);
void setIcon(const uint32_t* argb, int w, int h);
bool isHeadless();
void inject(const Event& ev);  // headless scripting

// audio: 8/16-bit PCM streams
bool audioOpen(int rate, int bits, int channels);
void audioClose();
// queues a buffer; returns an id. Data is copied.
uint32_t audioQueue(const uint8_t* data, size_t bytes);
// ids of buffers that have finished playing since the last call
std::vector<uint32_t> audioDone();
void audioReset();
uint64_t audioPlayedBytes();
void audioSetVolume(float l, float r);

// MIDI output: the system's General MIDI synthesizer (Apple's DLS synth on macOS, the Microsoft
// MIDI Mapper on Windows). Short messages are status | data1 << 8 | data2 << 16.
bool midiOpen();
void midiShort(uint32_t msg);
void midiClose();

// message box for fatal errors (before the emulated desktop exists)
void errorBox(const std::string& title, const std::string& msg);
// native file picker for the CD image; returns empty if cancelled
std::string pickFile(const std::string& title);
// macOS: gives the .app this icon in Finder (once per app copy). Elsewhere it does nothing.
bool setAppFileIcon(const uint32_t* argb, int w, int h);

}  // namespace host
