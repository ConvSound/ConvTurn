# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Process one mono PCM WAV file from the command line."""

import argparse
from pathlib import Path
import wave

from . import __version__, auto_tune, pitch_shift
from ._auto import ROOTS, SCALES
from ._stft import read_wav_file, write_wav_file


def main() -> None:
    parser = argparse.ArgumentParser(prog="convturn", description=__doc__)
    parser.add_argument("--version", action="version", version=f"ConvTurn {__version__}")
    commands = parser.add_subparsers(dest="command", required=True)
    pitch = commands.add_parser("pitch", help="shift by a fixed number of semitones")
    auto = commands.add_parser("auto", help="correct detected notes toward a scale")
    for command in (pitch, auto):
        command.add_argument("input", type=Path, help="mono integer PCM WAV")
        command.add_argument("output", type=Path, help="new output WAV file")
    pitch.add_argument("--semitones", required=True, type=float, help="-12 to +12; accepts fractions")
    auto.add_argument("--key", choices=ROOTS, default="C")
    auto.add_argument("--scale", choices=SCALES, default="chromatic")
    auto.add_argument("--strength", type=float, default=1.0, help="0 (dry) to 1 (full)")
    auto.add_argument("--mode", choices=("speech", "singing"), default="speech",
                      help="speech (default) or singing (44.1 or 48 kHz)")
    auto.add_argument("--retune-ms", type=float, help="smoothing in ms (speech 80, singing 14)")
    args = parser.parse_args()
    try:
        if args.output.exists() or args.output.is_symlink():
            parser.error(f"output already exists: {args.output}")
        x, rate, channels, width = read_wav_file(args.input)
        if args.command == "pitch":
            y = pitch_shift(x, rate, args.semitones)
        else:
            y = auto_tune(
                x, rate, key=args.key, scale=args.scale,
                strength=args.strength, retune_ms=args.retune_ms, mode=args.mode,
            )
        write_wav_file(args.output, y, rate, channels, width)
    except (OSError, wave.Error, ValueError, TypeError, EOFError) as exc:
        parser.error(str(exc) or "invalid WAV file")


if __name__ == "__main__":
    main()
