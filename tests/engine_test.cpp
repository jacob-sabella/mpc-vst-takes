// Offline tests of the engine, driven like MPC drives an insert: blocks, a looping transport, in-place audio.
#include "../src/engine.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>
using namespace takes;
static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Rig {
    Engine e; Input in; double beats = 4; int block = 128; int64_t t = 0; bool quant = false;
    std::vector<float> out;                                    // left output of the last run
    int64_t jumpAt = 0; float jump = 0, last = 0; int paced = 0;
    Rig() { in.loopValid = true; in.loopBeats = 4; in.bpm = 120; in.loopStart = 0; }
    int len() const { return (int)std::lround(beats * 44100 * 60 / in.bpm); }
    void settle() { for (int i = 0; i < 4000 && !e.idle(); ++i) { usleep(1000); quiet(); } usleep(15000); }
    void quiet() { bool p = in.playing; if (!p) { float z[32] = {}, y[32] = {}; e.process(z, y, z, y, 32, in); } }
    // f(position in loop, pass) is the input
    template <class F> void run(int frames, F f) {
        out.clear(); jump = 0; std::vector<float> l(block), r(block); in.playing = true; in.loopBeats = beats;
        while (frames > 0) {
            const int n = std::min(block, frames); const int L = len();
            for (int i = 0; i < n; ++i) { const int64_t a = t + i; l[i] = f((int)(a % L), (int)(a / L)); r[i] = -l[i]; }
            in.ppq = in.loopStart + (double)(t % L) * in.bpm / 60 / 44100;
            if (quant) in.ppq = std::floor(in.ppq * 960) / 960;
            e.process(l.data(), r.data(), l.data(), r.data(), n, in);
            for (int i = 0; i < n; ++i) { if (std::fabs(l[i] - last) > jump) { jump = std::fabs(l[i] - last); jumpAt = t + i; } last = l[i]; out.push_back(l[i]); CHECK(l[i] == -r[i] || in.countBeats > 0); }
            t += n; frames -= n;
            if (((paced += n) >= 4096)) { paced = 0; e.catchUp(); }    // far faster than real time, so wait for the worker
        }
    }
    void stop() { in.playing = false; quiet(); }
    void rec(bool on) { in.rec = on; quiet(); if (on) { for (int i = 0; i < 1000; ++i) { usleep(1000); for (int l = 0; l < kLanes; ++l) if (e.lane(l).st == Ready) return; } } }
};
static int count(Engine& e) { int n = 0; for (int l = 0; l < kLanes; ++l) n += e.lane(l).st == Full; return n; }
static bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }
static auto level = [](int, int pass) { return 0.1f * (pass % 8 + 1); };      // pass n is a constant 0.1 * (n + 1)

