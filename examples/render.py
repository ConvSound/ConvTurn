# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Recreate the two listening comparisons from the bundled PCM inputs."""

import argparse
from pathlib import Path

import numpy as np
from scipy.io import wavfile

from convturn._auto import NoteCorrection
from convturn._stream import HOP, render


def save(path: Path, rate: int, samples: np.ndarray) -> None:
    pcm = np.rint(samples * 32768.0)
    if not np.isfinite(pcm).all() or pcm.min() < -32768 or pcm.max() > 32767:
        raise ValueError(f"Cannot encode {path.name} without clipping")
    with path.open("xb") as stream:
        wavfile.write(stream, rate, pcm.astype(np.int16))
    print(path, flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for the rendered WAVs")
    args = parser.parse_args()
    try:
        args.output.mkdir(parents=True)
    except FileExistsError:
        parser.error(f"output already exists: {args.output}")
    source = Path(__file__).resolve().parent / "audio"
    for voice in ("male", "female"):
        rate, pcm = wavfile.read(source / f"{voice}.wav")
        x = pcm.astype(np.float32) / 32768.0
        # Quantize the renderer output once, before the public API's float32 cast.
        shifted = render(x, rate, pitch_ratio=2 ** (1 / 12))
        save(args.output / f"{voice}-plus1.wav", rate, shifted)
        control = NoteCorrection("C", "chromatic", 1., 80., HOP / rate)
        tuned = render(x, rate, control=control)
        save(args.output / f"{voice}-auto.wav", rate, tuned)


if __name__ == "__main__":
    main()
