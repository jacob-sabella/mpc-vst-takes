// Takes: loop-pass takes with lanes and comping, as an insert effect for Akai MPC (official MPC Plugin SDK).
// SPDX-License-Identifier: MIT
#include "mpc_plugin.h"
#include "engine.h"
#include "pads.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

using namespace takes;

#ifdef __linux__
// Zig links the device builds without the start files that run a library's exit handlers when it is unloaded. One left behind
// makes MPC jump into the unloaded plugin when it exits, which New Project does on MPC OS 3.11. Harmless when run twice.
extern "C" void __cxa_finalize(void*);
extern "C" __attribute__((visibility("hidden"))) void* __dso_handle;
__attribute__((destructor)) static void runExitHandlers() { __cxa_finalize(&__dso_handle); }
#endif

constexpr int kBarsShown = 16, kPages = 8, kMaxBars = 32, kMaxLead = 4;    // the LOOP page: bars on screen, screens

// Parameter order is shared with tools/make_skin.py. Never reorder: MPC addresses parameters by index (params.lock).
enum {
    pLevel, pMonitor, pLoop, pStart, pLead, pNudge, pSilence, pCount, pFull, pPads, pTheme,   // settings
    pRec, pDelete, pUndo, pClear, pSave, pPick,                     // buttons
    pStatus, pInfo, pPlayhead,                                      // read-outs
    pComp, pLane = pComp + kCells, pCell = pLane + kLanes, pAfter = pCell + kLanes * kSlices,
    pBars = pAfter, pEdit, pTap, pPage, pFollow, pLoopHead, pUntil, pRange, pHint, pBar,      // the LOOP page
    pWhenFull = pBar + kBarsShown, pPrev, pNext, pFrame, pGuideTap, pGuide,                   // frames
    kNumParams = pGuide + kCells
};

static const int kLength[] = {0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32};
constexpr int kPlayFrames = kCells * 4 + 1, kLaneFrames = 4, kSliceFrames = 251, kHeadFrames = kBarsShown * 4 + 1, kBarFrames = 12, kGuideFrames = 2 * kThemes * kLanes + 2;

