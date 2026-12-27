#!/usr/bin/env python3
"""Builds skins/ (artwork + TUI.json + Q-Links.json): the LANES page here, the SETUP page with the SDK's generator.

Usage: make_skin.py <sdk folder> <params.json>. Parameter numbers must match the enum in src/Takes.cpp.
"""
import json, math, os, random, re, shutil, subprocess, sys, tempfile
from PIL import Image, ImageChops, ImageDraw, ImageFont

SDK, PARAMS = sys.argv[1], sys.argv[2]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "skins")
LANES, CELLS = 8, 16
P = {p: i for i, p in enumerate("level monitor loop start lead nudge silence countin full pads theme rec delete undo clear save pick status info playhead".split())}
P_COMP, P_LANE, P_SLICE = 20, 20 + CELLS, 20 + CELLS + LANES
SLICE_FRAMES, LANE_FRAMES, PLAY_FRAMES = 251, 4, CELLS * 4 + 1
BG, TEXT, DIM, RED = "#0a0a10", "#ffffff", "#cfcfe0", "#ff2f56"
SRC = open(os.path.join(ROOT, "src", "themes.h")).read()          # the one table of colours, shared with the pad lights
THEME = [{"name": n, "top": "#" + a, "bottom": "#" + b, "lane": ["#" + x for x in re.findall(r"0x(\w{6})", l)], "rec": "#" + r} for n, a, b, l, r in
         re.findall(r'\{"([^"]+)", 0x(\w{6}), 0x(\w{6}), \{([^}]*)\}, 0x(\w{6})\}', SRC)]
SHARED = {k.lower(): int(v) for k, v in re.findall(r"k(Pads|Delete|Undo|Clear|Save)Colour = (\d)", SRC)}
THEMES = int(re.search(r"kThemes = (\d+)", SRC).group(1)); assert len(THEME) == THEMES and len(SHARED) == 5
X0, Y0, CW, RH = 120, 112, 72, 63           # grid origin, cell width, row height
SW, IH = CW // 2, RH - 4                    # one waveform slice: half a cell

def rgb(h): return tuple(int(h[i:i + 2], 16) for i in (1, 3, 5))
def mix(a, b, t): return tuple(round(x + (y - x) * t) for x, y in zip(rgb(a), rgb(b)))
def font(size, w="SemiBold"): return ImageFont.truetype(os.path.join(SDK, "tools/fonts", "TitilliumWeb-%s.ttf" % w), size)

def level(points, t):
    """Loudness 0..1 at t (0..1) through three points, eased, so neighbouring slices meet at the same height."""
    k = min(1, int(t * 2)); u = t * 2 - k; u = u * u * (3 - 2 * u)
    return points[k] + (points[k + 1] - points[k]) * u

# The page has two layers. Underneath, plain strips with one frame per theme (colour(), background()). On top, one set of
# art for all themes, see-through where the theme's colour should show and black or white at some strength elsewhere.
def shade(v): return (0, 0, 0, round(255 * v))
def glow(v): return (255, 255, 255, round(255 * v))

def background():
    im = Image.new("RGB", (4, 628 * THEMES)); d = ImageDraw.Draw(im)
    for f, t in enumerate(THEME):
        for y in range(628): d.line([0, f * 628 + y, 4, f * 628 + y], fill=mix(t["top"], t["bottom"], min(1, y / 560)))
    im.save(OUT + "/background.png")

def colour(which, h, w=4, radius=0):
    """A strip of one theme colour (a lane number, "rec" or a hex colour) as an image name; made once."""
    name = "c_%s_%d_%d.png" % (str(which).strip("#"), w, h)
    if not os.path.exists(OUT + "/" + name):
        im = Image.new("RGBA" if radius else "RGB", (w, h * THEMES)); d = ImageDraw.Draw(im)
        for f, t in enumerate(THEME):
            c = rgb(t["lane"][which] if isinstance(which, int) else t["rec"] if which == "rec" else which)
            d.rounded_rectangle([0, f * h, w - 1, f * h + h - 1], radius, fill=c)
        im.save(OUT + "/" + name)
    return name

