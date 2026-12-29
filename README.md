# Takes (MPC VST Plugin)

[![CI](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/ci.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/ci.yml)
[![Build](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/build.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/build.yml)
[![Secret Scan](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/secrets.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/secrets.yml)

Loop recording with take lanes for Akai MPC standalones, as an insert effect. Takes keeps every pass of the loop in its own
lane, and you tap the parts you want to build one comp, like takes in a desktop DAW. The lanes live inside the plugin, so they
don't use up tracks.

![The lanes page](docs/lanes.png)

**Status: 1.1.2.** Takes now has the pads only while its screen is showing. That was tried on an MPC Key 37 (MPC OS 3.11) and nothing
else of 1.1.2 was. 1.1.1 was tested there: opening a project from 1.1.0, recording, both frames, a colour theme change,
SAVE COMP, saving and reloading, and New Project. 1.1.0 was tested there with a guitar and a synth, a comp from two frames, the LOOP page
with a lead-in and a count-in, starting in the middle of a loop, and the pads. Only the offline tests cover more than two frames and the
pad for the next frame. No other MPC has been tested.
The pictures here are drawn by the SDK's preview tool.

## Using it

1. Set the sequence to the length you want to jam over. Give a shorter backing loop its own track length so it repeats.
2. Put Takes on an insert of the track you are playing: a guitar on an audio track (with monitoring on), or a plugin, drum or
   keygroup track.
3. Tap **REC** in Takes and press **Play** (MPC's own record button stays off). Each pass becomes a take, except silent ones. If
   the loop is already past its start, the first take waits for the next time round.
4. Tap **REC** again to stop, and keep playing: you hear the newest take.
5. Tap a part of a waveform to use that take there (the faint lines are the cuts). Tap a lane's number to use the whole take.

For a guitar, make an audio track, choose the input it is plugged into, set Monitor to In, and put Takes on insert 1. An amp or
effect before Takes is recorded into the takes. One after it is not.

### Turning the comp into audio

**SAVE COMP** writes the comp as a 24-bit WAV, exactly one loop long, to `MPC Documents/Takes/<date>/`. To use it without the
plugin, load that file on an audio track at the first bar of the section, with warp off. The WAV includes Nudge and the crossfades
but not Comp Level. A plugin can't add audio to an MPC track, so you have to load it yourself.

### Frames

Eight takes fill the screen, and the ninth opens a new frame of eight lanes. There can be 8 frames, so 64 takes. The arrows go from
frame to frame.

You can comp from any of them. The row above the lanes is the comp: each block has the colour of its lane and the number of its
frame, and is dark when that take is in a frame you are not looking at. Tap a block to go to its frame.

Takes stay in memory while the project is open. A 4-bar take at 140 BPM is about 2.5 MB. When memory runs short, Takes stops adding
takes and says so. If you don't want frames, set **When Full** on SETUP to Replace or Stop.

### Choosing what to record

The **LOOP** page is a map of the bars. Tap the first bar you want to record and then the last one. For a run-up, tap **LEAD-IN** and
then the bar it should start on, up to 4 bars before the section. **MPC LOOP** goes back to recording whatever MPC loops.

![The loop page](docs/loop.png)

The marker shows where MPC is, and the big number counts the beats down to the recording. After that it shows the bar and beat of
the take. The white line under the bars is MPC's own loop. MPC doesn't let a plugin set that, so when it doesn't fit, Takes tells you
what to set: `SET MPC LOOP TO BARS 4-8`.

### Count-in

If there are no bars to run up with, for example when the section starts at bar 1, set **Count-In** on the LOOP page to 1 or 2 bars. You then hear
clicks before every take, higher on the first beat of each bar. They are never recorded.

A plugin can't make MPC wait, so the clicks need somewhere to play. When MPC loops only the section, Takes records every other
pass: one plays with the clicks at its end, and the next is recorded. If MPC's loop also has a lead-in at least as long as the
count-in, the clicks play there and every pass is recorded. The dots on the LOOP page are where you will hear them.

### Controls

| Control | What it does |
|---|---|
| DELETE / UNDO | removes the selected take, and brings the last one back |
| CLEAR | removes every take after a second tap. The WAV files stay on the drive |
| SAVE COMP | writes the comp as a WAV |
| ◀ ▶ | the previous and the next frame |
| Lead-In | up to 4 bars played before the section on every pass, and not recorded |
| Count-In | 1 or 2 bars of clicks before every take. Off by default |
| Monitor | Auto: you hear yourself while recording and the comp on playback. Live + Comp: both. Comp Only: never yourself on playback |
| Comp Level | the volume of the takes |
| Nudge | plays takes up to 50 ms earlier, to make up for input delay |
| Skip Below | passes quieter than this are not kept |
| When Full | after 8 takes: New Frame (the default), Replace the oldest take, or Stop recording |

### Colour themes

The **THEMES** page has 24. Tap one and the background, lanes, buttons and pad lights all change together. The theme is saved with
the project. The colours are in one table, `src/themes.h`.

![The themes page](docs/themes.png)

### From the pads

Takes can also run from the 16 pads, lit in the theme's colours. This needs the MPC Pads addin 0.2.0 or later, which is not
published yet. Without it, everything works from the screen. The **PADS** page shows this map, and its button hands the pads back to
MPC or takes them again. The pads play no sounds while Takes has them. Takes only has them while its screen is showing: on any other
screen the pads and their colours are MPC's again, and they come back to Takes when you return to it.

| | | | |
|---|---|---|---|
| 13 REC | 14 COMP | 15 next frame | 16 pads off |
| 9 DELETE | 10 UNDO | 11 CLEAR (twice) | 12 SAVE COMP |
| 5 lane 5 | 6 lane 6 | 7 lane 7 | 8 lane 8 |
| 1 lane 1 | 2 lane 2 | 3 lane 3 | 4 lane 4 |

A lane pad picks the whole take. It is brightest for the take you hear, dimmer for one used elsewhere in the comp and dimmest for
the rest, red while recording and dark when empty. With COMP on, play and **hold** a lane pad: that take goes into every part that
passes while you hold it. If you have Takes on several tracks, the last one you switched on has the pads.

## Good to know

- Takes are audio, also on instrument tracks. The notes you played are not kept.
- A pass can be up to 90 seconds long.
- With When Full on Replace, a new take replaces the oldest one that is not part of the comp, and its WAV stays on the drive. A
  silent pass replaces nothing. If every take is in the comp, recording waits until you delete one.
- Projects from 1.0.0 open as they were. Where they replaced the oldest take, they now open a new frame.
- After you have picked cells by hand, a new take no longer replaces your comp. Tap a lane number to go back to that.
- All takes share one loop length. The tempo can change: each cell stays on its beat, but the audio is not stretched.
- Files go to `MPC Documents/Takes/<date>/` on the internal drive or SD card. The project stores where they are and not the audio
  itself, so keep that folder with the project. Takes never deletes files.

## Installation

Takes is developed on MPC OS 3.11. On MPC OS 3.10.1 or later you don't need SSH:

1. Get `Takes-<version>-mpc-sdk.zip` from the [releases](https://github.com/jacob-sabella/mpc-vst-takes/releases). It has the Gen1
   (32-bit) and Gen2 (64-bit) builds, and MPC picks the right one.
2. Unzip it into a folder named exactly `VST2 Plugins` at the root of a drive MPC reads (a USB stick, an SD card or the internal
   drive), so that you have `<drive>/VST2 Plugins/jacob-sabella - VST - Takes/plugin.json`.
3. In MPC, open **Preferences > Enhancements** and switch on **Enhancements** and **External Plugin Support**.
4. Restart MPC and add Takes as an insert effect.

The per-build zips in a release (`-mpc-armv7.zip` for Gen1, `-mpc-aarch64.zip` for Gen2) have an installer for units with root
SSH, and their own `INSTALL.md`. Installing third-party plugins is unofficial, so back up first and use it at your own risk.

## Build and test

You need Python 3.9 or later, a C++17 compiler for the tests, and the
[MPC Plugin SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk), which is a submodule.

```sh
git clone --recurse-submodules https://github.com/jacob-sabella/mpc-vst-takes
cd mpc-vst-takes
python3 -m pip install -r tools/requirements.txt     # Pillow for the skin, zig for the ARM builds
ZIG=$(command -v python3) ./build.sh                 # the plugin folder for both MPC generations, into build/
tests/run.sh                                         # the engine: plain, ASan+UBSan, TSan
tests/host.sh                                        # the built plugin through the VST2 ABI
scripts/deploy.sh <device-ip> /storage               # over SSH, and restarts MPC
```

`src/engine.*` is the recorder and player, `src/Takes.cpp` the plugin, `src/pads.h` the pads and `tools/make_skin.py` the screen.

- MPC addresses parameters by index, so new ones only go at the end. `params.lock` lists the released order, and
  `scripts/check_params.py` compares the build with it.
- `skins/` is generated by `build.sh` and committed, because the release workflow builds from the committed copy.
  `scripts/check_skin.py` fails when it is out of date.

| Workflow | What it does |
|---|---|
| CI | on pushes to `main` and pull requests: the engine and host tests, and the parameter, version and skin checks |
| Build | on pushes to `main`: both ARM builds, checked with the SDK's validator and `scripts/check_binary.sh`, as an artifact |
| Secret Scan | TruffleHog over the whole history, on pushes to `main`, on pull requests and weekly |
| Release | started by hand: runs CI, then makes a draft release with [mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins)' shared workflow |

To release, set the version in `plugin.json` and `src/Takes.cpp`, then run Release with the same version (or as a dry run, which
only makes the zips). Install the draft's zip on a device before publishing it. `scripts/repo-settings.sh` applies the branch, tag and
Actions rules to the GitHub repository.

## Licence

MIT, see [LICENSE](LICENSE). The SDK is MIT too, © inMusic Brands. The lettering in the skin is set in Titillium Web (SIL OFL).

I built this with [Claude Code](https://claude.ai/code). It is not affiliated with or endorsed by Akai or inMusic.
