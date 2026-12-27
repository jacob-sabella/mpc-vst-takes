// Takes: loop-pass takes with lanes and comping, as an insert effect for Akai MPC (official MPC Plugin SDK).
// SPDX-License-Identifier: MIT
#include "mpc_plugin.h"
#include "engine.h"
#include "pads.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

using namespace takes;

// Parameter order is shared with tools/make_skin.py. Never reorder: MPC addresses parameters by index (params.lock).
enum {
    pLevel, pMonitor, pLoop, pStart, pLead, pNudge, pSilence, pCount, pFull, pPads, pTheme,   // settings
    pRec, pDelete, pUndo, pClear, pSave, pPick,                     // buttons
    pStatus, pInfo, pPlayhead,                                      // read-outs
    pComp, pLane = pComp + kCells, pCell = pLane + kLanes, kNumParams = pCell + kLanes * kSlices
};

static const int kBars[] = {0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32};
constexpr int kPlayFrames = kCells * 4 + 1, kLaneFrames = 4, kSliceFrames = 251;

class Takes : public mpc::Plugin {
    static mpc::PluginInfo makeInfo() {
        mpc::PluginInfo i;
        i.name = "Takes"; i.vendor = "jacob-sabella"; i.uniqueId = MPC_FOURCC('J', 's', 'T', 'k'); i.version = 10000;
        return i;
    }
    void fixed(mpc::Param p) { p.automatable = false; addParam(p); }   // MPC must not record these as automation

public:
    Takes() : Plugin(makeInfo()) {
        addParam(mpc::floatParam("level", "Comp Level", -60, 6, 0, "", 1));
        addParam(mpc::choiceParam("monitor", "Monitor", {"Auto", "Live + Comp", "Comp Only"}, 0));
        fixed(mpc::choiceParam("loop", "Length", {"MPC Loop", "1 Bar", "2 Bars", "3 Bars", "4 Bars", "6 Bars", "8 Bars", "12 Bars", "16 Bars", "24 Bars", "32 Bars"}, 0));
        fixed(mpc::intParam("start", "Start Bar", 0, 128, 0));
        fixed(mpc::choiceParam("lead", "Lead-In", {"Off", "1 Bar", "2 Bars", "3 Bars", "4 Bars"}, 0));
        fixed(mpc::floatParam("nudge", "Nudge", 0, (float)kMaxNudgeMs, 0, "", 1));
        fixed(mpc::floatParam("silence", "Skip Below", -70, -20, -50, "", 0));
        fixed(mpc::choiceParam("countin", "Count-In", {"Off", "1 Bar", "2 Bars"}, 0));
        fixed(mpc::choiceParam("full", "Stop at 8", {"Off", "On"}, 0));
        fixed(mpc::boolParam("pads", "Pads", true));
        std::vector<std::string> themes; for (const Theme& t : kTheme) themes.push_back(t.name);
        fixed(mpc::choiceParam("theme", "Theme", themes, 0));
        fixed(mpc::boolParam("rec", "Rec", false));
        fixed(mpc::boolParam("delete", "Delete Take", false));
        fixed(mpc::boolParam("undo", "Undo Delete", false));
        fixed(mpc::boolParam("clear", "Clear All", false));
        fixed(mpc::boolParam("save", "Save Comp", false));
        fixed(mpc::intParam("pick", "Pick Take", 0, kLanes, 0));
        fixed(mpc::floatParam("status", "Status", 0, 1, 0));
        fixed(mpc::floatParam("info", "Grid", 0, 1, 0));
        fixed(mpc::floatParam("playhead", "Playhead", 0, 1, 0));
        char id[24], name[24];
        for (int c = 0; c < kCells; ++c) {
            std::snprintf(id, sizeof id, "comp%d", c + 1); std::snprintf(name, sizeof name, "Cell %d", c + 1);
            fixed(mpc::intParam(id, name, 0, kLanes, 0));
        }
        for (int l = 0; l < kLanes; ++l) {
            std::snprintf(id, sizeof id, "lane%d", l + 1); std::snprintf(name, sizeof name, "Lane %d", l + 1);
            fixed(mpc::floatParam(id, name, 0, 1, 0));
        }
        for (int l = 0; l < kLanes; ++l) for (int c = 0; c < kSlices; ++c) {
            std::snprintf(id, sizeof id, "v%d_%d", l + 1, c + 1); std::snprintf(name, sizeof name, "L%d W%d", l + 1, c + 1);
            fixed(mpc::floatParam(id, name, 0, 1, 0));
        }
    }

