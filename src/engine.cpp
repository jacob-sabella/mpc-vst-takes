// SPDX-License-Identifier: MIT
#include "engine.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sched.h>
#include <signal.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace takes {

static int tailFrames(double sr) { return (int)(sr * kMaxNudgeMs / 1000.0) + kFade + 8; }

// ---- audio thread -------------------------------------------------------------------------------------------------

Engine::Engine() {
    for (auto& c : comp_) c = 0;
    // MPC's threads can be real-time: ask for an ordinary one explicitly, with every signal blocked.
    pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_OTHER);
    sched_param sp{}; pthread_attr_setschedparam(&a, &sp);
    pthread_attr_setstacksize(&a, 512 * 1024);
    sigset_t all, old; sigfillset(&all); pthread_sigmask(SIG_BLOCK, &all, &old);
    threadOk_ = pthread_create(&thread_, &a, workerEntry, this) == 0;
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    pthread_attr_destroy(&a);
}

Engine::~Engine() {
    stopTransport();
    quit_ = true;
    if (threadOk_) pthread_join(thread_, nullptr);
    for (auto& l : lanes_) std::free(l.buf);
}

void Engine::grid(double beats, double& cellBeats, int& cells) {
    static const double units[] = {0.25, 0.5, 1, 2, 4, 8, 16, 32, 64};
    cellBeats = 64;
    for (double u : units) if (beats / u <= kCells + 1e-9) { cellBeats = u; break; }
    cells = std::min(kCells, std::max(1, (int)std::ceil(beats / cellBeats - 1e-9)));
}

bool Engine::covers(int l, int c) const {
    if (c >= nCells_) return false;
    const Lane& t = lanes_[l];
    const double cell = cellBeats_ * t.spb, a = c * cell, b = std::min((c + 1) * cell, beats_ * t.spb);
    const double slack = 0.1 * (b - a);
    return t.from <= a + slack && t.to.load(std::memory_order_relaxed) >= b - slack;
}

int Engine::newest() const {
    int best = -1;
    for (int l = 0; l < kTakes; ++l) if (full(l) && (best < 0 || lanes_[l].number > lanes_[best].number)) best = l;
    return best;
}

// A free lane, else the oldest take that is safely on the drive and not in the comp.
int Engine::landing() const {
    int best = -1;
    for (int l = 0; l < limit_; ++l) {
        const int s = lanes_[l].st.load(std::memory_order_acquire);
        if (s == Ready || s == Empty || s == Trash) return l;
        if (s != Full || !replace_ || !lanes_[l].stored || !lanes_[l].closed || l == tail_) continue;
        bool used = false; for (auto& c : comp_) used |= c.load(std::memory_order_relaxed) == l + 1;
        if (!used && (best < 0 || lanes_[l].number < lanes_[best].number)) best = l;
    }
    return best;
}

void Engine::land() {
    if (!landing_) return;
    const int v = landing(); if (v < 0) return;
    int z = 0; if (!pins_.compare_exchange_strong(z, -1)) return;          // someone is reading lanes: next block
    Lane &t = lanes_[v], &x = lanes_[kTakes];
    int s = t.st.load();
    if (s == Drop || s == Rec || !t.st.compare_exchange_strong(s, Rec)) { pins_ = 0; return; }
    if (s == Trash && undoLane_ == v) undoLane_ = -1;
    std::swap(t.buf, x.buf); const int cap = t.cap; t.cap = x.cap.load(); x.cap = cap;
    t.from = x.from; t.to = x.to.load(); t.spb = x.spb; t.number = x.number;
    std::memcpy(t.pk, x.pk, sizeof t.pk);
    t.stored = false; t.closed = x.closed.load(); t.saved = false;
    if (tail_ == kTakes) tail_ = v;
    t.st.store(Full, std::memory_order_release);
    x.st.store(x.buf ? Ready : Empty, std::memory_order_release);
    landing_ = false; target_ = -1; sel_ = v; follow(v);
    if (!edited_) for (int c = 0; c < nCells_; ++c) if (covers(v, c)) comp_[c] = v + 1;
    pins_ = 0;
}

int Engine::usedFrames() const {
    int l = kTakes - 1;
    while (l >= kLanes && l != rec_ && !full(l)) --l;
    return l / kLanes + 1;
}

void Engine::setView(int f) {
    if (f < 0 || f >= kFrames || f == view_) return;
    view_ = f;
    if (inView(sel_) >= 0) return;                 // DELETE must act on a take that can be seen
    int best = -1;
    for (int l = f * kLanes; l < (f + 1) * kLanes; ++l) if (full(l) && (best < 0 || lanes_[l].number > lanes_[best].number)) best = l;
    if (best >= 0) sel_ = best;
}

void Engine::follow(int take) {
    const int f = take / kLanes;
    if (f != recFrame_ && view_ == recFrame_) view_ = f;           // looking at another frame: stay there
    recFrame_ = f;
}

