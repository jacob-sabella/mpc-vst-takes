// Takes engine: records every loop pass into its own lane and plays a comp of them.
// SPDX-License-Identifier: MIT
//
// Threads: process() runs on the audio thread and never allocates, locks or touches files. A worker thread allocates
// lanes, writes takes to disk and reads them back. A lane is handed over through its atomic state:
//
//   Empty  -(worker: buffer ready)->  Ready  -(audio)->  Rec  -(audio)->  Full  -(audio: delete)->  Trash
//   Trash  -(audio: undo)->  Full        Trash -(worker: needs the slot)->  Drop        any -(audio)->  Drop
//   Drop   -(worker: buffer freed)->  Empty
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <vector>

namespace takes {

constexpr int kLanes = 8, kCells = 16;
constexpr int kFrames = 8, kTakes = kFrames * kLanes;   // takes are kept in frames of eight; the screen shows one frame at a time
constexpr int kPoints = 4;            // loudness points per cell for the waveform
constexpr int kSlices = kCells * 2;   // the waveform is drawn in slices of two points that share their edges
constexpr int kFade = 128;            // 3 ms at 44.1 kHz: every switch between takes is crossfaded
constexpr double kMaxSeconds = 90.0;  // longest loop pass
constexpr double kMaxNudgeMs = 50.0;

enum LaneState { Empty, Ready, Rec, Full, Trash, Drop };
enum Monitor { MonAuto, MonBoth, MonComp };

struct Lane {
    std::atomic<int> st{Empty};
    float* buf = nullptr;             // interleaved stereo
    std::atomic<int> cap{0};          // frames
    int from = 0;                     // recorded range, in frames from the loop start (`to` can run past the loop: the tail)
    std::atomic<int> to{0};
    double spb = 0;                   // frames per beat when recorded
    int number = 0;
    uint32_t uid = 0;
    std::atomic<bool> closed{false};  // nothing more will be written: safe to save
    std::atomic<bool> saved{false};
    std::atomic<bool> stored{false};  // its file is on the drive, and `file` is this take's
    float pk[kCells * kPoints] = {};
    std::string file;                 // worker, under Engine::mu_
};

struct Input {                        // one block's settings and transport
    bool playing = false, rec = false, loopValid = false;
    double ppq = 0, loopStart = 0, loopBeats = 0, bpm = 120;   // loopStart, loopBeats: the section takes are made of
    double cycleStart = 0, cycleBeats = 0;                     // MPC's loop around it (lead-in included); 0 beats: the same as the section
    int monitor = MonAuto;
    double countBeats = 0, barBeats = 4, clickBeats = 1;       // count-in before every take (0: none), its bar and click spacing
    bool replace = true;                                       // all lanes full: a new take replaces the oldest one
    bool frames = false;                                       // all lanes full: a new frame of lanes
    float compGain = 1.0f, threshold = 0.001f, nudgeMs = 0;
};

enum Status { StIdle, StArmed, StRec, StTakes, StFull, StLoop, StClear, StSaved, StMemory, StDiskError, StLoading, StLong, StMissing, StLead, StSet, StNote };

class Engine {
public:
    Engine();
    ~Engine();
    void setSampleRate(double sr) { sr_ = sr; }
    void process(const float* inL, const float* inR, float* outL, float* outR, int n, const Input& in);
    void stopTransport();                          // audio thread, or while no audio runs

    // Actions (audio thread). Lanes are those of the frame on screen.
    bool pickCell(int cell, int lane);             // false: that lane has nothing there
    void pickLane(int lane);
    void deleteLane();
    void undoDelete();
    void clear();                                  // first call arms it, a second within 3 s clears
    void saveComp() { saveReq_.store(true); }

    // What the screen shows (audio thread)
    int comp(int c) const { const int k = compTake(c) - 1; return k >= 0 && k / kLanes == view_ ? k % kLanes + 1 : 0; }   // lane + 1; 0: none in this frame
    int compTake(int c) const { return comp_[c].load(std::memory_order_relaxed); }      // 1 + frame * kLanes + lane
    int view() const { return view_; }             // the frame on screen
    void setView(int f);
    int usedFrames() const;                        // up to the last one with a take; at least 1
    bool anyTake() const { return newest() >= 0; }
    bool recording() const { return rec_ >= 0; }
    int recordingLane() const { return rec_; }     // of all frames
    int cells() const { return nCells_; }
    double cellBeats() const { return cellBeats_; }
    int sliceFrame(int lane, int slice) const;     // 0 empty, 1 + 25a + 5b + c not playing, + 125 in the comp (levels 0..4)
    int laneFrame(int lane) const;                 // 0 empty, 1 take, 2 selected, 3 recording
    int playhead() const { return playhead_; }     // 0 stopped, else 1 + quarter cells
    void status(int& code, int& number) const;
    int laneNumber(int l) const { return lanes_[view_ * kLanes + l].number; }
    int cellNow() const { return playhead_ ? (playhead_ - 1) / 4 : -1; }           // -1: stopped, or outside the section
    bool cellEnding() const { return playhead_ && (playhead_ - 1) % 4 == 3; }      // in the last quarter of it
    int soundingLane() const { const int c = cellNow(); const int k = c < 0 || rec_ >= 0 ? -1 : compTake(c) - 1; return k >= 0 && full(k) ? inView(k) : -1; }
    int selectedLane() const { return inView(sel_); }
    bool clearing() const { return clearAt_ >= 0 && now_ - clearAt_ < (int64_t)(3 * sr_); }   // waiting for the second tap
    bool allFull() const { for (int l = 0; l < limit_; ++l) if (!full(l)) return false; return true; }
    bool canUndo() const { return undoLane_ >= 0 && lanes_[undoLane_].st.load(std::memory_order_acquire) == Trash; }