int main() {
    Engine::pollUs = 300;
    char dir[] = "/tmp/takes-test-XXXXXX"; if (!mkdtemp(dir)) return 1; setenv("TAKES_DIR", dir, 1);
    { // frames: the ninth take opens the next frame, the comp takes parts from any of them, and a project keeps them
        Rig r; r.beats = 1; r.in.frames = true; r.rec(true); r.run(8 * r.len() + 256, level); CHECK(r.e.usedFrames() == 2); CHECK(r.e.view() == 1); CHECK(r.e.laneFrame(0) == 3);
        r.e.setView(0); CHECK(r.e.laneFrame(0) == 1); r.run(9 * r.len(), level); r.rec(false); r.run(256, level);
        auto all = [](Engine& e) { int n = 0; for (int l = 0; l < kTakes; ++l) n += e.lane(l).st == Full; return n; };
        CHECK(all(r.e) == 17); CHECK(count(r.e) == 8); CHECK(r.e.usedFrames() == 3); CHECK(r.e.view() == 0);                 // looking at another frame: left alone
        CHECK(r.e.compTake(0) == 17); CHECK(r.e.comp(0) == 0); r.stop(); r.settle();
        const int C = r.e.cells(), c = r.len() / C; CHECK(r.e.pickCell(1, 2)); CHECK(r.e.comp(1) == 3); r.e.setView(1); CHECK(r.e.comp(1) == 0); CHECK(r.e.pickCell(2, 4)); CHECK(r.e.compTake(2) == 13);
        auto quiet = [](int, int) { return 0.0f; }; r.t = 0; r.run(256, quiet); r.run(r.len() - 256, quiet); r.out.insert(r.out.begin(), 256, 0.0f);
        CHECK(near(r.out[c / 2], 0.1f)); CHECK(near(r.out[c + c / 2], 0.3f)); CHECK(near(r.out[2 * c + c / 2], 0.5f)); CHECK(near(r.out[3 * c + c / 2 - 1], 0.1f) || C < 4); CHECK(r.jump < 0.02f);
        r.stop(); r.e.pickCell(2, 4); r.e.deleteLane(); CHECK(all(r.e) == 16); CHECK(r.e.compTake(2) == 17); r.e.undoDelete(); CHECK(all(r.e) == 17); CHECK(r.e.compTake(2) == 13);
        r.e.setView(2); CHECK(r.e.selectedLane() == 0); r.e.deleteLane(); r.quiet(); CHECK(r.e.usedFrames() == 2); CHECK(r.e.view() == 1);   // an empty last frame goes away
        r.settle(); const std::string s = r.e.saveState(); Rig q; q.in.frames = true; q.beats = 1; q.e.loadState(s); q.settle(); CHECK(all(q.e) == 16); CHECK(q.e.view() == 1); CHECK(q.e.compTake(2) == 13); CHECK(q.e.saveState() == s);
        q.t = 0; q.run(q.len(), quiet); CHECK(near(q.out[c + c / 2], 0.3f)); CHECK(near(q.out[2 * c + c / 2], 0.5f));
        const std::string old = r.e.lane(0).file; r.in.frames = false; r.t = 0; r.rec(true); r.run(r.len() + 256, level); r.rec(false); r.run(256, level); r.stop(); r.settle();
        CHECK(all(r.e) == 16); CHECK(r.e.lane(0).file != old);                                                          // Replace: the oldest of all frames goes, no new frame
    }
    { // frames: silent passes open none, the view follows the next take; all of them full: recording stops there
        Rig r; r.beats = 0.5; r.in.frames = true; r.rec(true); r.run(8 * r.len(), level); r.run(3 * r.len() + 256, [](int, int) { return 0.0f; }); CHECK(r.e.view() == 1);
        r.stop(); r.quiet(); CHECK(r.e.usedFrames() == 1); CHECK(r.e.view() == 0); r.t = 0; r.run(r.len() + 256, level); CHECK(r.e.view() == 1); CHECK(r.e.usedFrames() == 2);
        r.run(60 * r.len(), level); int n = 0; for (int l = 0; l < kTakes; ++l) n += r.e.lane(l).st == Full; CHECK(n == 64); CHECK(r.e.allFull()); CHECK(!r.e.recording());
    }
    { // three passes make three takes; the newest plays; cells comp; crossfades do not click
        Rig r; r.rec(true); r.run(3 * r.len() + 128, level); r.rec(false); r.run(128, level); CHECK(count(r.e) == 3);
        r.t = 0; r.run(r.len(), [](int, int) { return 0.05f; });
        CHECK(near(r.out[r.len() / 2], 0.3f)); CHECK(r.e.cells() == 16); CHECK(r.e.cellBeats() == 0.25);
        CHECK(r.e.pickCell(4, 0)); CHECK(r.e.pickCell(5, 1)); CHECK(!r.e.pickCell(4, 6)); CHECK(!r.e.pickCell(16, 0));
        r.run(256, level); r.run(r.len() - 256, level); const int c = r.len() / 16; r.out.insert(r.out.begin(), 256, 0.0f);
        CHECK(near(r.out[4 * c + c / 2], 0.1f)); CHECK(near(r.out[5 * c + c / 2], 0.2f)); CHECK(near(r.out[6 * c + c / 2], 0.3f));
        CHECK(r.jump < 0.01f); if (r.jump >= 0.01f) std::printf("  jump %g at %lld of %d\n", r.jump, (long long)r.jumpAt, r.len());
        // comped by hand: another recording does not take the comp over
        r.stop(); r.t = 0; r.rec(true); r.run(r.len() + 128, level); r.rec(false); r.run(128, level); CHECK(count(r.e) == 4); CHECK(r.e.comp(4) == 1);
        // delete falls back to another take, undo brings the comp back
        r.e.pickCell(4, 0); r.e.deleteLane(); CHECK(count(r.e) == 3); CHECK(r.e.comp(4) != 1 && r.e.comp(4) != 0);
        r.e.undoDelete(); CHECK(count(r.e) == 4); CHECK(r.e.comp(4) == 1);
        // the export is the comp, and the project state brings everything back in a new instance
        r.stop(); r.settle(); r.e.saveComp(); r.settle(); CHECK(access(r.e.lastExport().c_str(), F_OK) == 0);
        const std::string s = r.e.saveState(); Rig q; q.e.loadState(s); CHECK(q.e.saveState() == s); q.settle();
        CHECK(count(q.e) == 4); CHECK(q.e.saveState() == s);
        q.run(q.len(), [](int, int) { return 0.0f; });
        CHECK(near(q.out[4 * c + c / 2], 0.1f)); CHECK(near(q.out[5 * c + c / 2], 0.2f));
        r.e.clear(); CHECK(count(r.e) == 4); r.e.clear(); CHECK(count(r.e) == 0);
    }
    { // sample accuracy: the take plays back exactly what went in, at odd block sizes and with pulse-quantised positions
        for (int bs : {32, 100, 128, 512}) for (bool q : {false, true}) {
            Rig r; r.block = bs; r.quant = q; r.beats = 4; r.in.bpm = q ? 97.3 : 120; r.rec(true);
            auto ramp = [&](int p, int) { return 0.2f + 0.5f * p / r.len(); };
            r.run(r.len() + 4000, ramp); r.rec(false); CHECK(count(r.e) == 1);
            r.t = 0; r.stop(); r.run(r.len(), [](int, int) { return 0.0f; });
            float worst = 0; for (int i = 300; i < r.len() - 300; ++i) worst = std::max(worst, std::fabs(r.out[i] - ramp(i, 0)));
            CHECK(worst < 0.0005f);
        }
    }
    { // nudge plays a take earlier, right through the loop end
        Rig r; r.rec(true); r.run(r.len() + 4000, [&](int p, int k) { return k ? 0.9f : 0.1f + 0.5f * p / r.len(); }); r.rec(false);
        r.stop(); r.t = 0; r.in.nudgeMs = 20; r.run(r.len(), [](int, int) { return 0.0f; });
        CHECK(std::fabs(r.out[10000] - (0.1f + 0.5f * 10882 / r.len())) < 0.0005f); CHECK(near(r.out[r.len() - 200], 0.9f));
    }
    { // silent passes are skipped; REC pressed mid-loop waits; a stop mid-loop keeps the part; short scraps are dropped
        Rig r; r.rec(true); r.run(2 * r.len(), [](int, int) { return 0.0f; }); CHECK(count(r.e) == 0);
        r.rec(false); r.run(r.len() / 2, level); r.rec(true); r.run(r.len() / 4, level); usleep(100000); int code, n; r.e.status(code, n); CHECK(code == StArmed);
        r.run(r.len() / 4 + r.len() / 2, level); r.stop(); CHECK(count(r.e) == 1); CHECK(r.e.comp(2) == 1); CHECK(r.e.comp(12) == 0);
        CHECK(!r.e.pickCell(12, 0)); r.t = 0; r.run(500, level); r.stop(); CHECK(count(r.e) == 1);
        r.settle(); const std::string s = r.e.saveState(); CHECK(s.find("lane ") != std::string::npos);
    }
    { // Play from the middle, or a jump there: the first take waits for the next pass and is a whole one
        Rig r; r.rec(true); r.t = r.len() / 2; r.run(r.len() / 2, level); CHECK(count(r.e) == 0); CHECK(r.e.recordingLane() < 0); int code, n; r.e.status(code, n); CHECK(code == StArmed);
        r.run(r.len() + 4000, level); CHECK(count(r.e) == 1); CHECK(r.e.lane(0).from == 0);
        r.t += r.len() / 2; r.run(1000, level); CHECK(r.e.recordingLane() < 0); r.run(2 * r.len(), level); CHECK(count(r.e) == 2); CHECK(r.e.lane(1).from == 0);
    }
    { // a take saved with a start inside the loop comes back in the right place
        Rig r; r.rec(true); auto f = [&](int p, int) { return 0.1f + 0.5f * p / r.len(); }; r.run(r.len() + 4000, f); r.rec(false); r.stop(); r.settle(); CHECK(count(r.e) == 1);
        std::string s = r.e.saveState(); const size_t at = s.find("lane 0 1 0 "); CHECK(at != std::string::npos); s.replace(at, 11, "lane 0 1 " + std::to_string(r.len() / 2) + " ");
        Rig q; q.e.loadState(s); q.settle(); q.run(q.len(), [](int, int) { return 0.0f; });
        CHECK(std::fabs(q.out[3 * q.len() / 4] - f(q.len() / 4, 0)) < 0.0005f); CHECK(q.out[q.len() / 4] == 0);
    }
    { // count-in: every take has a pass without recording before it, with clicks at its end; the clicks are not recorded
        Rig r; r.beats = 8; r.in.countBeats = 4; r.in.compGain = 0; r.rec(true); const int L = r.len(), b = L / 8; auto quiet = [](int, int) { return 0.02f; };
        auto peak = [&](int from, int n) { float m = 0; for (int i = from; i < from + n; ++i) m = std::max(m, std::fabs(r.out[i] - 0.02f)); return m; };
        r.run(L, quiet); CHECK(count(r.e) == 0); CHECK(peak(0, 4 * b - 2) < 1e-4f); for (int k = 4; k < 8; ++k) { CHECK(peak(k * b - 2, 1500) > 0.25f); CHECK(peak(k * b + 2000, b - 2100) < 1e-4f); }
        r.run(L / 2, quiet); CHECK(r.e.recordingLane() == 0); r.run(L / 2 + b, quiet); CHECK(count(r.e) == 1); CHECK(r.e.recordingLane() < 0); CHECK(peak(0, L / 2 - 2) < 1e-4f);
        for (int i = 0; i < L; ++i) if (std::fabs(r.e.lane(0).buf[2 * i] - 0.02f) > 1e-6f) { CHECK(false); break; }
        r.run(4 * b, quiet); int code, n; r.e.status(code, n); CHECK(code == StLead); CHECK(n == 3); r.run(4 * b, quiet); CHECK(r.e.recordingLane() == 1); r.run(L, quiet); CHECK(count(r.e) == 2);
        // REC tapped halfway through the clicks: they start over in the next pass
        r.rec(false); r.stop(); r.t = 0; r.run(6 * b, quiet); r.in.rec = true; r.run(2 * b + 1000, quiet); CHECK(r.e.recordingLane() < 0); r.run(L, quiet); CHECK(r.e.recordingLane() == 2);
        r.stop(); r.in.rec = false; r.in.countBeats = 16; r.in.rec = true; r.t = 0; r.run(L + 1000, quiet); CHECK(r.e.recordingLane() >= 0);   // longer than the loop: the whole pass counts
    }
    { // a count-in with bars outside the section to play it in: no pass is skipped after the first
        Engine e; Input in; in.loopValid = true; in.bpm = 120; in.loopStart = 0; in.loopBeats = 4; in.cycleStart = 0; in.cycleBeats = 6; in.countBeats = 2; in.rec = true;
        const int per = 6 * 22050; float l[126], q[126]; for (int k = 0; k < 40; ++k) { std::memset(l, 0, sizeof l); e.process(l, l, q, q, 126, in); usleep(1000); }
        in.playing = true; int64_t t = 0; for (; t < 3 * per + 4 * 22050 + 1000; t += 126) { for (float& v : l) v = 0.2f; in.ppq = (double)(t % per) / 22050; e.process(l, l, q, q, 126, in); if (t % 4032 == 0) e.catchUp(); }
        CHECK(count(e) == 3); in.playing = false; e.process(l, l, q, q, 126, in);
    }
    { // monitoring: live while recording, comp on playback, live where there is no comp
        Rig r; r.rec(true); r.run(r.len() + 4000, level); CHECK(near(r.out[r.len() / 2], 0.1f)); CHECK(near(r.out.back(), 0.2f));
        r.rec(false); r.stop(); r.t = 0; r.in.monitor = MonBoth; r.run(r.len(), [](int, int) { return 0.05f; }); CHECK(near(r.out[r.len() / 2], 0.15f));
        r.e.deleteLane(); r.in.monitor = MonAuto; r.run(2000, [](int, int) { return 0.05f; }); CHECK(near(r.out.back(), 0.05f));
    }
    { // a section inside MPC's loop with a lead-in: 8 beats looped, takes made of beats 3 to 6 (2 of lead-in, 2 after)
        for (double after : {0.0, 2.0}) {
            Engine e; Input in; in.loopValid = true; in.bpm = 120; in.loopStart = 2; in.loopBeats = 4; in.cycleStart = 0; in.cycleBeats = 6 + after;
            const int sec = 4 * 22050, lead = 2 * 22050, per = (int)in.cycleBeats * 22050; std::vector<float> out; int64_t t = 0;
            auto go = [&](int frames, bool play, auto f) { out.clear(); float l[128], r[128];
                for (int k = 0; k < frames; k += 128) { for (int i = 0; i < 128; ++i) l[i] = r[i] = f((int)((t + i) % per), (int)((t + i) / per));
                    in.playing = play; in.ppq = (double)(t % per) / 22050; e.process(l, r, l, r, 128, in); if (play) t += 128;
                    for (float v : l) { out.push_back(v); }
                    if (k % 4096 == 0) e.catchUp(); } };
            auto src = [&](int p, int pass) { return p < lead ? 0.9f : p >= lead + sec ? 0.8f : 0.1f * (pass + 1) + 0.05f * (p - lead) / sec; };
            in.rec = true; go(4096, false, [](int, int) { return 0.0f; }); usleep(50000);
            go(lead / 2, true, src); int code, n; e.status(code, n); CHECK(code == StLead); CHECK(n == 1); CHECK(near(out.back(), 0.9f)); CHECK(count(e) == 0);
            in.monitor = MonComp; go(2 * per, true, src); CHECK(count(e) == 2); CHECK(near(out.back(), 0.9f));     // you hear yourself in the lead-in
            in.monitor = MonAuto; in.rec = false; go(128, false, src); CHECK(count(e) == 2);
            CHECK(e.lane(0).from == 0); CHECK(std::fabs(e.lane(0).buf[2 * 1000] - (0.1f + 0.05f * 1000 / sec)) < 1e-4f); CHECK(e.lane(1).to >= sec);
            t = 0; go(per, true, [](int, int) { return 0.01f; });
            CHECK(near(out[lead / 2], 0.01f)); CHECK(std::fabs(out[lead + sec / 2] - 0.225f) < 5e-4f);              // the newest take, in time
            if (after > 0) CHECK(near(out[lead + sec + 22050], 0.01f));
            CHECK(e.pickCell(0, 0)); t = 0; go(per, true, [](int, int) { return 0.0f; }); CHECK(std::fabs(out[lead + 2000] - 0.1011f) < 5e-4f);
            CHECK(e.sliceFrame(1, 31) > 125); CHECK(e.sliceFrame(1, 0) > 0 && e.sliceFrame(1, 0) <= 125);
            in.monitor = MonComp; t = 0; go(lead / 2, true, [](int, int) { return 0.5f; }); CHECK(near(out.back(), 0.0f));
        }
    }
    { // full lanes: nothing is overwritten, deleting one lets recording go on
        Rig r; r.beats = 1; r.in.replace = false; r.rec(true); r.run(10 * r.len(), level); CHECK(count(r.e) == 8); int code, n; r.e.status(code, n); CHECK(code == StFull);
        r.e.deleteLane(); usleep(60000); r.run(r.len() / 8, level); usleep(60000); r.run(2 * r.len(), level); CHECK(count(r.e) == 8); r.stop(); r.settle();
    }
    { // replacing: with all lanes full the oldest take goes, never one in the comp, and never for a silent pass
        Rig r; r.beats = 2; r.rec(true); r.run(8 * r.len() + 2000, level); CHECK(count(r.e) == 8); r.stop(); r.settle(); CHECK(r.e.lane(0).number == 1);
        r.t = 0; r.run(2 * r.len() + 2000, [](int, int) { return 0.0f; }); CHECK(count(r.e) == 8); CHECK(r.e.lane(0).number == 1); r.stop();
        r.t = 0; r.run(r.len() / 2, level); CHECK(r.e.laneFrame(0) == 3); CHECK(count(r.e) == 8); r.run(r.len() / 2 + 2000, [](int, int) { return 0.77f; }); r.stop(); r.settle();
        CHECK(count(r.e) == 8); CHECK(r.e.lane(0).number == 9); CHECK(r.e.selectedLane() == 0); CHECK(r.e.comp(3) == 1); CHECK(near(r.e.lane(0).buf[2 * (r.len() / 4)], 0.1f));
        const std::string s = r.e.saveState(); CHECK(s.find("Take 09") != std::string::npos); CHECK(s.find("Take 01") == std::string::npos);
        CHECK(r.e.pickCell(2, 1)); r.t = 0; r.run(r.len() + 2000, level); r.stop(); r.settle(); CHECK(r.e.lane(1).number == 2); CHECK(r.e.lane(2).number == 10); CHECK(r.e.comp(2) == 2);   // lane 2 is in the comp
        r.t = 0; r.run(r.len() / 2, level); r.e.pickLane(5); r.e.deleteLane(); r.run(r.len() / 2 + 2000, level); r.stop(); r.settle(); CHECK(count(r.e) == 8); CHECK(r.e.lane(5).number == 11);   // one freed meanwhile
        Rig q; q.e.loadState(r.e.saveState()); q.settle(); CHECK(count(q.e) == 8); CHECK(q.e.lane(5).number == 11);
    }
    { // another loop length leaves the takes alone and passes the input; the tempo may change
        Rig r; r.rec(true); r.run(r.len() + 4000, [](int, int) { return 0.1f; }); r.rec(false); r.stop(); r.beats = 8; r.t = 0; r.run(5000, [](int, int) { return 0.05f; });
        CHECK(near(r.out.back(), 0.05f)); int code, n; r.e.status(code, n); CHECK(code == StLoop); r.stop();
        r.beats = 4; r.t = 0; r.in.bpm = 90; r.run(256, [](int, int) { return 0.0f; }); r.run(r.len(), [](int, int) { return 0.0f; }); CHECK(near(r.out[r.len() / 2], 0.1f)); CHECK(r.jump < 0.02f); if (r.jump >= 0.02f) std::printf("  jump %g at %lld of %d\n", r.jump, (long long)r.jumpAt, r.len());
    }
    { // a user jumping around while everything changes: no crash, no runaway output
        Rig r; srand(7); r.beats = 2; r.rec(true);
        for (int i = 0; i < 1500; ++i) {
            switch (rand() % 14) {
                case 0: r.t = rand() % r.len(); break; case 1: r.in.rec = !r.in.rec; break; case 2: r.stop(); break;
                case 3: r.e.pickLane(rand() % 9 - 1); break; case 4: r.e.deleteLane(); break; case 5: r.e.undoDelete(); break;
                case 6: if (rand() % 8 == 0) { r.e.clear(); r.e.clear(); } break; case 7: r.e.saveComp(); break;
                case 8: r.beats = 1 << rand() % 3; break; case 9: r.in.bpm = 60 + rand() % 140; break; case 10: r.block = 1 + rand() % 512; break;
                case 11: if (rand() % 6 == 0) r.e.loadState(r.e.saveState()); break;
                case 12: r.in.nudgeMs = rand() % 51; r.in.replace = rand() % 4; r.in.frames = rand() % 2; r.e.setView(rand() % 3); r.in.countBeats = rand() % 3 ? 0 : 1 + rand() % 4; break; default: r.e.pickCell(rand() % 16, rand() % 8);
            }
            r.run(rand() % 9000, level);
            for (float x : r.out) if (!(std::fabs(x) < 3)) { CHECK(false); break; }
            for (int l = 0; l < kLanes; ++l) for (int c = 0; c < kSlices; ++c) { const int f = r.e.sliceFrame(l, c); if (f < 0 || f > 250) CHECK(false); }
        }
    }
    std::string rm = std::string("rm -rf '") + dir + "'"; if (std::system(rm.c_str())) {}
    std::printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