void Engine::begin(int pos, int len) {
    const int need = len + tailFrames(sr_);
    for (int l = 0; l <= kTakes; ++l) {
        if (l == limit_) l = kTakes;
        if (l == kTakes && (!replace_ || landing_ || (target_ = landing()) < 0)) break;
        Lane& t = lanes_[l];
        if (t.st.load(std::memory_order_acquire) != Ready) continue;
        int e = Ready;                             // the worker may be taking it back at this moment
        if (t.cap < need) { t.st.compare_exchange_strong(e, Drop); continue; }   // the loop grew: worker makes a new one
        if (!t.st.compare_exchange_strong(e, Rec)) continue;
        t.from = pos; t.to = pos; t.spb = spb_; t.closed = false;
        std::memset(t.pk, 0, sizeof t.pk);
        rec_ = l; recPeak_ = 0; starved_ = false;
        if (l < kTakes) follow(l);
        return;
    }
    starved_ = true;
}

void Engine::endTail() {
    if (tail_ >= 0) lanes_[tail_].closed.store(true, std::memory_order_release);
    tail_ = -1;
}

// The pass is over. Silent or tiny passes are not takes: their lane is used again.
void Engine::finish(int len, bool wrapped) {
    if (rec_ < 0) return;
    const int l = rec_; rec_ = -1; recCell_ = -1;
    Lane& t = lanes_[l];
    const int got = t.to.load(std::memory_order_relaxed) - t.from;
    if (recPeak_ < thr_ || got < std::min((double)len, cellBeats_ * t.spb) * 0.9) { t.st.store(Ready, std::memory_order_release); return; }
    t.number = ++count_;
    sessBeats_ = beats_;
    if (l == kTakes) {
        endTail();
        t.closed.store(!wrapped, std::memory_order_release); if (wrapped) tail_ = l;
        landing_ = true; land();
        return;
    }
    t.st.store(Full, std::memory_order_release);
    sel_ = l;
    if (!edited_)                                  // like a DAW: the newest take plays, until you comp by hand
        for (int c = 0; c < nCells_; ++c) if (covers(l, c)) comp_[c] = l + 1;
    endTail();
    if (wrapped) tail_ = l; else t.closed.store(true, std::memory_order_release);
}

void Engine::stopTransport() {
    finish(len_, false);
    endTail();
    was_ = false; playhead_ = 0; leadBeats_ = countLeft_ = 0; tailLane_ = -1; counted_ = begin_ = false;
}

void Engine::dropAll() {
    if (rec_ >= 0) rec_ = -1;
    recCell_ = -1; tail_ = -1; tailLane_ = -1; undoLane_ = -1; sel_ = -1; landing_ = false; target_ = -1;
    for (auto& l : lanes_) {
        const int s = l.st.load(std::memory_order_acquire);
        if (s == Rec || s == Full || s == Trash) { int e = s; l.st.compare_exchange_strong(e, Drop); }
    }
    for (auto& c : comp_) c = 0;
    silence(); view_ = 0; recFrame_ = 0;
    edited_ = false; count_ = 0; sessBeats_ = 0;
}

// The count-in, `left` frames before recording starts: a short beep on every beat, higher on the first of a bar.
float Engine::click(const Input& in, int left) const {
    const double every = in.clickBeats * spb_, k = std::ceil(left / every - 1e-6);
    const double at = (k * every - left) / sr_;              // seconds since that beat
    if (at < 0 || at > 0.04) return 0;
    const double bars = k * in.clickBeats / in.barBeats;
    const double hz = std::fabs(bars - std::round(bars)) < 1e-6 ? 1760 : 1175;
    return (float)(0.4 * std::sin(2 * M_PI * hz * at) * std::exp(-at * 90) * std::min(1.0, (0.04 - at) * 500));
}

// `past` frames after `beat`: each cell starts on its own beat, so a tempo change does not pull the comp out of time.
float Engine::laneSample(int l, double beat, double past, int nudge, int ch) const {
    const Lane& t = lanes_[l];
    const int i = (int)std::lround(beat * t.spb + past) + nudge;
    const int to = t.to.load(std::memory_order_relaxed);
    if (i < t.from || i >= to) return 0;
    float g = 1;                                   // fade the ragged ends of a partial take
    if (t.from > 0 && i - t.from < kFade) g = (float)(i - t.from) / kFade;
    if (to - i < kFade) g = std::min(g, (float)(to - i) / kFade);
    return g * t.buf[2 * i + ch];
}

