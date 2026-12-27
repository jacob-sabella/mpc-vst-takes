# Takes (MPC VST Plugin)

[![CI](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/ci.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/ci.yml)
[![Build](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/build.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/build.yml)
[![Secret Scan](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/secrets.yml/badge.svg)](https://github.com/jacob-sabella/mpc-vst-takes/actions/workflows/secrets.yml)

Loop recording with take lanes for Akai MPC standalones, as an insert effect. Takes keeps every pass of the loop in its own
lane, and you tap the parts you want to build one comp, like takes in a desktop DAW. The lanes live inside the plugin, so they
don't use up tracks.

![The lanes page](docs/lanes.png)

**Status: 1.0.0.** I have used recording a guitar, the lanes and cells, DELETE, UNDO, CLEAR, SAVE COMP, a 2-bar lead-in, the colour
themes and the pads on an MPC Key 37 (MPC OS 3.11). These pass the offline tests but have not been tried on a device yet: Count-In,
Stop at 8, replacing the oldest take, waiting for the next loop start, and reloading a saved project. No other MPC has been tested.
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

### Recording only a section, with a lead-in

On **SETUP**, choose **Start Bar** and **Length**, and a **Lead-In** if you want a run-up. For bars 5 to 8 with one bar of lead-in,
set 5, 4 Bars and 1 Bar. MPC doesn't let a plugin set its loop, so Takes tells you what to set: `SET MPC LOOP TO BARS 4-8`. Every
pass then plays bar 4 first and records bars 5 to 8. You hear yourself in the lead-in, and the status line counts the beats down.

With Start Bar on MPC Loop, the lead-in is taken from the front of whatever MPC is looping.

![The setup page](docs/setup.png)

### Count-in

If there are no bars to run up with, for example when the section starts at bar 1, set **Count-In** to 1 or 2 bars. You then hear
clicks before every take, higher on the first beat of each bar. They are never recorded.

A plugin can't make MPC wait, so the clicks need somewhere to play. When MPC loops only the section, Takes records every other
pass: one plays with the clicks at its end, and the next is recorded. If MPC's loop also has a lead-in at least as long as the
count-in, the clicks play there and every pass is recorded.

### Controls

| Control | What it does |
|---|---|
| DELETE / UNDO | removes the selected take, and brings the last one back |
| CLEAR | removes every take after a second tap. The WAV files stay on the drive |
| SAVE COMP | writes the comp as a WAV |
| Start Bar, Length | the section to record. MPC Loop follows MPC's own loop |
| Lead-In | up to 4 bars played before the section on every pass, and not recorded |
| Count-In | 1 or 2 bars of clicks before every take. Off by default |
| Monitor | Auto: you hear yourself while recording and the comp on playback. Live + Comp: both. Comp Only: never yourself on playback |
| Comp Level | the volume of the takes |
| Nudge | plays takes up to 50 ms earlier, to make up for input delay |
| Skip Below | passes quieter than this are not kept |
| Stop at 8 | On: REC switches off after the eighth take. Off (the default): a new take replaces the oldest one |

### Colour themes

The **THEMES** page has 24. Tap one and the background, lanes, buttons and pad lights all change together. The theme is saved with
the project. The colours are in one table, `src/themes.h`.

![The themes page](docs/themes.png)

### From the pads

Takes can also run from the 16 pads, lit in the theme's colours. This needs the MPC Pads addin 0.2.0 or later, which is not
published yet. Without it, everything works from the screen. The **PADS** page shows this map, and its button hands the pads back to
MPC or takes them again. The pads play no sounds while Takes has them.

| | | | |
|---|---|---|---|
| 13 REC | 14 COMP | 15 | 16 pads off |
| 9 DELETE | 10 UNDO | 11 CLEAR (twice) | 12 SAVE COMP |
| 5 lane 5 | 6 lane 6 | 7 lane 7 | 8 lane 8 |
| 1 lane 1 | 2 lane 2 | 3 lane 3 | 4 lane 4 |

A lane pad picks the whole take. It is brightest for the take you hear, dimmer for one used elsewhere in the comp and dimmest for
the rest, red while recording and dark when empty. With COMP on, play and **hold** a lane pad: that take goes into every part that
passes while you hold it. If you have Takes on several tracks, the last one you switched on has the pads.

## Good to know

- Takes are audio, also on instrument tracks. The notes you played are not kept.
- There are 8 lanes, up to 90 seconds a pass. When they are full, each new take replaces the oldest one that is not part of the
  comp, and its WAV stays on the drive. A silent pass replaces nothing. If all 8 are in the comp, recording waits until you delete one.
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
