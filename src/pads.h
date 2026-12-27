// The hardware pads as Takes' controls, through the MPC Pads addin (src/mpc_pads.h is its header). Without the addin, or
// with one too old to mute pads, everything here does nothing.
// SPDX-License-Identifier: MIT
//
//   13 REC     14 COMP    15 FRAME   16 pads back to MPC
//    9 DELETE  10 UNDO    11 CLEAR   12 SAVE COMP
//    5 to 8: lanes 5 to 8
//    1 to 4: lanes 1 to 4
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mpc_pads.h"
#include "engine.h"
#include "themes.h"
#include <algorithm>
#include <ctime>

namespace takes {

class Pads {
public:
    enum { Delete = 8, Undo, Clear, Save, RecPad, Comp, Frame, Off };
    enum Note { None, NeedAddin, CompOn, CompStopped, CompOff, Filled };
    struct Actions { bool rec = false, off = false, save = false; Note note = None; };   // for the plugin to carry out

    ~Pads() { Pads* me = this; owner().compare_exchange_strong(me, nullptr); if (c_) api_->close(c_); }
    void open() {                                  // not on the audio thread
        if (c_) return;
        api_ = mpc_pads_find();
        if (mpc_pads_has_mute(api_) && (c_ = api_->open("Takes"))) api_->subscribe(c_, watch, this);
    }
    bool available() const { return c_ != nullptr; }

    // One Takes at a time has the pads: the last one that asked.
    void take() { owner() = this; }
    bool mine() const { return owner().load() == this; }
    bool free() const { return owner().load() == nullptr; }

    // Audio thread, every block (wait-free). on: Takes should have the pads.
    Actions run(Engine& e, bool on, bool rec, int frames, double sr, int theme) {
        Actions a;
        if (!c_) return a;
        timespec t; clock_gettime(CLOCK_MONOTONIC, &t); beat_.store((uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000));
        if (!on) {
            if (had_) { api_->release(c_, MPC_PADS_ALL); had_ = false; }
            held_ = -1;
            return a;
        }
        if (!had_) { mpc_pads_event old[16]; while (api_->poll(c_, old, 16) > 0) {} had_ = true; held_ = -1; }   // hits from before
        const uint32_t held = api_->claim(c_, MPC_PADS_ALL);     // repeated: another plugin may have let go of some
        api_->mute(c_, held, 1);
        mpc_pads_event ev[16];
        for (int n; (n = api_->poll(c_, ev, 16)) > 0;)
            for (int i = 0; i < n; ++i) if (ev[i].pad < 16 && (held >> ev[i].pad & 1)) event(e, ev[i], rec, a);
        if (held_ >= 0 && compMode_) paint(e);
        now_ += frames;
        lights(e, rec, sr, kTheme[theme < 0 || theme >= kThemes ? 0 : theme]);
        return a;
    }

private:
    static std::atomic<Pads*>& owner() { static std::atomic<Pads*> o{nullptr}; return o; }

    // On the addin's thread. MPC stops running an insert that is switched off: then the first hit gives the pads back.
    static void watch(void* user, const mpc_pads_event*) {
        Pads* p = static_cast<Pads*>(user);
        timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        if ((uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000) - p->beat_.load() > 500) p->api_->release(p->c_, MPC_PADS_ALL);
    }

    void event(Engine& e, const mpc_pads_event& ev, bool rec, Actions& a) {
        const int p = ev.pad;
        if (ev.type == MPC_PADS_RELEASE) { if (p == held_) held_ = -1; return; }
        if (ev.type != MPC_PADS_HIT) return;
        api_->flash(c_, p, 0xffffff, 70);
        if (p < kLanes) {
            if (!compMode_) e.pickLane(p);
            else if (rec || e.playhead() == 0) a.note = CompStopped;
            else { held_ = p; skip_ = e.cellEnding() && e.cells() > 1 ? e.cellNow() : -1; }   // a little early: from the next cell
            return;
        }
        switch (p) {
            case Delete: e.deleteLane(); break;
            case Undo:   e.undoDelete(); break;
            case Clear:  e.clear(); break;
            case Save:   a.save = true; break;
            case RecPad: a.rec = !a.rec; break;
            case Comp:   compMode_ = !compMode_; held_ = -1; a.note = compMode_ ? CompOn : CompOff; break;
            case Frame:  e.setView((e.view() + 1) % e.usedFrames()); held_ = -1; break;
            case Off:    a.off = true; break;
            default: break;
        }
    }

    void paint(Engine& e) {                        // the take whose pad is down goes into every cell that comes by
        const int c = e.cellNow();
        if (c < 0 || c == skip_) return;
        skip_ = -1;
        if (e.comp(c) != held_ + 1) e.pickCell(c, held_);
    }

    static uint32_t dim(uint32_t c, int of256) {
        return ((c >> 16 & 255) * of256 >> 8) << 16 | ((c >> 8 & 255) * of256 >> 8) << 8 | ((c & 255) * of256 >> 8);
    }

    // Lights wash pale colours out to white: take out most of the grey, then turn the colour up as far as it goes.
    static uint32_t led(uint32_t c) {
        const int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255, hi = std::max({r, g, b, 1}), lo = std::min({r, g, b}) * 6 / 10;
        auto f = [&](int v) { return (uint32_t)((v - lo) * 255 / std::max(1, hi - lo)); };
        return f(r) << 16 | f(g) << 8 | f(b);
    }

    void lights(const Engine& e, bool rec, double sr, const Theme& t) {
        const uint32_t red = led(t.rec);
        auto button = [&](int lane, int level) { return dim(led(t.lane[lane]), level); };
        const bool blink = (now_ / (int64_t)(sr / 4)) & 1;
        const bool recording = e.recording(), playing = e.playhead() > 0;
        uint32_t c[16] = {};
        const bool any = e.anyTake(); uint32_t used = 0;
        for (int i = 0; i < e.cells(); ++i) if (e.comp(i)) used |= 1u << (e.comp(i) - 1);
        const int loud = playing ? e.soundingLane() : e.selectedLane();
        for (int l = 0; l < kLanes; ++l) {
            const int f = e.laneFrame(l);          // 0 empty, 1 take, 2 selected, 3 recording
            if (f == 3) c[l] = red;
            else if (f) { c[l] = l == loud ? led(t.lane[l]) : dim(led(t.lane[l]), used >> l & 1 ? 170 : 110); }
        }
        c[Delete] = e.selectedLane() >= 0 ? button(kDeleteColour, 210) : 0;
        c[Undo] = e.canUndo() ? button(kUndoColour, 256) : 0;
        c[Clear] = e.clearing() ? (blink ? button(kClearColour, 256) : 0) : any ? button(kClearColour, 170) : 0;
        c[Save] = any ? button(kSaveColour, 210) : 0;
        c[RecPad] = recording ? red : rec ? (blink ? red : dim(red, 48)) : dim(red, 170);
        c[Comp] = compMode_ ? 0xffffff : any ? 0x808080 : 0;
        c[Frame] = e.usedFrames() > 1 ? 0x808080 : 0;
        c[Off] = button(kPadsColour, 170);
        api_->set_all(c_, c);
    }

    const mpc_pads_api* api_ = nullptr;
    mpc_pads_client* c_ = nullptr;
    std::atomic<uint32_t> beat_{0};
    bool had_ = false, compMode_ = false;
    int held_ = -1, skip_ = -1;
    int64_t now_ = 0;
};

} // namespace takes