void Engine::process(const float* inL, const float* inR, float* outL, float* outR, int n, const Input& in) {
    now_ += n;
    thr_ = in.threshold; replace_.store(in.replace && !in.frames, std::memory_order_relaxed);
    const int used = usedFrames();
    limit_ = in.frames ? kTakes : used * kLanes;
    if (view_ >= used) view_ = used - 1;           // its takes were deleted, or a silent pass had opened it
    if (recFrame_ >= used) recFrame_ = used - 1;
    if (flush_.load(std::memory_order_acquire)) { dropAll(); flush_.store(false, std::memory_order_release); }
    if (apply_.load(std::memory_order_acquire)) {
        for (int c = 0; c < kCells; ++c) comp_[c] = loadComp_[c];
        count_ = loadCount_; edited_ = loadEdited_; beats_ = loadBeats_; sessBeats_ = loadBeats_;
        if (beats_ > 0) layout(beats_);
        sel_ = newest(); view_ = loadView_; recFrame_ = usedFrames() - 1;
        apply_.store(false, std::memory_order_release);
    }

    const double sess = sessBeats_;
    double beats = in.loopBeats;
    loopOk_ = in.loopValid && beats > 0 && in.bpm > 1;
    if (loopOk_) spb_ = sr_ * 60.0 / in.bpm;
    const bool tooLong = loopOk_ && beats * spb_ / sr_ > kMaxSeconds;
    compatible_ = !loopOk_ || sess <= 0 || std::fabs(beats - sess) < 1e-6;
    if (loopOk_ && compatible_ && beats != beats_ && rec_ < 0) { beats_ = beats; layout(beats); }
    const bool recOn = in.rec && loopOk_ && compatible_ && !tooLong && !loading_;
    len_ = loopOk_ ? std::max(1, (int)std::lround(beats * spb_)) : 0;
    want_.store(recOn ? len_ + tailFrames(sr_) : 0, std::memory_order_relaxed);
    tooLong_ = tooLong && in.rec;
    if (!in.rec) starved_ = false;

    // MPC loops [cycleStart, cycleStart + period); the section sits inside it. pos_ is 0 at the section start, so what
    // follows the section and the lead-in before it form one stretch, [len_, period), where nothing is recorded or played.
    const double cycle = in.cycleBeats > beats + 1e-6 ? in.cycleBeats : beats;
    const bool gap = cycle > beats;
    const int period = gap ? std::max(len_ + 1, (int)std::lround(cycle * spb_)) : len_;
    const double hostC = (in.ppq - (gap ? in.cycleStart : in.loopStart)) * spb_;
    const bool run = in.playing && loopOk_ && compatible_ && hostC > -0.5 && hostC < period + 0.5;
    // The count-in fills the end of the pass before a take. When MPC loops exactly the section, there is no room outside it,
    // so every other pass is played without recording.
    const int count = recOn && in.countBeats > 0 ? std::min(period, (int)std::lround(in.countBeats * spb_)) : 0;
    if (!recOn) counted_ = begin_ = false;
    land();
    if (rec_ == kTakes) target_ = landing();
    if (was_ && !run) { finish(len_, false); endTail(); tailLane_ = -1; playhead_ = 0; }
    if (rec_ >= 0 && (!recOn || std::fabs(lanes_[rec_].spb - spb_) > 1e-6)) finish(len_, false);

    bool startHere = false;
    if (run) {
        int hp = (int)std::lround((in.ppq - in.loopStart) * spb_);
        if (hp >= period) hp -= period; else if (hp < 0) hp += period;
        int d = hp - pos_;                         // our own frame counter runs between blocks; MPC's position is in pulses
        if (d > period / 2) d -= period; else if (d < -period / 2) d += period;
        const bool jump = !was_ || std::abs(d) > 96;
        if (jump) {
            finish(len_, false); endTail();
            pos_ = hp; headRamp_ = pos_ < 96 ? kFade : 0; tailLane_ = -1; startHere = true; counted_ = begin_ = false;
        } else if (resync_ && std::abs(d) > 4 && rec_ < 0) pos_ = hp;
        resync_ = false;
    }
    if (!run) counted_ = begin_ = false;
    was_ = run;
    // Takes start at the start: playing from the middle, the first one waits for the next pass.
    if (startHere && recOn && !count && pos_ < (int)(0.03 * sr_)) { begin_ = true; begin(pos_, len_); }
    // The buffer was not ready at the start of this pass (REC and Play pressed together): do not lose the whole pass.
    else if (run && recOn && begin_ && starved_ && rec_ < 0 && pos_ < (int)(0.3 * sr_)) begin(pos_, len_);
    wasRec_ = recOn;

    const int nudge = (int)std::lround(in.nudgeMs * sr_ / 1000.0);
    nudgeSaved_.store(nudge, std::memory_order_relaxed);
    const float step = 1.0f / kFade;
    const double cellNow = cellBeats_ * spb_;
    auto next = [&] { begin_ = recOn && (!count || counted_); counted_ = false; if (begin_) begin(0, len_); };
    for (int i = 0; i < n; ++i) {
        const float l = inL[i], r = inR[i];
        float cl = 0, cr = 0, beep = 0;
        bool audible = false, counting = false;
        if (run) {
            if (gap && pos_ >= period) {           // the lead-in is over
                pos_ = 0; resync_ = true; headRamp_ = kFade; tailLane_ = -1;
                next();
            } else if (gap && pos_ == len_) finish(len_, true);
            else if (!gap && pos_ >= len_) {       // the loop came round
                pos_ = 0; resync_ = true;
                const int lastCell = std::max(0, std::min(nCells_ - 1, (int)((len_ - 1) / cellNow)));
                const int k = comp_[lastCell].load(std::memory_order_relaxed) - 1;
                const bool was = rec_ >= 0;
                finish(len_, true);
                tailLane_ = (!was && k >= 0 && full(k)) ? k : -1; tailCell_ = lastCell;
                next();
                headRamp_ = 0;
                silence();
                const int first = comp_[0].load(std::memory_order_relaxed) - 1;
                if (rec_ < 0 && first >= 0 && full(first)) { sound(first); g_[first] = 1; }
            }
            if (rec_ >= 0) {
                Lane& t = lanes_[rec_];
                const int to = t.to.load(std::memory_order_relaxed);
                if (pos_ == to && to < t.cap) {
                    t.buf[2 * pos_] = l; t.buf[2 * pos_ + 1] = r;
                    t.to.store(to + 1, std::memory_order_relaxed);
                    const float a = std::max(std::fabs(l), std::fabs(r));
                    recPeak_ = std::max(recPeak_, a);
                    const int k = std::min(kCells * kPoints - 1, (int)(pos_ * kPoints / cellNow));
                    recCell_ = k / kPoints;
                    if (a > t.pk[k]) t.pk[k] = a;
                }
            }
            if (tail_ >= 0) {                      // keep a little past the loop end, for the nudge and the loop crossfade
                Lane& t = lanes_[tail_];
                const int to = t.to.load(std::memory_order_relaxed);
                if (to < t.cap && to < len_ + tailFrames(sr_)) {
                    t.buf[2 * to] = l; t.buf[2 * to + 1] = r;
                    t.to.store(to + 1, std::memory_order_release);
                } else endTail();
            }
            const int cell = std::min(nCells_ - 1, (int)(pos_ / cellNow));
            const double inCell = pos_ - cell * cellNow;
            const bool inside = pos_ < len_;
            counting = count && rec_ < 0 && pos_ >= period - count;
            if (counting) {
                if (pos_ < period - count + (int)(0.03 * sr_)) counted_ = true;   // heard from its first beat
                if (counted_) beep = click(in, period - pos_);
            }
            const int want = rec_ >= 0 || !inside || counting ? 0 : comp_[cell].load(std::memory_order_relaxed);
            const float head = headRamp_ < kFade ? (float)headRamp_ / kFade : 1.0f;
            if (want && full(want - 1)) sound(want - 1);
            for (int a = 0; a < sounding_; ++a) {
                const int j = act_[a];
                const bool on = want == j + 1 && full(j);
                if (on) { audible = true; g_[j] = std::min(1.0f, g_[j] + step); }
                else if (g_[j] > 0) g_[j] = full(j) ? std::max(0.0f, g_[j] - step) : 0.0f;
                if (g_[j] > 0) {
                    cl += g_[j] * head * laneSample(j, cell * cellBeats_, inCell, nudge, 0);
                    cr += g_[j] * head * laneSample(j, cell * cellBeats_, inCell, nudge, 1);
                } else if (!on) { on_[j] = false; act_[a--] = act_[--sounding_]; }
            }
            if (headRamp_ < kFade) {
                if (tailLane_ >= 0 && full(tailLane_)) {
                    const double past = len_ + headRamp_ - tailCell_ * cellNow;
                    cl += (1 - head) * laneSample(tailLane_, tailCell_ * cellBeats_, past, nudge, 0);
                    cr += (1 - head) * laneSample(tailLane_, tailCell_ * cellBeats_, past, nudge, 1);
                }
                ++headRamp_;
            }
            ++pos_;
        } else silence();
        const bool live = !run || rec_ >= 0 || counting || (in.rec && pos_ > len_) || in.monitor == MonBoth || (in.monitor == MonAuto && (!audible || in.rec));
        gLive_ = live ? std::min(1.0f, gLive_ + step) : std::max(0.0f, gLive_ - step);
        outL[i] = gLive_ * l + in.compGain * cl + beep;
        outR[i] = gLive_ * r + in.compGain * cr + beep;
    }
    const bool outside = run && pos_ >= len_ && gap;
    leadBeats_ = outside ? std::max(1, (int)std::ceil((period - pos_) / spb_ - 1e-6)) : 0;
    playhead_ = run && !outside ? 1 + std::min(nCells_ * 4 - 1, (int)(std::min(pos_, len_ - 1) * 4 / cellNow)) : 0;
    countLeft_ = run && counted_ ? std::max(1, (int)std::ceil((period - pos_) / spb_ - 1e-6)) : 0;
    armed_ = recOn && rec_ < 0;
}