def slice_strip():
    """Every shape a half cell of a take can have. Slices touch, so a lane reads as one waveform."""
    im = Image.new("RGBA", (SW, IH * SLICE_FRAMES)); d = ImageDraw.Draw(im); size = [0.03, 0.24, 0.48, 0.74, 0.97]
    d.rectangle([0, 0, SW, IH - 1], fill=shade(0.90))
    for f in range(1, SLICE_FRAMES):
        y, on, k = f * IH, f > 125, (f - 1) % 125
        points, mid, rnd = [size[k // 25], size[k // 5 % 5], size[k % 5]], y + (IH - 1) / 2, random.Random(k)
        d.rectangle([0, y, SW, y + IH - 1], fill=shade(0.66 if on else 0.84))
        peak, body = (glow(0), glow(0.55)) if on else (shade(0.56), shade(0.40))
        for x in range(SW):
            r = level(points, (x + 0.5) / SW) * (IH / 2 - 3)
            for ink, h in ((peak, r * rnd.uniform(0.62, 1)), (body, r * rnd.uniform(0.34, 0.5))):
                d.line([x, round(mid - max(0.5, h)), x, round(mid + max(0.5, h))], fill=ink)
        if on: d.rectangle([0, y, SW, y + 2], fill=glow(0)); d.rectangle([0, y + IH - 3, SW, y + IH - 1], fill=glow(0))
    return im

def lane_strip():
    w, h = 104, IH; im = Image.new("RGBA", (w, h * LANE_FRAMES)); d = ImageDraw.Draw(im)
    for f, (fill, line) in enumerate([(shade(0.90), None), (shade(0.72), None), (shade(0.45), rgb(TEXT)), ((150, 0, 30, 255), rgb(RED))]):
        d.rectangle([0, f * h, w - 1, f * h + h - 1], fill=fill, outline=line, width=3 if line else 0)
        if f in (1, 2): d.rectangle([7, f * h + 9, 13, f * h + h - 10], fill=glow(0))
    return im

def button(text, w, h, on, dot=False):
    im = Image.new("RGBA", (w, h)); d = ImageDraw.Draw(im)
    if not on: d.rounded_rectangle([2, 2, w - 3, h - 3], 10, fill=shade(0.76))
    f = font(28 if dot else 25, "Bold"); tw = d.textlength(text, font=f); x = (w - tw) / 2 + (16 if dot else 0)
    ink = (0, 0, 0, 255) if on else rgb(TEXT)
    if dot: d.ellipse([x - 34, h / 2 - 11, x - 12, h / 2 + 11], fill=ink if on else glow(0))
    d.text((x, h / 2), text, font=f, fill=ink, anchor="lm")
    return im

def playhead_strip():
    w, h = CW * CELLS, 12; im = Image.new("RGBA", (w, h * PLAY_FRAMES)); d = ImageDraw.Draw(im)
    for f in range(PLAY_FRAMES):
        d.rectangle([0, f * h + 5, w, f * h + 7], fill=glow(0.25))
        if f: x = (f - 1) * CW // 4; d.rounded_rectangle([x, f * h + 1, x + CW // 4, f * h + 10], 4, fill=rgb(TEXT))
    return im

# ---- TUI.json pieces ----
def entry(name, kind, data, x, y, w, h, param=None):
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": kind, "data": data},
            "handle remapping": {"version": 1, "map": [] if param is None else [{"key": "Data", "value": "Parameter %d" % param}]},
            "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
                       "boundsType": "Absolute", "bounds": "%d %d %d %d" % (x, y, w, h)}}
