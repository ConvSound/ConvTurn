# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Bundle the comparison player and eight WAVs into one offline HTML file."""

import argparse
import base64
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLAYER = HERE / "listen"


def data_url(path, mime):
    encoded = base64.b64encode(path.read_bytes()).decode("ascii")
    return f"data:{mime};base64,{encoded}"


def bundle():
    page = (PLAYER / "index.html").read_text(encoding="utf-8")
    style = (PLAYER / "style.css").read_text(encoding="utf-8")
    player = (PLAYER / "player.js").read_text(encoding="utf-8")
    page = page.replace('<link rel="stylesheet" href="style.css">', f"<style>{style}</style>")
    page = page.replace('<script src="player.js"></script>', f"<script>{player}</script>")
    for mark in ("ConvTurn", "ConvSound-Studio"):
        name = f"../../plugins/vst3/editor/art/{mark}.svg"
        page = page.replace(name, data_url(PLAYER / name, "image/svg+xml"))
    tracks = {}
    for voice, extra in (("male", "-curve"), ("female", "-major")):
        for suffix in ("", "-plus1", "-auto", extra):
            name = voice + suffix
            tracks[name] = data_url(HERE / "audio" / f"{name}.wav", "audio/wav")
    return page.replace('type="application/json">{}', 'type="application/json">' + json.dumps(tracks))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new HTML file")
    args = parser.parse_args()
    content = bundle()
    with args.output.open("x", encoding="utf-8") as fp:
        fp.write(content)
