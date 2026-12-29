# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Send the two bundled mono examples to the VST3 host for in-memory checks."""

import argparse
from pathlib import Path
import subprocess
import sys

import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="CMake Release build directory")
    parser.add_argument("--mode", choices=("singing", "speech"), default="singing",
                        help="Auto controller to check on the same two recordings")
    args = parser.parse_args()
    host = args.build / "bin" / "Release" / "ct_vst_host"
    if sys.platform == "win32":
        host = host.with_suffix(".exe")
    plugin = args.build / "VST3" / "Release" / "ConvTurnRT.vst3"
    audio = Path(__file__).resolve().parents[2] / "examples" / "audio"
    for name in ("male.wav", "female.wav"):
        rate, pcm = wavfile.read(audio / name)
        if pcm.ndim != 1 or pcm.dtype != np.int16:
            raise ValueError(f"expected mono PCM16 for {name}")
        voice = resample_poly(pcm.astype(np.float64) / 32768, 48000, rate)
        print(name, flush=True)
        subprocess.run(
            [host, plugin, f"--voice={args.mode}"], input=voice.astype("<f8").tobytes(), check=True
        )


if __name__ == "__main__":
    main()