bool Engine::pickCell(int c, int l) {
    if (c < 0 || c >= nCells_ || l < 0 || l >= kLanes) return false;
    l += view_ * kLanes;
    if (!full(l) || !covers(l, c)) return false;
    comp_[c] = l + 1; edited_ = true; sel_ = l;
    return true;
}

void Engine::pickLane(int l) {
    if (l < 0 || l >= kLanes) return;
    l += view_ * kLanes;
    if (!full(l)) return;
    sel_ = l; edited_ = false;                     // a whole take again: the next recording takes over, as at the start
    for (int c = 0; c < nCells_; ++c) if (covers(l, c)) comp_[c] = l + 1;
}

void Engine::deleteLane() {
    if (inView(sel_) < 0 || !full(sel_)) return;
    if (undoLane_ >= 0) { int e = Trash; lanes_[undoLane_].st.compare_exchange_strong(e, Drop); }   // only the last one can come back
    const int l = sel_;
    if (tail_ == l) endTail();
    for (int c = 0; c < kCells; ++c) undoComp_[c] = comp_[c];
    lanes_[l].st.store(Trash, std::memory_order_release);
    undoLane_ = l; undoBeats_ = sessBeats_; sel_ = -1;
    for (int j = view_ * kLanes; j < (view_ + 1) * kLanes; ++j) if (full(j) && (sel_ < 0 || lanes_[j].number > lanes_[sel_].number)) sel_ = j;
    if (sel_ < 0) sel_ = newest();
    for (int c = 0; c < kCells; ++c) if (comp_[c] == l + 1) {
        int best = -1;
        for (int j = 0; j < kTakes; ++j) if (full(j) && covers(j, c) && (best < 0 || lanes_[j].number > lanes_[best].number)) best = j;
        comp_[c] = best + 1;
    }
    if (sel_ < 0) { edited_ = false; if (rec_ < 0) sessBeats_ = 0; }
}