    void prepare(double sr, int) override { sr_ = sr; e_.setSampleRate(sr); pads_.open(); }
    void reset() override { e_.stopTransport(); }

    void process(mpc::ProcessContext& ctx) override {
        // Buttons act when they go on, then go back off, so a saved project never reopens with one pressed.
        controlPads(ctx.numFrames);
        if (pressed(pDelete)) e_.deleteLane();
        if (pressed(pUndo)) e_.undoDelete();
        if (pressed(pClear)) e_.clear();
        if (pressed(pSave)) e_.saveComp();
        const int pick = getInt(pPick);
        if (pick) { e_.pickLane(pick - 1); put(pPick, getNorm(pPick, 0)); }
        for (int c = 0; c < kCells; ++c) {
            const int v = getInt(pComp + c);
            if (v != shown_[c] && v) e_.pickCell(c, v - 1);
            shown_[c] = e_.comp(c);
            if (v != shown_[c]) put(pComp + c, getNorm(pComp + c, shown_[c]));
        }

        const mpc::Transport& t = ctx.transport;
        Input in;
        in.playing = t.valid && t.playing && t.ppqValid; in.bpm = t.bpm; in.ppq = t.ppqPos;
        in.rec = getBool(pRec); in.monitor = getInt(pMonitor);
        const float db = get(pLevel);
        in.compGain = db <= -59.9f ? 0.0f : std::pow(10.0f, db / 20.0f);
        in.threshold = std::pow(10.0f, get(pSilence) / 20.0f); in.nudgeMs = get(pNudge);
        const double perBar = t.timeSigDenominator > 0 ? t.timeSigNumerator * 4.0 / t.timeSigDenominator : 4.0;
        in.countBeats = getInt(pCount) * perBar; in.barBeats = perBar; in.clickBeats = t.timeSigDenominator > 0 ? 4.0 / t.timeSigDenominator : 1;
        in.replace = !getInt(pFull);
        if (in.rec && !in.replace && e_.recordingLane() < 0 && e_.allFull()) { in.rec = false; put(pRec, 0); say(Pads::Filled); }
        section(in, t.cycleStartPpq, t.cycleEndPpq, t.ppqPos, perBar);
        const float* r = ctx.numInputs > 1 ? ctx.inputs[1] : ctx.inputs[0];
        e_.process(ctx.inputs[0], r, ctx.outputs[0], ctx.outputs[ctx.numOutputs > 1 ? 1 : 0], ctx.numFrames, in);
        show(in);
    }

    void saveExtraState(std::vector<uint8_t>& out) override {
        const std::string s = e_.saveState(); out.insert(out.end(), s.begin(), s.end());
    }
    void loadExtraState(const uint8_t* d, size_t n) override {
        for (int p : {pRec, pDelete, pUndo, pClear, pSave, pPick}) set(p, 0);
        e_.loadState(std::string(reinterpret_cast<const char*>(d), n));
    }

