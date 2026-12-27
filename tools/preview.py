#!/usr/bin/env python3
"""Draws the LANES page as the host test left it: preview.py <sdk> <screen.txt> <out.png> [tab name]"""
import json, os, sys
sdk, screen, out = sys.argv[1:4]; tab = sys.argv[4] if len(sys.argv) > 4 else "LANES"
sys.path.insert(0, os.path.join(sdk, "tools"))
import preview_ui as p
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
params = json.load(open(root + "/build/params.json"))["params"]; values, texts = {}, {}
for i, line in enumerate(open(screen)):
    left, texts[i] = line.rstrip("\n").split("\t"); values[i] = float(left.rsplit("=", 1)[1])
for i, q in enumerate(params): q["default"], q["display"], q["label"] = values[i], texts[i], q["label"] if i < 11 else ""
skins = root + "/build/jacob-sabella - VST - Takes/Plugin Skins"
tabs, problems, _ = p.render_file(skins + "/TUI.json", params, {}, p.validate.load_json_last_wins(skins + "/Q-Links.json")["Screen Mode Q-Links"], p.Fonts(), False)
[img.convert("RGB").save(out) for name, img, _ in tabs if name == tab]; print(len(problems), "problems", problems[:5])
