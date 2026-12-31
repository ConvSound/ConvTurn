# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Render the listening comparisons using the portable C++ tool or the Python API."""

import argparse
from pathlib import Path
import subprocess

import numpy as np
from scipy.io import wavfile


def save(path: Path, rate: int, samples: np.ndarray) -> None:
    pcm = np.rint(samples * 32768.0)
    if not np.isfinite(pcm).all() or pcm.min() < -32768 or pcm.max() > 32767:
        raise ValueError(f"Cannot encode {path.name} without clipping")
    with path.open("xb") as stream:
        wavfile.write(stream, rate, pcm.astype(np.int16))
    print(path, flush=True)


def render_python(x, rate, setting):
    from convturn import auto_tune, pitch_shift
    from python.controls import c_major, pitch_curve

    if setting == "plus1":
        return pitch_shift(x, rate, semitones=1)
    if setting == "auto":
        return auto_tune(x, rate, mode="singing")
    return (pitch_curve if setting == "curve" else c_major)(x, rate)


def render_native(executable, x, setting):
    result = subprocess.run(
        [executable, setting, str(len(x))], input=x.tobytes(), stdout=subprocess.PIPE, check=True
    )
    output = np.frombuffer(result.stdout, dtype=np.float32)
    if output.shape != x.shape:
        raise ValueError(f"Unexpected output length for {setting}")
    return output


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for the rendered WAVs")
    parser.add_argument("--renderer", type=Path, help="path to ct_render to match the bundled examples")
    args = parser.parse_args()
    if args.renderer:
        args.renderer = args.renderer.resolve()
        if not args.renderer.is_file():
            parser.error(f"renderer not found: {args.renderer}")
    try:
        args.output.mkdir(parents=True)
    except FileExistsError:
        parser.error(f"output already exists: {args.output}")
    source = Path(__file__).resolve().parent / "audio"
    for voice, extra in (("male", "curve"), ("female", "major")):
        rate, pcm = wavfile.read(source / f"{voice}.wav")
        if rate != 44100 or pcm.ndim != 1 or pcm.dtype != np.int16:
            raise ValueError(f"Expected 44.1 kHz mono PCM16 for {voice}")
        x = pcm.astype(np.float32) / 32768.0
        for setting in ("plus1", "auto", extra):
            if args.renderer:
                y = render_native(args.renderer, x, setting)
            else:
                y = render_python(x, rate, setting)
            save(args.output / f"{voice}-{setting}.wav", rate, y)


if __name__ == "__main__":
    main()