    bool formatValue(int i, float v, std::string& out) override {
        char b[64];
        const float plain = v;
        if (i == pLevel) { if (plain <= -59.9f) out = "Off"; else { std::snprintf(b, sizeof b, "%.1f dB", plain); out = b; } return true; }
        if (i == pNudge) { std::snprintf(b, sizeof b, "%.1f ms", plain); out = b; return true; }
        if (i == pSilence) { std::snprintf(b, sizeof b, "%.0f dB", plain); out = b; return true; }
        if (i == pStart) { const int s = (int)std::lround(plain); if (s) { std::snprintf(b, sizeof b, "Bar %d", s); out = b; } else out = "MPC Loop"; return true; }
        if (i == pStatus) {
            const int k = (int)std::lround(v * 1023), code = k / 64, n = k % 64;
            switch (code) {
                case StIdle:      out = "TAP REC, THEN PLAY"; break;
                case StArmed:     out = "ARMED: WAITING FOR LOOP START"; break;
                case StRec:       std::snprintf(b, sizeof b, "RECORDING TAKE %d", n); out = b; break;
                case StTakes:     std::snprintf(b, sizeof b, n == 1 ? "%d TAKE" : "%d TAKES", n); out = b; break;
                case StFull:      out = "ALL 8 TAKES ARE IN THE COMP"; break;
                case StLoop:      out = "LOOP LENGTH CHANGED"; break;
                case StClear:     out = "TAP CLEAR AGAIN TO CONFIRM"; break;
                case StSaved:     std::snprintf(b, sizeof b, "SAVED COMP %02d.WAV", n); out = b; break;
                case StMemory:    out = "NOT ENOUGH MEMORY"; break;
                case StDiskError: out = "COULD NOT SAVE TO DRIVE"; break;
                case StLoading:   out = "LOADING TAKES"; break;
                case StLong:      out = "LOOP TOO LONG (90 S MAX)"; break;
                case StMissing:   out = "SOME TAKE FILES ARE MISSING"; break;
                case StLead:      std::snprintf(b, sizeof b, "RECORDING IN %d", n); out = b; break;
                case StSet:
                    if (setA_ > 0) { std::snprintf(b, sizeof b, "SET MPC LOOP TO BARS %d-%d", setA_.load(), setB_.load()); out = b; }
                    else out = "MPC LOOP TOO SHORT FOR LEAD-IN";
                    break;
                case StNote:
                    out = n == Pads::NeedAddin ? "NEEDS THE PADS ADDIN 0.2" : n == Pads::CompOn ? "COMP ON: HOLD A LANE PAD"
                        : n == Pads::Filled ? "8 TAKES: DELETE ONE FOR MORE"
                        : n == Pads::CompStopped ? "PRESS PLAY, THEN HOLD A LANE" : "COMP OFF: PADS PICK TAKES";
                    break;
                default:          out = ""; break;
            }
            return true;
        }
        if (i == pInfo) {
            const int k = (int)std::lround(v * 1023) % 16;
            static const char* const t[] = {"NO LOOP", "CELL = 1/16", "CELL = 1/8", "CELL = 1 BEAT", "CELL = 2 BEATS", "CELL = 4 BEATS",
                                            "CELL = 8 BEATS", "CELL = 16 BEATS", "CELL = 32 BEATS", "CELL = 64 BEATS", ""};
            out = t[mpc::clamp(k, 0, 10)];
            if (k && secA_ > 0) {                                    // a chosen section: say which bars it is
                std::snprintf(b, sizeof b, secA_ == secB_ ? "BAR %d" : "BARS %d-%d", secA_.load(), secB_.load());
                std::string s = b;
                if (const int lead = lead_) { std::snprintf(b, sizeof b, " + %d BAR LEAD-IN", lead); s += b; }
                out = s;                                             // hosts cut texts at 31 characters
            }
            return true;
        }
        if (i >= pLane && i < pCell) {
            const int n = v > 0.01f ? e_.laneNumber(i - pLane) : 0;
            if (n > 0 && v < 0.9f) { std::snprintf(b, sizeof b, "%d", n); out = b; } else out = v >= 0.9f ? "REC" : "";
            return true;
        }
        return false;
    }

private:
    float getNorm(int i, float plain) const { return param(i).toNormalised(plain); }
    void put(int i, float norm) { if (getNormalised(i) != norm) { setNormalised(i, norm); notifyHostParameterChanged(i); } }
    bool pressed(int i) { if (!getBool(i)) return false; put(i, 0); return true; }
    // A hair above frame/(n-1), so the frame is right whether MPC rounds or truncates.
    static float frame(int f, int n) { return mpc::clamp((float)f / (n - 1) + 1e-4f, 0.0f, 1.0f); }

    void say(Pads::Note n) { note_ = n; noteLeft_ = (int64_t)(3 * sr_); }

    void controlPads(int frames) {
        if (noteLeft_ > 0) noteLeft_ -= frames;
        bool on = getBool(pPads);
        const bool asked = on && !padsOn_ && !fresh_;            // tapped on, or a project that had them
        if (on && !pads_.available()) { if (asked) say(Pads::NeedAddin); on = false; }
        else if (on && (asked || pads_.free())) pads_.take();
        else if (on && !pads_.mine()) on = false;                 // another Takes has them now
        fresh_ = false; padsOn_ = on;
        const Pads::Actions a = pads_.run(e_, on, getBool(pRec), frames, sr_, getInt(pTheme));
        if (a.rec) put(pRec, getBool(pRec) ? 0.0f : 1.0f);
        if (a.save) e_.saveComp();
        if (a.note) say(a.note);
        if (a.off) on = padsOn_ = false;                          // let go in the next block
        put(pPads, on ? 1.0f : 0.0f);
    }