def strip(name, image, frames, param, *box):
    return entry(name, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": image, "numFrames": frames, "handleName": "Data"}, *box, param=param)
def label(name, param, size, colour, just, *box, style="SemiBold"):
    return entry(name, "Label", {"version": 1, "textStyle": {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": style, "height": size},
                 "colour": "ff" + colour[1:], "justification": just + " verticallyCentred", "case": "Original"}, "type": "Value", "handleName": "Data"}, *box, param=param)
def themed(name, image, *box): return strip(name, image, THEMES, P["theme"], *box)
def press(name, on, off, param, step, group, *box):
    return entry(name, "Button", {"version": 2, "onImage": on, "offImage": off, "buttonId": step, "numButtonsInGroup": group,
                 "handleName": "Data", "gestureBehaviour": "Instant"}, *box, param=param)

def lanes_page():
    c = []
    for key, text, x, w in [("rec", "REC", 16, 160), ("pads", "PADS", 652, 100), ("delete", "DELETE", 762, 116), ("undo", "UNDO", 888, 98),
                            ("clear", "CLEAR", 996, 106), ("save", "SAVE COMP", 1112, 160)]:
        for on in (0, 1): button(text, w, 76, on, key == "rec").save("%s/%s_%s.png" % (OUT, key, "on" if on else "off"))
        c.append(themed(text.title() + " colour", colour(SHARED.get(key, "rec"), 76, w, 12), x, 10, w, 76))
        c.append(press(text.title(), key + "_on.png", key + "_off.png", P[key], 1, 1, x, 10, w, 76))
    c.append(label("Status text", P["status"], 28.0, TEXT, "left", 194, 8, 452, 44))
    c.append(label("Grid text", P["info"], 24.0, DIM, "left", 194, 50, 452, 36, style="Regular"))
    c.append(strip("Position", "playhead.png", PLAY_FRAMES, P["playhead"], X0, 95, CW * CELLS, 12))
    for l in range(LANES):
        y = Y0 + l * RH
        c.append(themed("Lane %d colour" % (l + 1), colour(l, IH), 8, y, 104, IH))
        c.append(themed("Lane %d wave colour" % (l + 1), colour(l, IH), X0, y, CW * CELLS, IH))
        c.append(strip("Lane %d" % (l + 1), "lane.png", LANE_FRAMES, P_LANE + l, 8, y, 104, IH))
        c.append(label("Lane %d take" % (l + 1), P_LANE + l, 30.0, TEXT, "horizontallyCentred", 20, y, 88, IH, style="Bold"))
        c.append(press("Lane %d pick" % (l + 1), "hit_lane.png", "hit_lane.png", P["pick"], l + 1, LANES + 1, 8, y, 104, IH))
        for k in range(CELLS):
            for s in (2 * k, 2 * k + 1):
                c.append(strip("L%dW%d" % (l + 1, s + 1), "wave.png", SLICE_FRAMES, P_SLICE + l * CELLS * 2 + s, X0 + s * SW, y, SW, IH))
            c.append(press("L%dC%d pick" % (l + 1, k + 1), "hit_cell.png", "hit_cell.png", P_COMP + k, l + 1, LANES + 1, X0 + k * CW, y - 2, CW, RH))
    return tab("LANES", 0, c)

def tab(name, index, c):
    fill = {"version": 1, "colour": "ff" + BG[1:], "image": ""}
    return {"version": 1, "tabName": name, "fnKeyIndex": index, "fnKeySubIndex": 0, "componentDefinition": {
        "version": 2, "actions": [], "backgroundData": {"version": 1, "focussed": fill, "unfocussed": fill},
        "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": [themed("Background", "background.png", 0, 0, 1280, 628)] + c},
        "qlinkBoundsData": []}

def pads_page(index):
    """What each hardware pad does, laid out and coloured as on the device: pad 1 at the bottom left."""
    im = Image.new("RGBA", (1280, 628)); d = ImageDraw.Draw(im); c = []
    pads = {13: ("REC", "", "rec"), 14: ("COMP", "hold a lane to use it", "#ffffff"), 16: ("PADS OFF", "back to MPC", SHARED["pads"]),
            9: ("DELETE", "selected take", SHARED["delete"]), 10: ("UNDO", "last delete", SHARED["undo"]),
            11: ("CLEAR", "tap twice", SHARED["clear"]), 12: ("SAVE COMP", "writes a WAV", SHARED["save"])}
    pads.update({n: ("LANE %d" % n, "", n - 1) for n in range(1, 9)})
    for n in range(1, 17):
        x, y = 24 + (n - 1) % 4 * 310, 14 + (3 - (n - 1) // 4) * 152; name, sub, which = pads.get(n, ("", "", None))
        if which is None: d.rectangle([x, y, x + 301, y + 143], fill=shade(0.5), outline=glow(0.2), width=3)
        else:
            c.append(themed("Pad %d colour" % n, colour(which, 144), x, y, 302, 144))
            d.rectangle([x + 4, y + 4, x + 297, y + 139], fill=shade(0.62))
        d.text((x + 16, y + 10), str(n), font=font(24), fill=rgb(DIM))
        d.text((x + 151, y + (62 if sub else 72)), name, font=font(38, "Bold"), fill=rgb(TEXT), anchor="mm")
        d.text((x + 151, y + 108), sub, font=font(26), fill=rgb(TEXT), anchor="mm")
    im.save(OUT + "/pads_map.png")
    return tab("PADS", index, c + [entry("Pad map", "Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": "pads_map.png"}, 0, 0, 1280, 628)])

def themes_page(index):
    """Every theme as a tile in its own colours, 6 across: tap one."""
    c, w, h = [], 202, 146
    for i, t in enumerate(THEME):
        for on in (0, 1):
            im = Image.new("RGB", (w, h)); d = ImageDraw.Draw(im)
            for y in range(h): d.line([0, y, w, y], fill=mix(t["top"], t["bottom"], y / h))
            size = 28
            while d.textlength(t["name"], font=font(size, "Bold")) > w - 16: size -= 1
            d.text((w / 2, 34), t["name"], font=font(size, "Bold"), fill=rgb(TEXT), anchor="mm")
            for l, colr in enumerate(t["lane"]): x = 11 + l % 4 * 46; y = 64 + l // 4 * 36; d.rectangle([x, y, x + 41, y + 31], fill=rgb(colr))
            d.rectangle([0, 0, w - 1, h - 1], outline=rgb(TEXT) if on else mix(t["top"], t["lane"][0], 0.5), width=6 if on else 2)
            im.save("%s/theme%d_%d.png" % (OUT, i, on))
        c.append(press("Theme " + t["name"], "theme%d_1.png" % i, "theme%d_0.png" % i, P["theme"], i, THEMES, 14 + i % 6 * 210, 10 + i // 6 * 154, w, h))
    return tab("THEMES", index, c)

# MPC's overlay widgets have two "version" keys in a row, and MPC needs both (SDK docs/ui-reference.md 1.8): keep the first
# under another name while the page is a dict, and write it back as it was. Without it their pop-ups come up empty.
FIRST = "version (first)"
def read_tui(path): return json.load(open(path), object_pairs_hook=lambda p: dict([(FIRST, p[0][1])] + p[1:] if [k for k, _ in p[:2]] == ["version"] * 2 else p))
def write_tui(tui, path):
    text = json.dumps(tui, indent=1).replace('"%s"' % FIRST, '"version"').replace("ff19c6e0", "ffffffff")
    assert '"additionalData": "menu overlay"' not in text, "MPC opens its own menu empty for a VST2 plugin: use the knob pop-up"
    assert len(re.findall(r'"version": \d+,\s*"version"', text)) == len(re.findall(r'"type": "\w+Overlay"', text)), "an overlay lost a version key"
    open(path, "w").write(text)

def main():
    shutil.rmtree(OUT, ignore_errors=True)
    subprocess.run([sys.executable, os.path.join(SDK, "tools/gen_ui.py"), "--params", PARAMS, "--ui", os.path.join(ROOT, "ui.json"), "--out", OUT,
                    "--kit-cache", os.path.join(ROOT, "build")], check=True)
    background(); slice_strip().save(OUT + "/wave.png"); lane_strip().save(OUT + "/lane.png")
    knob = Image.open(OUT + "/knob_uni.png").convert("RGBA"); r, g, b, a = knob.split()      # the SDK kit's cyan arc, in white for any theme
    v = ImageChops.lighter(ImageChops.lighter(r, g), b); Image.merge("RGBA", (v, v, v, a)).save(OUT + "/knob_uni.png")
    for name in ("seg3_on.png", "toggle_on.png"):                                             # and its cyan buttons, in grey dark enough for white text
        im = Image.open(OUT + "/" + name).convert("RGBA"); g = im.convert("L").point(lambda v: v * 3 // 4); Image.merge("RGBA", (g, g, g, im.getchannel("A"))).save(OUT + "/" + name)
    playhead_strip().save(OUT + "/playhead.png")
    hit = Image.new("RGBA", (CW, RH)); ImageDraw.Draw(hit).line([0, 2, 0, IH + 1], fill=(255, 255, 255, 34)); hit.save(OUT + "/hit_cell.png")   # a faint line where you can cut
    Image.new("RGBA", (104, IH)).save(OUT + "/hit_lane.png")
    path = OUT + "/TUI.json"; tui = read_tui(path); tabs = tui["pageData"]["tabs"]
    for t in tabs: t["fnKeyIndex"] += 1
    for t in tabs: t["componentDefinition"]["componentsData"].insert(0, themed("Background", "background.png", 0, 0, 1280, 628))
    tabs.insert(0, lanes_page()); tabs.append(pads_page(len(tabs))); tabs.append(themes_page(len(tabs)))
    # MPC needs the step names of a radio group's parameter: without them its buttons select nothing.
    steps = ["-"] + ["Lane %d" % (l + 1) for l in range(LANES)]
    tui["pageData"]["replacementStrings"] += [{"key": "Parameter %d" % p, "value": steps} for p in [P["pick"]] + list(range(P_COMP, P_COMP + CELLS))]
    tui["pageData"]["replacementStrings"].append({"key": "Parameter %d" % P["theme"], "value": [t["name"] for t in THEME]})
    # MPC silently rejects the whole skin (every page blank) when a tab lacks one of these; the SDK's validator does not notice.
    for t in tabs: assert list(t) == ["version", "tabName", "fnKeyIndex", "fnKeySubIndex", "componentDefinition", "qlinkBoundsData"], t["tabName"]
    write_tui(tui, path)
    path = OUT + "/Q-Links.json"; q = json.load(open(path)); m = q["Screen Mode Q-Links"]["map"]
    for t in m: t["Tab"] += 1
    first = json.loads(json.dumps(m[0])); first["Tab"] = 1; m.insert(0, first)
    last = json.loads(json.dumps(m[0])); last["Q-Links"] = {k: -1 for k in last["Q-Links"]}
    for n in (len(tabs) - 1, len(tabs)): m.append(dict(last, Tab=n))
    json.dump(q, open(path, "w"), indent=1)

main()