void Engine::undoDelete() {
    if (undoLane_ < 0) return;
    int e = Trash;
    // Only into the loop it was recorded for, and only while the worker has not reused the slot.
    const double now = sessBeats_;
    if ((now <= 0 || now == undoBeats_) && lanes_[undoLane_].st.compare_exchange_strong(e, Full)) {
        for (int c = 0; c < kCells; ++c) comp_[c] = undoComp_[c];
        sel_ = undoLane_; view_ = sel_ / kLanes; sessBeats_ = undoBeats_;
        if (beats_ != undoBeats_) { beats_ = undoBeats_; layout(beats_); }
    }
    undoLane_ = -1;
}

void Engine::clear() {
    if (clearAt_ >= 0 && now_ - clearAt_ < (int64_t)(3 * sr_)) { clearAt_ = -1; dropAll(); return; }
    clearAt_ = now_;
}

int Engine::sliceFrame(int l, int i) const {
    l += view_ * kLanes;
    const Lane& t = shown(l);
    const int s = t.st.load(std::memory_order_acquire), c = i / 2;
    if (c >= nCells_ || (s != Full && s != Rec) || (s == Rec ? c > recCell_ : !covers(l, c))) return 0;
    auto lev = [&](int k) {
        if (k >= nCells_ * kPoints) return 0;
        const float p = t.pk[k];
        return p > 0.45f ? 4 : p > 0.18f ? 3 : p > 0.06f ? 2 : p > 0.01f ? 1 : 0;
    };
    return 1 + 25 * lev(2 * i) + 5 * lev(2 * i + 1) + lev(2 * i + 2) + (s == Full && comp_[c] == l + 1 ? 125 : 0);
}

int Engine::laneFrame(int l) const {
    l += view_ * kLanes;
    const int s = shown(l).st.load(std::memory_order_acquire);
    return s == Rec ? 3 : s == Full ? (l == sel_ ? 2 : 1) : 0;
}

void Engine::status(int& code, int& number) const {
    number = 0;
    int k = 0; bool room = false;
    for (int l = 0; l < kTakes; ++l) {
        const int s = lanes_[l].st.load(std::memory_order_acquire);
        if (s == Full) ++k; else if (l < limit_) room = true;
    }
    room = room || landing() >= 0;
    Engine* self = const_cast<Engine*>(this);
    if (noteSeen_ != noteSerial_) { self->noteSeen_ = noteSerial_; self->noteAt_ = now_; }
    const bool fresh = noteSeen_ > 0 && now_ - noteAt_ < (int64_t)(4 * sr_);
    if (clearAt_ >= 0 && now_ - clearAt_ < (int64_t)(3 * sr_)) code = StClear;
    else if (loading_) code = StLoading;
    else if (rec_ >= 0) { code = StRec; number = count_ + 1; }
    else if (fresh) { code = note_; number = noteNo_; }
    else if (!compatible_) code = StLoop;
    else if (tooLong_) code = StLong;
    else if (armed_ && !room) code = StFull;
    else if (armed_ && countLeft_) { code = StLead; number = std::min(63, countLeft_); }
    else if (armed_ && leadBeats_) { code = StLead; number = std::min(63, leadBeats_); }
    else if (armed_) code = StArmed;
    else { code = k ? StTakes : StIdle; number = k; }
}

// ---- worker and UI threads ----------------------------------------------------------------------------------------

static std::vector<std::string> bases() {
    std::vector<std::string> v;
    if (const char* e = std::getenv("TAKES_DIR")) { v.push_back(e); return v; }
    for (const char* d : {"/storage", "/nvme", "/sdcard", "/data/UserData"})
        for (const char* k : {"MPC Documents", "Force Documents"}) {
            const std::string p = std::string(d) + "/" + k;
            struct stat s; if (stat(p.c_str(), &s) == 0 && S_ISDIR(s.st_mode)) v.push_back(p + "/Takes");
        }
    return v;
}

static long availableMB() {
    FILE* f = std::fopen("/proc/meminfo", "r"); if (!f) return 1 << 20;
    char line[128]; long kb = -1;
    while (std::fgets(line, sizeof line, f)) if (std::sscanf(line, "MemAvailable: %ld", &kb) == 1) break;
    std::fclose(f);
    return kb < 0 ? 1 << 20 : kb / 1024;
}

static uint32_t random32() {
    uint32_t v = 0;
    if (FILE* f = std::fopen("/dev/urandom", "rb")) { if (std::fread(&v, 4, 1, f) != 1) v = 0; std::fclose(f); }
    return v ? v : (uint32_t)std::time(nullptr);
}

