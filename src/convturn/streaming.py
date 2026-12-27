# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Block processing for a single 48 kHz voice."""

import numpy as np
from scipy.signal import resample_poly

from ._auto import NoteCorrection
from ._engine._center import GlideCorrection
from ._engine._processor import Processor
from ._engine._signal import H, SR, control

_FILE_RATES = (44100, SR)


class Stream:
    """Process one mono voice in consecutive blocks of 256 samples at 48 kHz.

    Use mode="pitch" for external ratios, "singing" to tune around the
    center of a sung note, or "speech" to follow the observed pitch.
    Use a new stream or reset the existing one for each independent input.
    """

    block_size = H
    sample_rate = SR

    def __init__(
        self,
        mode: str = "pitch",
        *,
        key: str = "C",
        scale: str = "chromatic",
        strength: float = 1.0,
        retune_ms: float | None = None,
    ):
        correction = None
        if mode == "pitch":
            if (key, scale, strength, retune_ms) != ("C", "chromatic", 1.0, None):
                raise ValueError("note controls require singing or speech mode")
        elif mode in ("singing", "speech"):
            if retune_ms is None:
                retune_ms = 14.0 if mode == "singing" else 80.0
            correction = NoteCorrection(key, scale, strength, retune_ms, H / SR)
            if mode == "singing":
                correction = GlideCorrection(correction)
        else:
            raise ValueError("mode must be pitch, singing or speech")
        self._processor = Processor(correction)

    def reset(self) -> None:
        """Discard audio, tracking and phase history, keeping the same settings."""
        correction = self._processor.correct
        if correction is not None:
            correction.update(None)
        self._processor = Processor(correction)

    def process(
        self, block: np.ndarray, ratio: float | np.ndarray | None = None, *, bypass: bool = False
    ) -> np.ndarray:
        """Return 256 float64 samples for this block, with no next-block read.

        In pitch mode, ratio is a linear multiplier in [0.8, 1.2], either
        constant or per sample. Unity stops further displacement. Bypass
        returns the input while continuing to track the voice and controls.
        """
        x = np.asarray(block)
        if x.dtype.kind != "f":
            raise TypeError("expected floating-point audio")
        x = x.astype(float, copy=False)
        if x.shape != (H,) or not np.isfinite(x).all():
            raise ValueError(f"expected {H} finite mono samples")
        if not isinstance(bypass, (bool, np.bool_)):
            raise TypeError("bypass must be boolean")
        if self._processor.correct is None:
            ratios = control(1.0 if ratio is None else ratio)
        elif ratio is not None:
            raise ValueError("Auto supplies its own pitch ratio")
        else:
            ratios = None
        return self._processor.process(x, ratios, bypass)


def _render(stream: Stream, samples: np.ndarray, rate: int, ratio: float | None = None):
    """Adapt whole clips to the block API. Pad only the incomplete final block."""
    x = samples.reshape(-1)
    if rate != SR:
        x = resample_poly(x.astype(float), SR, rate).astype(np.float32)
    y = np.empty(len(x), dtype=float)
    for start in range(0, len(x), H):
        block = x[start : start + H]
        size = len(block)
        if size < H:
            block = np.pad(block, (0, H - size))
        y[start : start + size] = stream.process(block, ratio)[:size]
    if rate != SR:
        y = resample_poly(y, rate, SR)[: samples.size]
    return y.astype(np.float32).reshape(samples.shape)
