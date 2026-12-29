// Loads the built plugin through the VST2 ABI, loops the transport and taps parameters as the touchscreen does.
// Usage: host_test takes.so [out.txt]: out.txt gets "name=normalised value" lines of the final screen.
#define _GNU_SOURCE
#include "mpc_vst2_abi.h"
#include "../src/mpc_pads.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/wait.h>
#include <map>
#include <string>
#include <unistd.h>
#include <vector>
static VstTimeInfo ti; static std::map<int, float> screen; static int sent = 0, worst = 0, fails = 0; static bool showing = true;
static VstIntPtr host(AEffect* e, VstInt32 op, VstInt32 i, VstIntPtr, void*, float v) {
    if (op == audioMasterVersion) return 2400;
    if (op == audioMasterGetTime) return (VstIntPtr)&ti;
    if (op == audioMasterAutomate) { screen[i] = v; ++sent; if (showing && e) { char b[256]; e->dispatcher(e, effGetParamDisplay, i, 0, b, 0); } }   // MPC asks for the text only while the plugin's screen shows
    return 0;
}
#define CHECK(c) do { if (!(c)) { ++fails; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
enum { LENGTH = 2, START, LEAD, COUNTIN = 7, FULLSTOP, PADS, THEME, REC, DEL, UNDO, CLEAR, SAVE, PICK, STATUS, INFO, PLAY, COMP, BARS = 300, EDIT, TAP, PAGE, FOLLOW, HEAD, UNTIL, RANGE, HINT, BAR, WHENFULL = BAR + 16, PREV, NEXT, FRAME, GUIDETAP, GUIDE, PARAMS = GUIDE + 16 };
// A stand-in for the MPC Pads addin: the plugin finds it by name, as on the device.
static std::vector<mpc_pads_event> padEvents; static uint32_t lights[16], padOwner[16], padMuted = 0; static int padClients = 0;
extern "C" { __attribute__((visibility("default"))) extern const mpc_pads_api mpc_pads_api_fake __asm__("mpc_pads_api"); }
static uint32_t id(mpc_pads_client* c) { return (uint32_t)(uintptr_t)c; }
const mpc_pads_api mpc_pads_api_fake = {1, 1, sizeof(mpc_pads_api), "test", [](mpc_pads_status*) { return 0; },
    [](const char*) { return (mpc_pads_client*)(uintptr_t)++padClients; },
    [](mpc_pads_client* c) { for (auto& o : padOwner) if (o == id(c)) o = 0; },
    [](mpc_pads_client* c, uint32_t m) { uint32_t h = 0; for (int i = 0; i < 16; ++i) { if ((m >> i & 1) && !padOwner[i]) padOwner[i] = id(c); if (padOwner[i] == id(c)) h |= 1u << i; } return h; },
    [](mpc_pads_client* c, uint32_t m) { for (int i = 0; i < 16; ++i) if ((m >> i & 1) && padOwner[i] == id(c)) { padOwner[i] = 0; lights[i] = 0; padMuted &= ~(1u << i); } },
    [](mpc_pads_client*, int, uint32_t) { return 0; }, [](mpc_pads_client*, uint32_t, uint32_t) { return 0; },
    [](mpc_pads_client* c, const uint32_t* rgb) { for (int i = 0; i < 16; ++i) if (padOwner[i] == id(c)) lights[i] = rgb[i]; return 0; },
    [](mpc_pads_client*, int, uint32_t, uint32_t) { return 0; }, [](mpc_pads_client*, mpc_pads_event_fn, void*) { return 0; },
    [](mpc_pads_client* c, mpc_pads_event* out, int max) { if (padOwner[0] && padOwner[0] != id(c)) return 0; int n = 0; while (n < max && !padEvents.empty()) { out[n++] = padEvents.front(); padEvents.erase(padEvents.begin()); } return n; },
    [](mpc_pads_client*, uint32_t m, int on) { padMuted = on ? padMuted | m : padMuted & ~m; return 0; }};
static void pad(int n, bool down) { mpc_pads_event e{}; e.type = down ? MPC_PADS_HIT : MPC_PADS_RELEASE; e.pad = (uint8_t)(n - 1); e.value = 100; padEvents.push_back(e); }