static void put32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// Stereo WAV, float32 or 24 bit, written beside its final name and renamed so a power cut leaves no half file.
static bool writeWav(const std::string& path, const float* x, int frames, int sr, bool f32) {
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb"); if (!f) return false;
    const int bytes = f32 ? 4 : 3; const uint32_t data = (uint32_t)frames * 2 * bytes;
    uint8_t h[44]; std::memcpy(h, "RIFF", 4); put32(h + 4, 36 + data); std::memcpy(h + 8, "WAVEfmt ", 8); put32(h + 16, 16);
    h[20] = f32 ? 3 : 1; h[21] = 0; h[22] = 2; h[23] = 0; put32(h + 24, sr); put32(h + 28, sr * 2 * bytes);
    h[32] = 2 * bytes; h[33] = 0; h[34] = 8 * bytes; h[35] = 0; std::memcpy(h + 36, "data", 4); put32(h + 40, data);
    bool ok = std::fwrite(h, 1, 44, f) == 44;
    if (f32) ok = ok && std::fwrite(x, 8, frames, f) == (size_t)frames;
    else {
        std::vector<uint8_t> b(6 * 4096);
        for (int i = 0; ok && i < frames; i += 4096) {
            const int k = std::min(4096, frames - i);
            for (int j = 0; j < 2 * k; ++j) {
                const int v = (int)std::lround(std::max(-1.0f, std::min(1.0f, x[2 * i + j])) * 8388607.0f);
                b[3 * j] = v; b[3 * j + 1] = v >> 8; b[3 * j + 2] = v >> 16;
            }
            ok = std::fwrite(b.data(), 6, k, f) == (size_t)k;
        }
    }
    ok = std::fflush(f) == 0 && ok; ok = fsync(fileno(f)) == 0 && ok; ok = std::fclose(f) == 0 && ok;
    ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) std::remove(tmp.c_str());
    return ok;
}

// Reads only the float32 stereo files writeWav makes.
static float* readTake(const std::string& path, int& frames) {
    FILE* f = std::fopen(path.c_str(), "rb"); if (!f) return nullptr;
    uint8_t h[44]; float* x = nullptr; frames = 0;
    if (std::fread(h, 1, 44, f) == 44 && !std::memcmp(h, "RIFF", 4) && h[20] == 3 && h[22] == 2 && !std::memcmp(h + 36, "data", 4)) {
        const uint32_t n = h[40] | h[41] << 8 | h[42] << 16 | (uint32_t)h[43] << 24;
        std::fseek(f, 0, SEEK_END); const long size = std::ftell(f); std::fseek(f, 44, SEEK_SET);
        if (n >= 8 && (long)n <= size - 44 && n < 400u << 20 && availableMB() > (long)(n >> 20) + 200) {
            x = (float*)std::malloc(n);
            if (x && std::fread(x, 1, n, f) == n) frames = n / 8; else { std::free(x); x = nullptr; }
        }
    }
    std::fclose(f);
    return x;
}

static bool sessionDir(std::string& rel, std::string& abs) {   // makes "<base>/<session>" on the first drive that takes it
    if (rel.empty()) {
        char b[64]; const std::time_t t = std::time(nullptr); std::tm tm{}; localtime_r(&t, &tm);
        std::strftime(b, sizeof b, "%Y-%m-%d %H%M ", &tm);
        char r[8]; std::snprintf(r, sizeof r, "%04x", random32() & 0xffff); rel = std::string(b) + r;
    }
    for (const auto& base : bases()) {
        mkdir(base.c_str(), 0755); abs = base + "/" + rel; mkdir(abs.c_str(), 0755);
        if (access(abs.c_str(), W_OK) == 0) return true;
    }
    return false;
}

bool Engine::writeLane(Lane& l) {
    Pin pin(pins_);
    std::string abs; { std::lock_guard<std::mutex> g(mu_); if (!sessionDir(session_, abs)) return false; }
    char name[64]; std::snprintf(name, sizeof name, "Take %02d %08x.wav", l.number, l.uid = random32());
    const int from = l.from, to = l.to.load(std::memory_order_acquire);
    if (!writeWav(abs + "/" + name, l.buf + 2 * from, to - from, (int)sr_, true)) return false;
    std::lock_guard<std::mutex> g(mu_);
    l.file = session_ + "/" + name; l.stored = true;
    return true;
}