class Takes : public mpc::Plugin {
    static mpc::PluginInfo makeInfo() {
        mpc::PluginInfo i;
        i.name = "Takes"; i.vendor = "jacob-sabella"; i.uniqueId = MPC_FOURCC('J', 's', 'T', 'k'); i.version = 10102;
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
        fixed(mpc::intParam("bars", "Bars", 0, kMaxBars, 0));                // replaces "Length", which had only ten sizes
        fixed(mpc::choiceParam("edit", "Next Tap", {"First Bar", "Last Bar", "Lead-In"}, 0));
        fixed(mpc::intParam("tap", "Tap Bar", 0, kBarsShown, 0));
        fixed(mpc::intParam("page", "Bar Page", 0, kPages - 1, 0));
        fixed(mpc::boolParam("follow", "Follow MPC Loop", false));
        fixed(mpc::floatParam("loophead", "Loop Position", 0, 1, 0));
        fixed(mpc::floatParam("until", "Until Recording", 0, 1, 0));
        fixed(mpc::floatParam("range", "Recorded Bars", 0, 1, 0));
        fixed(mpc::floatParam("hint", "Hint", 0, 1, 0));
        for (int b = 0; b < kBarsShown; ++b) {
            std::snprintf(id, sizeof id, "bar%d", b + 1); std::snprintf(name, sizeof name, "Bar %d", b + 1);
            fixed(mpc::floatParam(id, name, 0, 1, 0));
        }
        fixed(mpc::choiceParam("whenfull", "When Full", {"New Frame", "Replace", "Stop"}, 0));    // replaces "Stop at 8"
        fixed(mpc::boolParam("prev", "Previous Frame", false));
        fixed(mpc::boolParam("next", "Next Frame", false));
        fixed(mpc::floatParam("frame", "Frame", 0, 1, 0));
        fixed(mpc::intParam("guidetap", "Show Cell", 0, kCells, 0));
        for (int c = 0; c < kCells; ++c) {
            std::snprintf(id, sizeof id, "guide%d", c + 1); std::snprintf(name, sizeof name, "Guide %d", c + 1);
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
        if (pressed(pPrev)) e_.setView(e_.view() - 1);
        if (pressed(pNext) && e_.view() + 1 < e_.usedFrames()) e_.setView(e_.view() + 1);
        if (const int c = getInt(pGuideTap)) { if (const int t = e_.compTake(c - 1)) e_.setView((t - 1) / kLanes); setPlain(pGuideTap, 0); }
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
        if (getInt(pFull)) { setPlain(pWhenFull, 2); setPlain(pFull, 0); }           // a 1.0 project
        const int whenFull = getInt(pWhenFull);
        in.frames = whenFull == 0; in.replace = whenFull == 1;
        if (in.rec && !in.replace && !e_.recording() && e_.allFull()) { in.rec = false; put(pRec, 0); say(Pads::Filled); }
        loopTaps(perBar);
        section(in, t.cycleStartPpq, t.cycleEndPpq, t.ppqPos, perBar);
        const float* r = ctx.numInputs > 1 ? ctx.inputs[1] : ctx.inputs[0];
        e_.process(ctx.inputs[0], r, ctx.outputs[0], ctx.outputs[ctx.numOutputs > 1 ? 1 : 0], ctx.numFrames, in);
        show(in);
        showLoop(in, t.cycleStartPpq, t.cycleEndPpq, perBar);
    }

    void saveExtraState(std::vector<uint8_t>& out) override {
        const std::string s = e_.saveState(); out.insert(out.end(), s.begin(), s.end());
    }
    void loadExtraState(const uint8_t* d, size_t n) override {
        for (int p : {pRec, pDelete, pUndo, pClear, pSave, pPick, pTap, pFollow, pEdit, pPrev, pNext, pGuideTap}) set(p, 0);
        e_.loadState(std::string(reinterpret_cast<const char*>(d), n));
    }

    bool formatValue(int i, float v, std::string& out) override {
        if (onScreenThread()) asked_.store(true, std::memory_order_relaxed);
        char b[64];
        const float plain = v;
        if (i == pLevel) { if (plain <= -59.9f) out = "Off"; else { std::snprintf(b, sizeof b, "%.1f dB", plain); out = b; } return true; }
        if (i == pNudge) { std::snprintf(b, sizeof b, "%.1f ms", plain); out = b; return true; }
        if (i == pSilence) { std::snprintf(b, sizeof b, "%.0f dB", plain); out = b; return true; }
        if (i == pStart) { const int s = (int)std::lround(plain); if (s) { std::snprintf(b, sizeof b, "Bar %d", s); out = b; } else out = "MPC Loop"; return true; }
        if (i == pStatus) {
            const int k = (int)std::lround(v * 16383), code = k / 1024, n = k % 1024;
            switch (code) {
                case StIdle:      out = "TAP REC, THEN PLAY"; break;
                case StArmed:     out = "ARMED: WAITING FOR LOOP START"; break;
                case StRec:       std::snprintf(b, sizeof b, "RECORDING TAKE %d", n); out = b; break;
                case StTakes:     std::snprintf(b, sizeof b, n == 1 ? "%d TAKE" : "%d TAKES", n); out = b; break;
                case StFull:      out = "ALL TAKES ARE IN THE COMP"; break;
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
                        : n == Pads::Filled ? "FULL: DELETE ONE FOR MORE"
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
        if (i == pFrame) {
            const int k = (int)std::lround(v * 63);
            if (k >= kFrames) { std::snprintf(b, sizeof b, "FRAME %d/%d", k % kFrames + 1, k / kFrames + 1); out = b; } else out = "";
            return true;
        }
        if (i >= pGuide && i < pGuide + kCells) {                     // the number of the frame, hidden in what is left of the value
            const float step = 1.0f / (kGuideFrames - 1); const int n = (int)std::lround((v - std::floor(v / step) * step - 1e-4f) / kGuideText);
            if (v > step && n > 0) { std::snprintf(b, sizeof b, "%d", n); out = b; } else out = "";
            return true;
        }
        if (i == pBars) { const int n = (int)std::lround(plain); if (n) { std::snprintf(b, sizeof b, n == 1 ? "%d Bar" : "%d Bars", n); out = b; } else out = "MPC Loop"; return true; }
        if (i == pUntil) {                                           // beats to go, or where in the section it is
            const int k = (int)std::lround(v * 4095), n = k % 1024, per = perBeat_; const char* rec = k >= 2048 ? "REC " : "";
            if (!k) out = "";
            else if (k & 1024) { std::snprintf(b, sizeof b, "%s%d.%d", rec, n / per + 1, n % per + 1); out = b; }
            else { std::snprintf(b, sizeof b, "-%d", n); out = b; }
            return true;
        }
        if (i == pRange) {
            const int a = rangeA_, z = rangeB_, lead = rangeLead_;
            if (!a) { out = "MPC IS NOT LOOPING"; return true; }
            std::snprintf(b, sizeof b, a == z ? "BAR %d" : "BARS %d-%d", a, z); out = b;
            if (lead) { std::snprintf(b, sizeof b, " + %d LEAD-IN", lead); out += b; }
            return true;
        }
        if (i == pHint) {
            static const char* const t[] = {"TAP THE FIRST BAR TO RECORD", "NOW TAP THE LAST BAR", "TAP WHERE THE LEAD-IN STARTS", "CLICKS: RECORDS EVERY 2ND PASS"};
            out = t[mpc::clamp((int)std::lround(v * 3), 0, 3)]; return true;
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

    // One cell of the comp guide: a picture per theme and lane, again for takes of other frames, and a small extra for the
    // frame's number, so the text changes with it.
    static constexpr float kGuideText = 1.2e-4f;
    float guide(int c) const {
        const int t = c < e_.cells() ? e_.compTake(c) - 1 : -1; if (t < 0) return 0;
        const int f = t / kLanes, k = 1 + getInt(pTheme) * kLanes + t % kLanes + (f == e_.view() ? 0 : kThemes * kLanes);
        return (float)k / (kGuideFrames - 1) + 1e-4f + (e_.usedFrames() > 1 ? (f + 1) * kGuideText : 0);
    }

    void say(Pads::Note n) { note_ = n; noteLeft_ = (int64_t)(3 * sr_); }

    // MPC never says whether the plugin's screen is showing. But told that a value changed, its screen thread asks for the
    // value's text only while the screen shows, so the status is announced four times a second and a missing answer means the
    // screen is gone. Other threads ask too (the Commander addin reads every text), so only MPC's first thread counts.
    static bool onScreenThread() {
#ifdef __linux__
        static thread_local const bool first = syscall(SYS_gettid) == getpid();
        return first;
#else
        return true;
#endif
    }
    bool screenShowing(int frames, bool on) {                     // audio thread
        if (!on) { askLeft_ = 0; unanswered_ = 0; asked_.store(false, std::memory_order_relaxed); return onScreen_ = false; }
        if (asked_.exchange(false, std::memory_order_relaxed)) { onScreen_ = true; unanswered_ = 0; }
        if ((askLeft_ -= frames) > 0) return onScreen_;
        askLeft_ = (int64_t)(sr_ / 4);
        if (++unanswered_ > 2) onScreen_ = false;
        notifyHostParameterChanged(pStatus);
        if (asked_.exchange(false, std::memory_order_relaxed)) { onScreen_ = true; unanswered_ = 0; }   // a host that answers at once
        return onScreen_;
    }

    void controlPads(int frames) {
        if (noteLeft_ > 0) noteLeft_ -= frames;
        bool on = getBool(pPads);
        const bool asked = on && !padsOn_ && !fresh_;            // tapped on, or a project that had them
        if (on && !pads_.available()) { if (asked) say(Pads::NeedAddin); on = false; }
        else if (on && (asked || pads_.free())) pads_.take();
        else if (on && !pads_.mine()) on = false;                 // another Takes has them now
        fresh_ = false; padsOn_ = on;
        // PADS stays on while another screen shows, but MPC has its pads and their colours back until Takes shows again.
        const Pads::Actions a = pads_.run(e_, screenShowing(frames, on) && on, getBool(pRec), frames, sr_, getInt(pTheme));
        if (a.rec) put(pRec, getBool(pRec) ? 0.0f : 1.0f);
        if (a.save) e_.saveComp();
        if (a.note) say(a.note);
        if (a.off) on = padsOn_ = false;                          // let go in the next block
        put(pPads, on ? 1.0f : 0.0f);
    }

    // Which part of MPC's loop takes are made of. MPC plugins cannot set the loop, so when it does not go around the
    // section and its lead-in the screen says which bars to loop.
    void section(Input& in, double c0, double c1, double ppq, double perBar) {
        const int bars = getInt(pBars), startBar = getInt(pStart), lead = getInt(pLead);
        const bool cycle = c1 > c0;
        double a = 0, len = 0; int needA = 0, needB = 0; bool ask = false;
        wantA_ = wantB_ = wantFrom_ = 0;
        if (perBar > 0 && (startBar || lead)) {
            a = startBar ? (startBar - 1) * perBar : c0 + lead * perBar;
            len = bars ? bars * perBar : c1 - a;
            const double from = std::max(0.0, a - lead * perBar);
            const bool room = len > 1e-6;
            if (startBar) { needA = bar(from, perBar); needB = bar(a + (bars ? len : perBar) - 1e-3, perBar); }
            const bool inside = cycle && room && a >= c0 - 1e-6 && a + len <= c1 + 1e-6;
            ask = !inside || from < c0 - 1e-6;
            wantA_ = a; wantB_ = room ? a + len : a + perBar; wantFrom_ = from;
            in.loopValid = inside;                                   // without its lead-in the section still records
            in.cycleStart = c0; in.cycleBeats = c1 - c0;
        } else if (bars == 0) { a = c0; len = c1 - c0; in.loopValid = cycle; }
        else if (perBar > 0) {
            len = bars * perBar; in.loopValid = true;
            const double from = cycle && ppq >= c0 ? c0 : 0;
            a = from + std::floor((ppq - from + 1e-9) / len) * len;
        }
        in.loopStart = a; in.loopBeats = in.loopValid ? len : 0;
        if (wantB_ <= wantA_ && in.loopValid) { wantA_ = wantFrom_ = a; wantB_ = a + len; }
        const bool shown = in.loopValid && (startBar || lead);
        const int now[6] = {ask, needA, needB, shown ? bar(a, perBar) : 0, shown ? bar(a + len - 1e-3, perBar) : 0, lead};
        if (!std::equal(now, now + 6, was_)) {
            std::copy(now, now + 6, was_); ask_ = ask; setA_ = needA; setB_ = needB; secA_ = now[3]; secB_ = now[4]; lead_ = lead;
            serial_ = (serial_ + 1) % 63;                            // MPC reads a text again only when its value changes
        }
    }
    // The LOOP page: a tap on a bar sets the first bar, then the last one, or where the lead-in starts.
    void loopTaps(double perBar) {
        if (const int old = getInt(pLoop)) { setPlain(pBars, kLength[old]); setPlain(pLoop, 0); }      // a 1.0 project
        if (pressed(pFollow)) { for (int p : {pStart, pBars, pLead, pEdit}) setPlain(p, 0); }
        const int first = rangeA_, last = rangeB_;                    // as shown on the screen
        if (!getInt(pStart) && first != follow_) { follow_ = first; if (first) setPlain(pPage, mpc::clamp((first - 1) / kBarsShown, 0, kPages - 1)); }
        const int k = getInt(pTap); if (!k || perBar <= 0) return;
        setPlain(pTap, 0);
        const int b = getInt(pPage) * kBarsShown + k, edit = getInt(pEdit);
        if (edit == 0) {
            setPlain(pStart, b);
            if (getInt(pBars)) setPlain(pBars, last >= b && last - b < kMaxBars ? last - b + 1 : 1);
            else if (!first || last < b) setPlain(pBars, 1);         // else up to the end of MPC's loop
            setPlain(pEdit, 1);
        } else if (edit == 1) {
            const int from = getInt(pStart) ? getInt(pStart) : first ? first : b;
            setPlain(pStart, std::min(from, b)); setPlain(pBars, std::min(std::abs(b - from) + 1, kMaxBars));
            setPlain(pEdit, 0);
        } else {
            const int from = getInt(pStart) ? getInt(pStart) : first;
            if (from) {
                if (!getInt(pStart)) { setPlain(pStart, from); if (last >= from) setPlain(pBars, std::min(last - from + 1, kMaxBars)); }
                setPlain(pLead, mpc::clamp(from - b, 0, kMaxLead));
            }
            setPlain(pEdit, 0);
        }
    }
    void setPlain(int i, int v) { put(i, getNorm(i, (float)v)); }

    void showLoop(const Input& in, double c0, double c1, double perBar) {
        if (perBar <= 0) return;
        const bool cycle = c1 > c0, any = wantB_ > wantA_;
        const int now[4] = {any ? bar(wantA_, perBar) : 0, any ? bar(wantB_ - 1e-3, perBar) : 0, any ? (int)std::lround((wantA_ - wantFrom_) / perBar) : 0, (int)std::lround(perBar / in.clickBeats)};
        if (!std::equal(now, now + 4, wasRange_)) {
            std::copy(now, now + 4, wasRange_); rangeA_ = now[0]; rangeB_ = now[1]; rangeLead_ = now[2]; perBeat_ = std::max(1, now[3]);
            rangeSerial_ = rangeSerial_ % 63 + 1;
        }
        put(pRange, rangeSerial_ / 63.0f);
        // The engine clicks through the last beats before the section, going round MPC's loop if it has to.
        const double beats = in.loopBeats, a = in.loopStart, whole = in.cycleBeats > beats + 1e-6 ? in.cycleBeats : beats;
        const double w0 = whole > beats ? in.cycleStart : a, count = in.loopValid ? std::min(in.countBeats, whole) : 0;
        auto after = [&](double p) { double d = std::fmod(p - a, whole); return d < -1e-9 ? d + whole : std::max(0.0, d); };   // beats since the section's start
        const int page = getInt(pPage);
        for (int i = 0; i < kBarsShown; ++i) {
            const double p = (page * kBarsShown + i) * perBar, mid = p + perBar / 2;
            const int kind = !any ? 0 : mid > wantA_ && mid < wantB_ ? 2 : mid > wantFrom_ && mid < wantA_ ? 1 : 0;
            const bool loops = cycle && mid > c0 && mid < c1;
            const bool clicks = count > 0 && mid > w0 && mid < w0 + whole && after(mid) >= whole - count;
            put(pBar + i, frame(kind + 3 * loops + 6 * clicks, kBarFrames));
        }
        const bool half = count > whole - beats + 1e-6;               // no room for the clicks outside the section
        const int edit = getInt(pEdit);
        put(pHint, (edit == 0 && half ? 3 : edit) / 3.0f);
        int head = 0, until = 0;
        if (in.playing) {
            const int q = (int)std::floor((in.ppq / perBar - page * kBarsShown) * 4 + 1e-6);
            if (in.ppq >= 0 && q >= 0 && q < kBarsShown * 4) head = q + 1;
        }
        if (in.playing && in.loopValid && whole > 0 && in.ppq >= w0 - 1e-6 && in.ppq < w0 + whole + 1e-6) {
            const double d = after(in.ppq); const bool rec = e_.recording();
            if (d < beats && (rec || !in.rec)) until = 1024 + std::min(1023, (int)(d / in.clickBeats + 1e-6)) + (rec ? 2048 : 0);
            else until = mpc::clamp((int)std::ceil((whole - d) / in.clickBeats - 1e-6), 1, 1023);
        }
        put(pLoopHead, frame(head, kHeadFrames)); put(pUntil, until / 4095.0f);
    }

    static int bar(double ppq, double perBar) { return (int)std::floor(ppq / perBar + 1e-6) + 1; }

    // Send at most a few changes to MPC's screen per block, taking turns.
    void show(const Input& in) {
        int code, n; e_.status(code, n);
        if (ask_ && (code == StIdle || code == StArmed || code == StTakes || code == StLoop)) { code = StSet; n = serial_; }
        if (noteLeft_ > 0 && code != StRec && code != StClear) { code = StNote; n = note_; }
        put(pStatus, (code * 1024 + std::min(n, 1023)) / 16383.0f);
        put(pPlayhead, frame(e_.playhead(), kPlayFrames));
        int g = 0; if (in.loopValid) { g = 1; for (double u = 0.25; u < e_.cellBeats() && g < 9; u *= 2) ++g; }
        put(pInfo, (g + 16 * serial_) / 1023.0f);
        put(pFrame, (e_.view() + kFrames * (e_.usedFrames() - 1)) / 63.0f);
        const int lanes = kLanes + kLanes * kSlices, total = lanes + kCells;
        for (int k = 0, sent = 0; k < total && sent < 6; ++k) {
            const int i = turn_; turn_ = (turn_ + 1) % total;
            const float v = i >= lanes ? guide(i - lanes)
                          : i < kLanes ? (e_.laneFrame(i) ? frame(e_.laneFrame(i), kLaneFrames) - e_.view() * 1e-5f : 0)   // MPC reads the number again when the value changes
                                       : frame(e_.sliceFrame((i - kLanes) / kSlices, (i - kLanes) % kSlices), kSliceFrames);
            const int p = i >= lanes ? pGuide + i - lanes : pLane + i;
            if (getNormalised(p) != v) { put(p, v); ++sent; }
        }
    }

    Engine e_;
    Pads pads_;
    double sr_ = 44100;
    bool fresh_ = true, padsOn_ = false, onScreen_ = false;
    std::atomic<bool> asked_{false};                                 // MPC's screen thread asked for a text
    int64_t askLeft_ = 0; int unanswered_ = 0;
    int note_ = 0;
    int64_t noteLeft_ = 0;
    int shown_[kCells] = {};
    int turn_ = 0, serial_ = 0, was_[6] = {};
    double wantA_ = 0, wantB_ = 0, wantFrom_ = 0;                    // the section as set, also when MPC does not loop it, in beats
    int wasRange_[4] = {-1}, rangeSerial_ = 0, follow_ = 0;
    bool ask_ = false;
    std::atomic<int> setA_{0}, setB_{0}, secA_{0}, secB_{0}, lead_{0}, rangeA_{0}, rangeB_{0}, rangeLead_{0}, perBeat_{4};   // for the texts, read on MPC's screen thread
};

MPC_PLUGIN_ENTRY(Takes)