    std::string saveState();                       // UI thread
    void loadState(const std::string& s);          // UI thread
    bool idle();                                   // tests: the worker has nothing left to do
    void catchUp() const;                          // tests: waits until the worker has looked again and found nothing to do
    static inline std::atomic<int> pollUs{5000};   // how often the worker looks; tests run faster than real time

    const Lane& lane(int l) const { return lanes_[l]; }        // of all frames
    std::string lastExport();

private:
    bool full(int l) const { return lanes_[l].st.load(std::memory_order_acquire) == Full; }
    bool covers(int l, int c) const;
    int newest() const;
    int inView(int t) const { return t >= 0 && t / kLanes == view_ ? t % kLanes : -1; }
    void follow(int take);                         // the screen goes along when recording moves to another frame
    void silence() { for (int a = 0; a < sounding_; ++a) { g_[act_[a]] = 0; on_[act_[a]] = false; } sounding_ = 0; }
    void sound(int t) { if (!on_[t]) { on_[t] = true; act_[sounding_++] = t; } }
    int landing() const;                           // the lane a take recorded in the spare goes to; -1: none may be replaced
    void land();
    float click(const Input& in, int left) const;
    const Lane& shown(int l) const { return rec_ == kTakes && l == target_ ? lanes_[kTakes] : lanes_[l]; }
    void begin(int pos, int len);
    void finish(int len, bool wrapped);
    void endTail();
    static void grid(double beats, double& cellBeats, int& cells);
    void layout(double beats) { grid(beats, cellBeats_, nCells_); }
    void dropAll();
    float laneSample(int l, double beat, double past, int nudge, int ch) const;

    static void* workerEntry(void* self);
    void worker();
    bool step();
    bool writeLane(Lane& l);
    bool exportComp();
    void doLoad();

    // The last one is a spare the screen never shows. With all lanes full a take is recorded there and changes places with
    // the oldest one when it is done, so a silent or stopped pass costs nothing.
    Lane lanes_[kTakes + 1];
    std::atomic<int> view_{0}, limit_{kLanes};     // limit_: how many takes there may be now
    int recFrame_ = 0;
    std::atomic<int> pins_{0};                     // > 0: threads reading lanes; -1: the audio thread is exchanging two
    struct Pin {
        std::atomic<int>& n;
        explicit Pin(std::atomic<int>& p) : n(p) { for (;;) { int v = n.load(); if (v >= 0 && n.compare_exchange_weak(v, v + 1)) return; sched_yield(); } }
        ~Pin() { --n; }
    };
    std::atomic<bool> replace_{true};
    int target_ = -1; bool landing_ = false;
    bool counted_ = false, begin_ = false;         // the count-in ran before this pass; this pass may be recorded
    int countLeft_ = 0;                            // beats until recording, while the clicks play
    std::atomic<int> comp_[kCells];
    std::atomic<double> sr_{44100};
    double beats_ = 0, spb_ = 0;                   // the session's loop
    double cellBeats_ = 1;
    int nCells_ = kCells;
    std::atomic<bool> edited_{false};
    std::atomic<int> count_{0};
    std::atomic<double> sessBeats_{0};
    int sel_ = -1, undoLane_ = -1;
    int undoComp_[kCells] = {}; double undoBeats_ = 0;

    int pos_ = 0, len_ = 0, playhead_ = 0;         // pos_ counts from the section start; [len_, period) is outside it
    int leadBeats_ = 0;                            // beats until the section starts, while outside it
    bool was_ = false, resync_ = false, compatible_ = true, loopOk_ = true, starved_ = false, wasRec_ = false;
    int rec_ = -1, tail_ = -1, recCell_ = -1;
    float recPeak_ = 0;
    int headRamp_ = kFade, tailLane_ = -1, tailCell_ = 0;
    float g_[kTakes] = {}, gLive_ = 1;             // each take's gain; act_ lists the ones that may sound
    int act_[kTakes] = {}, sounding_ = 0; bool on_[kTakes] = {};
    int64_t clearAt_ = -1, now_ = 0;
    float thr_ = 0.001f;
    bool armed_ = false, tooLong_ = false, lowMem_ = false;
    std::atomic<int> nudgeSaved_{0};

    std::atomic<int> want_{0};                     // frames the next take needs; 0 = not recording
    std::atomic<bool> saveReq_{false}, flush_{false}, apply_{false}, quit_{false}, busy_{false}, loading_{false};
    std::atomic<unsigned> rounds_{0};              // times the worker found nothing to do
    std::atomic<int> note_{0}, noteNo_{0};         // last message from the worker (a Status)
    int noteSeen_ = 0; int64_t noteAt_ = 0;
    std::atomic<int> noteSerial_{0};
    void say(int code, int number = 0) { note_ = code; noteNo_ = number; noteSerial_++; }

    std::mutex mu_;                                // UI thread and worker only, never the audio thread
    std::string pending_, session_, export_;
    bool hasPending_ = false;
    int loadComp_[kCells] = {}, loadCount_ = 0, loadView_ = 0; double loadBeats_ = 0; bool loadEdited_ = false;
    int exports_ = 0;
    pthread_t thread_{};
    bool threadOk_ = false;
};

} // namespace takes