bool Engine::exportComp() {
    // Rendered from the same lanes the audio thread plays; only this thread ever frees them.
    std::vector<float> x; int len = 0; { Pin pin(pins_);
    int comp[kCells]; bool any = false; double spb = 0;
    for (int c = 0; c < kCells; ++c) { comp[c] = comp_[c]; if (comp[c] && full(comp[c] - 1)) { any = true; spb = std::max(spb, lanes_[comp[c] - 1].spb); } }
    const double beats = sessBeats_;
    if (!any || beats <= 0) return true;
    double cellBeats; int cells; grid(beats, cellBeats, cells);
    len = (int)std::lround(beats * spb); const double cell = cellBeats * spb;
    x.resize(2 * (size_t)len); const int nudge = nudgeSaved_;
    auto at = [&](int c, double p, int ch) { const int l = comp[c] - 1; return l >= 0 && full(l) ? laneSample(l, c * cellBeats, p, nudge, ch) : 0.0f; };
    const int last = std::min(cells - 1, (int)((len - 1) / cell));
    for (int i = 0; i < len; ++i) {
        const int c = std::min(cells - 1, (int)(i / cell)); const double p = i - c * cell;
        const int q = c ? c - 1 : last; const bool seam = p < kFade && (c == 0 || comp[q] != comp[c]);
        for (int ch = 0; ch < 2; ++ch) {
            float v = at(c, p, ch);
            if (seam) { const float a = (float)(p / kFade); v = a * v + (1 - a) * at(q, (c ? cell : len - last * cell) + p, ch); }
            x[2 * i + ch] = v;
        }
    } }
    std::string abs; { std::lock_guard<std::mutex> g(mu_); if (!sessionDir(session_, abs)) return false; }
    char name[32]; std::string path;
    do { std::snprintf(name, sizeof name, "Comp %02d.wav", ++exports_); path = abs + "/" + name; } while (access(path.c_str(), F_OK) == 0);
    if (!writeWav(path, x.data(), len, (int)sr_, false)) return false;
    { std::lock_guard<std::mutex> g(mu_); export_ = path; }
    say(StSaved, exports_);
    return true;
}

std::string Engine::lastExport() { std::lock_guard<std::mutex> g(mu_); return export_; }

std::string Engine::saveState() {
    Pin pin(pins_);
    std::lock_guard<std::mutex> g(mu_);
    if (hasPending_ || loading_) return pending_;             // saved again before the takes were read back
    std::ostringstream o; o.precision(17);
    o << "TAKES1\nsession " << session_ << "\nbeats " << sessBeats_.load() << "\ncount " << count_ << "\nedited " << edited_ << "\nframe " << view_ << "\ncomp";
    for (auto& c : comp_) o << ' ' << c.load();
    o << '\n';
    for (int i = 0; i < kTakes; ++i) {
        const Lane& l = lanes_[i];
        if (full(i) && l.stored) o << "lane " << i << ' ' << l.number << ' ' << l.from << ' ' << l.spb << ' ' << l.file << '\n';
    }
    return o.str();
}

void Engine::loadState(const std::string& s) {
    if (s.compare(0, 7, "TAKES1\n") != 0) return;
    std::lock_guard<std::mutex> g(mu_);
    pending_ = s; hasPending_ = true; loading_ = true;
}

void Engine::doLoad() {
    std::string s; { std::lock_guard<std::mutex> g(mu_); s = pending_; hasPending_ = false; }
    std::istringstream f(s); std::string line, session; bool missing = false;
    for (auto& c : loadComp_) c = 0;
    loadCount_ = 0; loadView_ = 0; loadBeats_ = 0; loadEdited_ = false;
    bool have[kTakes] = {};
    std::getline(f, line);
    while (std::getline(f, line)) {
        std::istringstream w(line); std::string k; w >> k;
        if (k == "session") { std::getline(w >> std::ws, session); if (session.find("..") != std::string::npos || session.find('/') != std::string::npos) session.clear(); }
        else if (k == "beats") w >> loadBeats_;
        else if (k == "count") w >> loadCount_;
        else if (k == "edited") w >> loadEdited_;
        else if (k == "comp") { for (auto& c : loadComp_) { w >> c; if (!w || c < 0 || c > kTakes) c = 0; } }
        else if (k == "frame") { w >> loadView_; if (!w || loadView_ < 0 || loadView_ >= kFrames) loadView_ = 0; }
        else if (k == "lane") {
            int i = -1, num = 0, from = 0; double spb = 0; std::string file;
            w >> i >> num >> from >> spb; std::getline(w >> std::ws, file);
            if (i < 0 || i >= kTakes || from < 0 || from > 1 << 24 || !(spb > 1) || file.find("..") != std::string::npos) continue;
            Lane& l = lanes_[i]; if (l.st != Empty) continue;
            int n = 0; float* x = nullptr;
            for (const auto& b : bases()) if ((x = readTake(b + "/" + file, n))) break;
            if (!x) { missing = true; continue; }
            if (from) {                                       // a take that started mid-loop: put it back where it was
                float* y = (float*)std::malloc(8 * (size_t)(from + n));
                if (!y) { std::free(x); missing = true; continue; }
                std::memset(y, 0, 8 * (size_t)from); std::memcpy(y + 2 * from, x, 8 * (size_t)n); std::free(x); x = y;
            }
            l.buf = x; l.cap = from + n; l.from = from; l.to = from + n; l.spb = spb; l.number = num; l.saved = true; l.closed = true; l.stored = true;
            { std::lock_guard<std::mutex> g(mu_); l.file = file; }
            std::memset(l.pk, 0, sizeof l.pk);
            double u; int cells; grid(loadBeats_, u, cells);
            for (int j = from; j < from + n; ++j) {
                const int h = (int)(j * kPoints / (u * spb)); if (h >= kCells * kPoints) break;
                l.pk[h] = std::max(l.pk[h], std::max(std::fabs(x[2 * j]), std::fabs(x[2 * j + 1])));
            }
            l.st.store(Full, std::memory_order_release); have[i] = true;
        }
    }
    bool any = false;
    for (int i = 0; i < kTakes; ++i) { any |= have[i]; if (!have[i]) for (auto& c : loadComp_) if (c == i + 1) c = 0; }
    if (!any) { loadBeats_ = 0; loadView_ = 0; }
    { std::lock_guard<std::mutex> g(mu_); session_ = session; }
    apply_.store(true, std::memory_order_release);
    if (missing) say(StMissing);
}