    // Which part of MPC's loop takes are made of. MPC plugins cannot set the loop, so when it does not go around the
    // section and its lead-in the screen says which bars to loop.
    void section(Input& in, double c0, double c1, double ppq, double perBar) {
        const int bars = kBars[getInt(pLoop)], startBar = getInt(pStart), lead = getInt(pLead);
        const bool cycle = c1 > c0;
        double a = 0, len = 0; int needA = 0, needB = 0; bool ask = false;
        if (perBar > 0 && (startBar || lead)) {
            a = startBar ? (startBar - 1) * perBar : c0 + lead * perBar;
            len = bars ? bars * perBar : c1 - a;
            const double from = std::max(0.0, a - lead * perBar);
            const bool room = len > 1e-6;
            if (startBar) { needA = bar(from, perBar); needB = bar(a + (bars ? len : perBar) - 1e-3, perBar); }
            const bool inside = cycle && room && a >= c0 - 1e-6 && a + len <= c1 + 1e-6;
            ask = !inside || from < c0 - 1e-6;
            in.loopValid = inside;                                   // without its lead-in the section still records
            in.cycleStart = c0; in.cycleBeats = c1 - c0;
        } else if (bars == 0) { a = c0; len = c1 - c0; in.loopValid = cycle; }
        else if (perBar > 0) {
            len = bars * perBar; in.loopValid = true;
            const double from = cycle && ppq >= c0 ? c0 : 0;
            a = from + std::floor((ppq - from + 1e-9) / len) * len;
        }
        in.loopStart = a; in.loopBeats = in.loopValid ? len : 0;
        const bool shown = in.loopValid && (startBar || lead);
        const int now[6] = {ask, needA, needB, shown ? bar(a, perBar) : 0, shown ? bar(a + len - 1e-3, perBar) : 0, lead};
        if (!std::equal(now, now + 6, was_)) {
            std::copy(now, now + 6, was_); ask_ = ask; setA_ = needA; setB_ = needB; secA_ = now[3]; secB_ = now[4]; lead_ = lead;
            serial_ = (serial_ + 1) % 63;                            // MPC reads a text again only when its value changes
        }
    }
    static int bar(double ppq, double perBar) { return (int)std::floor(ppq / perBar + 1e-6) + 1; }

    // Send at most a few changes to MPC's screen per block, taking turns.
    void show(const Input& in) {
        int code, n; e_.status(code, n);
        if (ask_ && (code == StIdle || code == StArmed || code == StTakes || code == StLoop)) { code = StSet; n = serial_; }
        if (noteLeft_ > 0 && code != StRec && code != StClear) { code = StNote; n = note_; }
        put(pStatus, (code * 64 + (n > 63 ? 63 : n)) / 1023.0f);
        put(pPlayhead, frame(e_.playhead(), kPlayFrames));
        int g = 0; if (in.loopValid) { g = 1; for (double u = 0.25; u < e_.cellBeats() && g < 9; u *= 2) ++g; }
        put(pInfo, (g + 16 * serial_) / 1023.0f);
        const int total = kLanes + kLanes * kSlices;
        for (int k = 0, sent = 0; k < total && sent < 6; ++k) {
            const int i = turn_; turn_ = (turn_ + 1) % total;
            const float v = i < kLanes ? frame(e_.laneFrame(i), kLaneFrames)
                                       : frame(e_.sliceFrame((i - kLanes) / kSlices, (i - kLanes) % kSlices), kSliceFrames);
            if (getNormalised(pLane + i) != v) { put(pLane + i, v); ++sent; }
        }
    }

    Engine e_;
    Pads pads_;
    double sr_ = 44100;
    bool fresh_ = true, padsOn_ = false;
    int note_ = 0;
    int64_t noteLeft_ = 0;
    int shown_[kCells] = {};
    int turn_ = 0, serial_ = 0, was_[6] = {};
    bool ask_ = false;
    std::atomic<int> setA_{0}, setB_{0}, secA_{0}, secB_{0}, lead_{0};   // for the texts, read on MPC's screen thread
};

MPC_PLUGIN_ENTRY(Takes)