static uint32_t led(uint32_t c) { int r = c >> 16, g = c >> 8 & 255, b = c & 255, hi = std::max({r, g, b}), lo = std::min({r, g, b}) * 6 / 10; return (uint32_t)((r - lo) * 255 / (hi - lo)) << 16 | (uint32_t)((g - lo) * 255 / (hi - lo)) << 8 | (uint32_t)((b - lo) * 255 / (hi - lo)); }
static const uint32_t RED = led(0xff2f56);

struct Mpc {
    AEffect* e; int64_t t = 0; double beats = 32, bpm = 140, from = 0;
    explicit Mpc(AEffect* (*make)(audioMasterCallback)) { e = make(host); d(effOpen); e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, 44100); d(effSetBlockSize, 0, 128); d(effMainsChanged, 0, 1); }
    ~Mpc() { d(effMainsChanged); d(effClose); }
    VstIntPtr d(int op, int i = 0, VstIntPtr v = 0, void* p = nullptr) { return e->dispatcher(e, op, i, v, p, 0); }
    void tap(int p, float v) { screen[p] = v; e->setParameter(e, p, v); }
    std::string text(int p) { char b[256] = {}; d(effGetParamDisplay, p, 0, b); return b; }
    int64_t loop() const { return (int64_t)std::llround(beats * 60 / bpm * 44100); }
    float run(int64_t frames, bool play, float amp) {
        float l[128], r[128], *io[2] = {l, r}, last = 0; int n = 0;
        for (; frames > 0; frames -= 128, t += play ? 128 : 0) {
            const int64_t p = t % loop(); const int pass = (int)(t / loop());
            std::memset(&ti, 0, sizeof ti); ti.sampleRate = 44100; ti.tempo = bpm; ti.ppqPos = from + p * bpm / 60 / 44100; ti.cycleStartPos = from; ti.cycleEndPos = from + beats;
            ti.timeSigNumerator = ti.timeSigDenominator = 4;
            ti.flags = kVstTempoValid | kVstPpqPosValid | kVstCyclePosValid | kVstTimeSigValid | kVstTransportCycleActive | (play ? kVstTransportPlaying : 0);
            for (int i = 0; i < 128; ++i) { const double x = (double)(p + i) / loop();   // phrases that differ per pass
                l[i] = r[i] = amp * (float)(std::pow(0.5 + 0.5 * std::sin(x * 40 + pass * 2.1), 2) * std::sin((p + i) * 0.05 * (1 + pass * .1))); }
            const int before = sent; e->processReplacing(e, io, io, 128); worst = std::max(worst, sent - before); last = std::max(last * 0.99f, std::fabs(l[127]));
            if (++n % 32 == 0) usleep(4000);   // the plugin's worker needs its turns, also on a slow machine
        }
        return last;
    }
};
static void dump(Mpc& m, const std::string& f) {
    FILE* o = f.empty() ? nullptr : std::fopen(f.c_str(), "w"); if (!o) return;
    for (int i = 0; i < m.e->numParams; ++i) { char b[256] = {}; m.d(effGetParamName, i, 0, b); std::fprintf(o, "%s=%.6f\t%s\n", b, m.e->getParameter(m.e, i), m.text(i).c_str()); }
    std::fclose(o);
}
int main(int argc, char** argv) {
    char dir[] = "/tmp/takes-host-XXXXXX"; if (!mkdtemp(dir)) return 1; setenv("TAKES_DIR", dir, 1);
    void* so = dlopen(argv[1], RTLD_NOW); if (!so) { std::puts(dlerror()); return 1; }
    auto make = (AEffect * (*)(audioMasterCallback)) dlsym(so, "VSTPluginMain");
    std::string state;
    {
        Mpc m(make); CHECK(m.e->numParams == PARAMS); for (int i = 3; i < PARAMS; ++i) if (i > 6) CHECK(!m.d(effCanBeAutomated, i));
        m.run(44100, false, 0.5f); CHECK(m.text(STATUS) == "TAP REC, THEN PLAY");
        m.tap(REC, 1); m.run(22050, false, 0); usleep(150000); m.run(5 * m.loop() + m.loop() / 3, true, 0.7f);
        CHECK(m.text(STATUS) == "RECORDING TAKE 6"); CHECK(m.text(INFO) == "CELL = 2 BEATS");
        const std::string recording = argc > 2 ? std::string(argv[2]) + ".rec" : "";
        dump(m, recording);
        m.tap(REC, 0); m.run(44100, false, 0); CHECK(m.text(STATUS) == "6 TAKES");
        m.t = 0; const int pick[] = {1, 1, 3, 3, 3, 2, 2, 5, 5, 5, 5, 4, 4, 1, 1, 2};
        for (int c = 0; c < 16; ++c) m.tap(COMP + c, pick[c] / 8.0f);
        m.run(m.loop() / 2, true, 0); for (int c = 0; c < 16; ++c) CHECK(std::lround(m.e->getParameter(m.e, COMP + c) * 8) == pick[c]);
        m.tap(COMP + 3, 8 / 8.0f); m.run(1280, true, 0); CHECK(std::lround(m.e->getParameter(m.e, COMP + 3) * 8) == 3);   // an empty lane: ignored
        for (auto& kv : screen) CHECK(kv.second == m.e->getParameter(m.e, kv.first) || kv.first < STATUS);                  // MPC was told everything
        m.tap(SAVE, 1); m.run(44100, false, 0); usleep(300000); m.run(1280, false, 0); CHECK(m.text(STATUS) == "SAVED COMP 01.WAV"); CHECK(m.e->getParameter(m.e, SAVE) == 0);
        m.t = m.loop() / 2; m.run(m.loop() / 5, true, 0); dump(m, argc > 2 ? argv[2] : "");
        void* p = nullptr; const VstIntPtr n = m.d(effGetChunk, 0, 0, &p); state.assign((char*)p, n);
    }
    {
        Mpc m(make); m.d(effSetChunk, 0, (VstIntPtr)state.size(), &state[0]); usleep(400000); m.run(44100, false, 0); usleep(100000); m.run(44100, false, 0);
        CHECK(m.text(STATUS) == "6 TAKES"); CHECK(std::lround(m.e->getParameter(m.e, COMP + 7) * 8) == 5);
        CHECK(m.run(m.loop(), true, 0) >= 0); m.tap(CLEAR, 1); m.run(1280, false, 0); CHECK(m.text(STATUS) == "TAP CLEAR AGAIN TO CONFIRM");
        m.tap(CLEAR, 1); m.run(44100, false, 0); CHECK(m.text(STATUS) == "TAP REC, THEN PLAY");
    }
    {   // bars 5 to 8 with a bar of lead-in: Takes says which bars MPC must loop, then records only the section
        Mpc m(make); m.tap(START, 5 / 128.0f); m.tap(LENGTH, 4 / 10.0f); m.tap(LEAD, 1 / 4.0f); m.beats = 16; m.run(1280, false, 0);
        CHECK(m.text(STATUS) == "SET MPC LOOP TO BARS 4-8"); CHECK(m.text(START) == "Bar 5");
        m.from = 12; m.beats = 20; m.run(1280, false, 0); CHECK(m.text(STATUS) == "TAP REC, THEN PLAY"); CHECK(m.text(INFO) == "BARS 5-8 + 1 BAR LEAD-IN");
        m.tap(REC, 1); m.run(22050, false, 0); usleep(150000); m.run(m.loop() / 20, true, 0.7f); CHECK(m.text(STATUS) == "RECORDING IN 3");
        m.run(m.loop() / 2, true, 0.7f); CHECK(m.text(STATUS) == "RECORDING TAKE 1"); m.run(m.loop(), true, 0.7f); CHECK(m.text(STATUS) == "RECORDING TAKE 2");
        m.tap(REC, 0); m.run(1280, false, 0); m.tap(START, 0); m.tap(BARS, 0); m.run(1280, false, 0); CHECK(m.text(INFO) == "BARS 5-8 + 1 BAR LEAD-IN");   // the same, taken from MPC's loop
        m.beats = 4; m.run(1280, false, 0); CHECK(m.text(STATUS) == "MPC LOOP TOO SHORT FOR LEAD-IN");
    }
    {   // the LOOP page: tap the first bar, the last bar and the lead-in, and read where the loop is
        Mpc m(make); m.beats = 16; m.run(1280, false, 0); auto num = [&](int p, int n) { return (int)std::lround(m.e->getParameter(m.e, p) * n); };
        auto kind = [&](int b) { return (int)(m.e->getParameter(m.e, BAR + b) * 11 + 0.01f); };                          // + 3 in MPC's loop, + 6 clicks
        auto bar = [&](int b) { m.tap(TAP, b / 16.0f); m.run(256, false, 0); CHECK(num(TAP, 16) == 0); };
        CHECK(m.text(RANGE) == "BARS 1-4"); CHECK(m.text(HINT) == "TAP THE FIRST BAR TO RECORD"); CHECK(kind(0) == 5 && kind(3) == 5 && kind(4) == 0); CHECK(m.text(UNTIL) == "");
        bar(5); CHECK(m.text(START) == "Bar 5"); CHECK(m.text(HINT) == "NOW TAP THE LAST BAR"); bar(9); CHECK(m.text(BARS) == "5 Bars"); CHECK(m.text(RANGE) == "BARS 5-9"); CHECK(num(EDIT, 2) == 0);
        bar(6); CHECK(m.text(RANGE) == "BARS 6-9"); bar(3); CHECK(m.text(RANGE) == "BARS 3-6"); m.tap(EDIT, 1); bar(1); CHECK(m.text(LEAD) == "2 Bars"); CHECK(m.text(RANGE) == "BARS 3-6 + 2 LEAD-IN");
        CHECK(m.text(STATUS) == "SET MPC LOOP TO BARS 1-6"); CHECK(kind(0) == 4 && kind(2) == 5 && kind(4) == 2 && kind(6) == 0);
        m.beats = 24; m.run(1280, false, 0); CHECK(m.text(STATUS) == "TAP REC, THEN PLAY"); m.tap(COUNTIN, 0.5f); m.tap(REC, 1); m.run(22050, false, 0); usleep(150000);
        CHECK(kind(0) == 4 && kind(1) == 10 && kind(2) == 5); CHECK(m.text(HINT) == "TAP THE FIRST BAR TO RECORD");
        m.t = 0; m.run(m.loop() / 12 + 1280, true, 0.7f); CHECK(m.text(UNTIL) == "-6"); CHECK((int)(m.e->getParameter(m.e, HEAD) * 64 + 0.01f) == 3);
        m.run(m.loop() / 3, true, 0.7f); CHECK(m.text(UNTIL) == "REC 1.3"); dump(m, argc > 2 ? std::string(argv[2]) + ".loop" : "");
        m.tap(REC, 0); m.run(1280, false, 0); m.tap(CLEAR, 1); m.run(256, false, 0); m.tap(CLEAR, 1); m.run(256, false, 0);
        m.tap(FOLLOW, 1); m.run(256, false, 0); CHECK(m.text(RANGE) == "BARS 1-6"); CHECK(m.text(LEAD) == "Off"); CHECK(num(FOLLOW, 1) == 0);
        m.tap(REC, 1); m.run(256, false, 0); CHECK(m.text(HINT) == "CLICKS: RECORDS EVERY 2ND PASS"); CHECK(kind(5) == 11 && kind(4) == 5);
        m.from = 32 * 4; m.run(256, false, 0); CHECK(num(PAGE, 7) == 2); CHECK(kind(0) == 5 && kind(6) == 0); CHECK(m.text(RANGE) == "BARS 33-38");   // the page goes where MPC loops
        Mpc old(make); old.tap(LENGTH, 5 / 10.0f); old.tap(START, 9 / 128.0f); old.run(256, false, 0); CHECK(old.text(BARS) == "6 Bars"); CHECK(old.text(LENGTH) == "MPC Loop"); CHECK(old.text(RANGE) == "BARS 9-14");   // a 1.0 project
    }
    {   // Stop at 8 switches REC off after the eighth take; without it recording goes on
        Mpc m(make); m.beats = 4; m.tap(FULLSTOP, 1); m.run(1280, false, 0); CHECK(m.text(WHENFULL) == "Stop"); CHECK(m.text(FULLSTOP) == "Off");   // a 1.0 project had "Stop at 8"
        m.tap(REC, 1); m.run(22050, false, 0); usleep(150000); m.run(9 * m.loop(), true, 0.7f);
        CHECK(m.e->getParameter(m.e, REC) == 0); m.run(4 * 44100, false, 0); CHECK(m.text(STATUS) == "8 TAKES"); m.tap(REC, 1); m.run(256, false, 0); CHECK(m.e->getParameter(m.e, REC) == 0); CHECK(m.text(STATUS) == "FULL: DELETE ONE FOR MORE");
        m.tap(WHENFULL, 0.5f); m.tap(REC, 1); m.run(22050, false, 0); usleep(150000); m.t = 0; m.run(m.loop() / 2, true, 0.7f); CHECK(m.text(STATUS) == "RECORDING TAKE 9");
        m.tap(REC, 0); m.run(5 * 44100, false, 0); m.tap(COUNTIN, 0.5f); m.tap(REC, 1); m.t = 0; m.run(m.loop() / 8, true, 0.7f); CHECK(m.text(COUNTIN) == "1 Bar"); CHECK(m.text(STATUS) == "RECORDING IN 4");
    }
    {   // frames: the ninth take opens another eight lanes, the guide shows which frame each cell comes from, and a tap goes there
        Mpc m(make); m.beats = 4; m.run(1280, false, 0); CHECK(m.text(FRAME) == ""); m.tap(REC, 1); m.run(22050, false, 0); usleep(150000); m.run(5 * m.loop(), true, 0.7f); CHECK(m.text(FRAME) == ""); CHECK(m.text(GUIDE) == "");
        m.run(5 * m.loop(), true, 0.7f); m.tap(REC, 0); m.run(5 * 44100, false, 0); CHECK(m.text(STATUS) == "10 TAKES" || m.text(STATUS) == "11 TAKES"); CHECK(m.text(FRAME) == "FRAME 2/2"); CHECK(m.text(GUIDE + 3) == "2");
        const int lanes = COMP + 16; CHECK(m.text(lanes) == "9"); m.tap(PREV, 1); m.run(44100, false, 0); CHECK(m.text(FRAME) == "FRAME 1/2"); CHECK(m.text(lanes) == "1"); CHECK(m.e->getParameter(m.e, PREV) == 0);
        auto lane = [&](int c) { return (int)std::lround(m.e->getParameter(m.e, COMP + c) * 8); }; CHECK(lane(3) == 0);
        const float other = m.e->getParameter(m.e, GUIDE + 5); m.tap(COMP + 5, 4 / 8.0f); m.tap(COMP + 6, 2 / 8.0f); m.run(44100, false, 0); CHECK(lane(5) == 4 && lane(6) == 2); CHECK(m.text(GUIDE + 5) == "1"); CHECK(m.text(GUIDE + 4) == "2");
        CHECK((int)(other * 385 + 0.01f) > 192); CHECK((int)(m.e->getParameter(m.e, GUIDE + 5) * 385 + 0.01f) == 4); dump(m, argc > 2 ? std::string(argv[2]) + ".frames" : "");
        m.tap(GUIDETAP, 5 / 16.0f); m.run(44100, false, 0); CHECK(m.text(FRAME) == "FRAME 2/2"); CHECK(lane(5) == 0 && lane(4) != 0); CHECK(m.e->getParameter(m.e, GUIDETAP) == 0);
        m.tap(NEXT, 1); m.run(256, false, 0); CHECK(m.text(FRAME) == "FRAME 2/2"); m.tap(CLEAR, 1); m.run(256, false, 0); m.tap(CLEAR, 1); m.run(44100, false, 0); CHECK(m.text(FRAME) == ""); CHECK(m.text(GUIDE + 5) == "");
    }
    {   // everything from the pads: record, choose takes, comp by holding, delete, undo, hand the pads back
        for (auto& o : padOwner) o = 0;
        Mpc m(make); m.beats = 16; m.run(1280, false, 0); CHECK(padMuted == 0xFFFF); CHECK(lights[0] == 0); CHECK(lights[15] != 0); const uint32_t idle = lights[12];
        auto hit = [&](int n) { pad(n, true); pad(n, false); m.run(256, false, 0); };
        hit(13); CHECK(m.e->getParameter(m.e, REC) == 1); m.run(22050, false, 0); usleep(150000); m.run(m.loop() / 2, true, 0.7f); CHECK(lights[0] == RED); CHECK(lights[12] == RED);
        m.run(2 * m.loop() + m.loop() / 2 + 1280, true, 0.7f); hit(13); m.run(1280, false, 0); CHECK(m.text(STATUS) == "3 TAKES"); CHECK(lights[12] == idle);
        CHECK(lights[2] == led(0xffc145)); CHECK(lights[0] && lights[0] != led(0xff4fa3)); CHECK(lights[3] == 0);     // the chosen take is bright, the others dim, empty lanes dark
        auto comp = [&](int c) { return (int)std::lround(m.e->getParameter(m.e, COMP + c) * 8); };
        hit(1); CHECK(comp(0) == 1 && comp(15) == 1); CHECK(lights[0] == led(0xff4fa3));
        hit(14); CHECK(m.text(STATUS) == "COMP ON: HOLD A LANE PAD"); hit(2); CHECK(comp(0) == 1); CHECK(m.text(STATUS) == "PRESS PLAY, THEN HOLD A LANE");
        const int64_t cell = m.loop() / 16; m.t = 0; m.run(4 * cell - cell / 10, true, 0); pad(2, true); m.run(3 * cell, true, 0); CHECK(lights[1] == led(0xff7a59)); pad(2, false); m.run(3 * cell, true, 0);
        const int want[] = {1, 1, 1, 1, 2, 2, 2, 1, 1}; for (int c = 0; c < 9; ++c) CHECK(comp(c) == want[c]);      // held a little early, for three cells
        m.tap(THEME, 2 / 23.0f); m.run(256, false, 0); CHECK(m.text(THEME) == "Tron"); CHECK(lights[1] == led(0x33c9ff)); m.tap(THEME, 0); m.run(256, false, 0);   // the pads follow the theme
        hit(14); hit(3); hit(9); m.run(1280, false, 0); CHECK(lights[2] == 0); CHECK(lights[9] != 0); hit(10); m.run(1280, false, 0); CHECK(lights[2] == led(0xffc145));
        {   Mpc two(make); two.run(1280, false, 0); CHECK(two.e->getParameter(two.e, PADS) == 0); two.tap(PADS, 1); two.run(256, false, 0); m.run(256, false, 0); two.run(256, false, 0);
            CHECK(two.e->getParameter(two.e, PADS) == 1); CHECK(m.e->getParameter(m.e, PADS) == 0); CHECK(padOwner[0] != 0); }     // the last one asked has them
        m.tap(PADS, 1); m.run(256, false, 0); CHECK(padMuted == 0xFFFF); hit(16); m.run(256, false, 0); CHECK(padMuted == 0); CHECK(padOwner[3] == 0); CHECK(m.e->getParameter(m.e, PADS) == 0);
        hit(13); CHECK(m.e->getParameter(m.e, REC) == 0);
        m.tap(PADS, 1); m.run(256, false, 0); CHECK(padMuted == 0xFFFF); CHECK(lights[15] != 0);                  // another screen shows: MPC has the pads, PADS stays on
        showing = false; m.run(44100, false, 0); CHECK(padMuted == 0); CHECK(padOwner[0] == 0); CHECK(lights[15] == 0); CHECK(m.e->getParameter(m.e, PADS) == 1);
        hit(13); CHECK(m.e->getParameter(m.e, REC) == 0);
        showing = true; m.run(11025 + 256, false, 0); CHECK(padMuted == 0xFFFF); CHECK(lights[15] != 0); hit(13); CHECK(m.e->getParameter(m.e, REC) == 1); hit(13);
        m.tap(PADS, 0); m.run(256, false, 0); CHECK(padOwner[0] == 0);
        for (auto& o : padOwner) o = 0;
        Mpc f(make); f.beats = 4; f.tap(REC, 1); f.run(22050, false, 0); usleep(150000); f.run(9 * f.loop() + 1280, true, 0.7f); f.tap(REC, 0); f.run(256, false, 0); f.tap(PADS, 0); f.run(256, false, 0); f.tap(PADS, 1); f.run(256, false, 0);
        CHECK(f.text(FRAME) == "FRAME 2/2"); CHECK(lights[14] != 0); pad(15, true); pad(15, false); f.run(256, false, 0); CHECK(f.text(FRAME) == "FRAME 1/2"); pad(15, true); pad(15, false); f.run(256, false, 0); CHECK(f.text(FRAME) == "FRAME 2/2");
    }
    CHECK(worst <= 32); if (std::system((std::string("ls -R '") + dir + "' | head -12; rm -rf '" + dir + "'").c_str())) {}
    dlclose(so); std::fflush(stdout);                            // MPC unloads the plugin and then exits: nothing may be left behind
    const pid_t pid = fork(); if (pid == 0) std::exit(0);
    int st = 0; waitpid(pid, &st, 0); CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    std::printf("host test: %d failed, at most %d screen updates in a block\n", fails, worst); return fails != 0;
}