// One round of background work. True when something was done.
bool Engine::step() {
    bool did = false;
    for (auto& l : lanes_) if (l.st.load(std::memory_order_acquire) == Drop) {
        std::free(l.buf); l.buf = nullptr; l.cap = 0; l.saved = false; l.stored = false;
        { std::lock_guard<std::mutex> g(mu_); l.file.clear(); }
        l.st.store(Empty, std::memory_order_release); did = true;
    }
    bool pend; { std::lock_guard<std::mutex> g(mu_); pend = hasPending_; }
    if (pend) {
        bool clean = !apply_;
        for (auto& l : lanes_) {
            int e = Ready; l.st.compare_exchange_strong(e, Drop);
            if (l.st != Empty) clean = false;
        }
        if (clean && !flush_) { doLoad(); return true; }
        if (!apply_) flush_ = true;                          // the audio thread lets go of its lanes first
        return did;
    }
    if (loading_ && !apply_) {
        std::lock_guard<std::mutex> g(mu_); if (!hasPending_) { loading_ = false; pending_.clear(); }
    }
    // The next take's memory comes first: a file can take longer than a pass on a slow drive.
    const int want = want_.load(std::memory_order_relaxed);
    if (want > 0) {
        int ready = 0; Lane* slot = nullptr; Lane* trash = nullptr;
        for (auto& l : lanes_) {
            const int s = l.st.load(std::memory_order_acquire);
            const bool spare = &l == &lanes_[kTakes];
            if (spare ? !replace_ : &l - lanes_ >= limit_) { int e = Ready; if (l.st.compare_exchange_strong(e, Drop)) did = true; continue; }
            if (s == Ready && l.cap < want) { int e = Ready; l.st.compare_exchange_strong(e, Drop); return true; }   // the loop grew
            if (s == Ready) ++ready;
            if (s == Empty && !slot && !(spare && trash)) slot = &l;
            if (s == Trash) trash = &l;
        }
        if (!ready && !slot && trash) { int e = Trash; trash->st.compare_exchange_strong(e, Drop); return true; }
        if (!ready && slot) {
            Pin pin(pins_);                                  // the audio thread may land a take in an empty lane
            if (slot->st.load(std::memory_order_acquire) != Empty) return true;
            const size_t bytes = 8 * (size_t)want;
            float* b = availableMB() > (long)(bytes >> 20) + 200 ? (float*)std::malloc(bytes) : nullptr;
            if (!b) { if (!lowMem_) say(StMemory); lowMem_ = true; } else {
            lowMem_ = false;
            std::memset(b, 0, bytes);                        // touch every page here, not on the audio thread
            slot->buf = b; slot->cap = want; slot->saved = false; slot->closed = false; slot->stored = false;
            { std::lock_guard<std::mutex> g(mu_); slot->file.clear(); }
            slot->st.store(Ready, std::memory_order_release); did = true;
            }
        }
    } else for (auto& l : lanes_) { int e = Ready; if (l.st.compare_exchange_strong(e, Drop)) did = true; }
    if (did) return true;
    for (auto& l : lanes_) {
        const int s = l.st.load(std::memory_order_acquire);
        if ((s == Full || s == Trash) && !l.saved && l.closed.load(std::memory_order_acquire)) {
            l.saved = true;                                  // one try: a full drive must not stall recording
            if (!writeLane(l)) say(StDiskError);
            did = true;
        }
    }
    bool open = false;                                       // the newest take is still getting its last few milliseconds
    for (auto& l : lanes_) open |= l.st.load(std::memory_order_acquire) == Full && !l.closed.load(std::memory_order_acquire);
    if (!open && saveReq_.exchange(false)) { if (!exportComp()) say(StDiskError); did = true; }
    return did;
}

void* Engine::workerEntry(void* self) { static_cast<Engine*>(self)->worker(); return nullptr; }

void Engine::worker() {
    while (!quit_) {
        busy_ = true; const bool did = step(); busy_ = did;
        if (!did) { ++rounds_; usleep(want_ > 0 || loading_ ? pollUs.load() : 2 * pollUs); }
    }
    for (auto& l : lanes_)                                   // takes finished just before the plugin was removed
        if (l.st == Full && !l.saved && l.closed) { l.saved = true; writeLane(l); }
}

void Engine::catchUp() const {
    const unsigned r = rounds_;
    for (int i = 0; i < 20000 && rounds_ - r < 2; ++i) usleep(100);
}

bool Engine::idle() {
    if (busy_ || saveReq_ || flush_ || apply_ || loading_) return false;
    for (auto& l : lanes_) { const int s = l.st; if (s == Drop || (s == Full && l.closed && !l.saved)) return false; }
    return true;
}

} // namespace takes
