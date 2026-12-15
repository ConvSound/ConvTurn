# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
from __future__ import annotations

import struct
import wave
from dataclasses import dataclass, field
from pathlib import Path
from typing import BinaryIO, Callable

import numpy as np
from scipy.signal.windows import hann


@dataclass(slots=True)
class STFTConfig:
    """Frame geometry and analysis/synthesis windows for weighted overlap-add."""

    frame_size: int = 1024
    analysis_hop: int = 256
    synthesis_hop: int | None = None
    analysis_window_type: str = "hann"
    synthesis_window_type: str | None = None
    ola_normalize_eps: float = 1e-8

    analysis_window: np.ndarray = field(init=False, repr=False)
    synthesis_window: np.ndarray = field(init=False, repr=False)
    analysis_window_2d: np.ndarray = field(init=False, repr=False)
    synthesis_window_2d: np.ndarray = field(init=False, repr=False)
    ola_norm_window: np.ndarray = field(init=False, repr=False)

    def __post_init__(self) -> None:
        if self.frame_size <= 0:
            raise ValueError("frame_size must be > 0")
        if self.analysis_hop <= 0:
            raise ValueError("analysis_hop must be > 0")

        if self.synthesis_hop is None:
            self.synthesis_hop = self.analysis_hop
        if self.synthesis_hop != self.analysis_hop:
            raise ValueError("Pitch processing requires equal analysis and synthesis hops")

        if self.synthesis_window_type is None:
            self.synthesis_window_type = self.analysis_window_type

        self.analysis_window = self.build_window(
            self.analysis_window_type, self.frame_size
        )
        self.synthesis_window = self.build_window(
            self.synthesis_window_type, self.frame_size
        )

        self.analysis_window_2d = self.analysis_window[:, None]
        self.synthesis_window_2d = self.synthesis_window[:, None]

        self.ola_norm_window = self.analysis_window * self.synthesis_window

    @staticmethod
    def build_window(kind: str, frame_size: int) -> np.ndarray:
        kind = kind.lower()
        if kind == "hann":
            return hann(frame_size, sym=False).astype(np.float32)
        if kind in {"sqrt_hann", "sqrt-hann", "root_hann", "root-hann"}:
            return np.sqrt(hann(frame_size, sym=False)).astype(np.float32)
        if kind in {"rect", "rectangular", "boxcar", "ones"}:
            return np.ones(frame_size, dtype=np.float32)
        raise ValueError(
            f"Unsupported window kind: {kind}. Supported: hann, sqrt_hann, rect"
        )


@dataclass(slots=True)
class FrameContext:
    """Frame offsets and unwindowed input for the onset clock."""

    stft: STFTConfig
    sample_rate: int
    channels: int
    frame_index: int
    analysis_offset: int
    synthesis_offset: int
    valid_input_length: int
    # Unwindowed real samples only; overlap and preview padding are handled by the processor.
    input_samples: np.ndarray | None = field(default=None, repr=False, compare=False)


Processor = Callable[[np.ndarray, FrameContext], np.ndarray]


def decode_pcm_to_float(raw_bytes: bytes, sample_width: int) -> np.ndarray:
    """Decode integer PCM to nominally [-1, 1) float32 samples."""
    if sample_width == 1:
        data = np.frombuffer(raw_bytes, dtype=np.uint8).astype(np.float32)
        return (data - 128.0) / 128.0

    if sample_width == 2:
        data = np.frombuffer(raw_bytes, dtype="<i2").astype(np.float32)
        return data / 32768.0

    if sample_width == 3:
        data = np.frombuffer(raw_bytes, dtype=np.uint8)
        if data.size % 3 != 0:
            raise ValueError("Invalid 24-bit PCM byte length.")
        triplets = data.reshape(-1, 3).astype(np.int32)
        values = triplets[:, 0] | (triplets[:, 1] << 8) | (triplets[:, 2] << 16)
        values = (values ^ 0x800000) - 0x800000
        return values.astype(np.float32) / 8388608.0

    if sample_width == 4:
        data = np.frombuffer(raw_bytes, dtype="<i4").astype(np.float32)
        return data / 2147483648.0

    raise ValueError(f"Unsupported sample width: {sample_width}")


def encode_float_to_pcm(samples: np.ndarray, sample_width: int) -> bytes:
    """Clip and quantize floating-point samples to integer PCM."""
    samples = np.asarray(samples, dtype=np.float32)
    samples = np.clip(samples, -1.0, 1.0)

    if sample_width == 1:
        data = np.clip(np.round(samples * 128.0 + 128.0), 0, 255).astype(np.uint8)
        return data.tobytes()

    if sample_width == 2:
        data = np.clip(np.round(samples * 32768.0), -32768, 32767).astype(np.int16)
        return data.tobytes()

    if sample_width == 3:
        data = np.clip(np.round(samples * 8388608.0), -8388608, 8388607).astype(
            np.int32
        )
        packed = data & 0xFFFFFF
        byte_data = np.empty((packed.size, 3), dtype=np.uint8)
        byte_data[:, 0] = packed & 0xFF
        byte_data[:, 1] = (packed >> 8) & 0xFF
        byte_data[:, 2] = (packed >> 16) & 0xFF
        return byte_data.tobytes()

    if sample_width == 4:
        scaled = np.asarray(samples, dtype=np.float64) * 2147483648.0
        data = np.clip(
            np.round(scaled), -2147483648, 2147483647
        ).astype(np.int32)
        return data.tobytes()

    raise ValueError(f"Unsupported sample width: {sample_width}")


def _pcm_format(fmt: bytes, size: int) -> tuple[int, int]:
    if len(fmt) < 16:
        raise ValueError("Truncated WAV format")
    tag, channels, rate, _, align, bits = struct.unpack_from("<HHIIHH", fmt)
    if tag == 0xFFFE:  # WAVE_FORMAT_EXTENSIBLE: the subtype GUID selects the codec.
        pcm = bytes.fromhex("01000000 0000 1000 8000 00aa00389b71")
        if len(fmt) < 40 or fmt[24:40] != pcm:
            raise ValueError("Expected integer PCM WAV")
        extra, valid_bits = struct.unpack_from("<HH", fmt, 16)
        if not 22 <= extra <= size - 18 or valid_bits > bits:
            raise ValueError("Invalid extended WAV format")
    elif tag != 1:
        raise ValueError("Expected integer PCM WAV")
    if channels != 1:
        raise ValueError("Expected mono audio")
    if not 16000 <= rate <= 96000:
        raise ValueError("sample_rate must be from 16000 to 96000 Hz")
    if bits not in (8, 16, 24, 32) or align != bits // 8:
        raise ValueError("Expected 8, 16, 24 or 32 bit integer PCM")
    return rate, align


def _pcm_data(stream: BinaryIO) -> tuple[int, int, int]:
    # wave's accepted codecs vary by Python version. Check the format before
    # reading any audio, including extensible integer PCM on Python 3.11.
    header = stream.read(12)
    if header[:4] != b"RIFF" or header[8:] != b"WAVE":
        raise ValueError("Expected a RIFF WAV file")
    riff_size = struct.unpack_from("<I", header, 4)[0]
    end = min(8 + riff_size, stream.seek(0, 2))
    stream.seek(12)
    fmt = None
    while stream.tell() + 8 <= end:
        chunk = stream.read(8)
        if len(chunk) != 8:
            raise ValueError("Truncated WAV chunk")
        name, size = struct.unpack("<4sI", chunk)
        start = stream.tell()
        if start + size > end:
            raise ValueError("Truncated WAV data")
        if name == b"fmt ":
            fmt = _pcm_format(stream.read(min(size, 40)), size)
        elif name == b"data":
            if fmt is None or size % fmt[1]:
                raise ValueError("Invalid WAV data chunk")
            rate, width = fmt
            return rate, width, size
        stream.seek(start + size + (size & 1))  # RIFF chunks are word-aligned.
    raise ValueError("Missing WAV data")


def read_wav_file(input_path: Path) -> tuple[np.ndarray, int, int, int]:
    """Return float32 frames, sample rate, channel count and sample width in bytes."""
    with input_path.open("rb") as stream:
        rate, width, size = _pcm_data(stream)
        raw = stream.read(size)
        if len(raw) != size:
            raise ValueError("Truncated WAV data")
    return decode_pcm_to_float(raw, width).reshape(-1, 1), rate, 1, width


def write_wav_file(
    output_path: Path,
    samples_2d: np.ndarray,
    sample_rate: int,
    channels: int,
    sample_width: int,
) -> None:
    output_bytes = encode_float_to_pcm(samples_2d.reshape(-1), sample_width)

    with output_path.open("xb") as stream, wave.open(stream, "wb") as writer:
        writer.setnchannels(channels)
        writer.setsampwidth(sample_width)
        writer.setframerate(sample_rate)
        writer.writeframes(output_bytes)


def process_samples(
    samples: np.ndarray,
    sample_rate: int,
    stft: STFTConfig,
    processor: Processor,
) -> np.ndarray:
    """Window float32 input, process one frame at a time, then normalize overlap-add."""
    samples = np.asarray(samples, dtype=np.float32)
    if samples.ndim == 1:
        samples = samples[:, None]
    if samples.ndim != 2:
        raise ValueError("samples must be 1-D or 2-D [num_samples, channels]")

    num_input_samples, channels = samples.shape
    frame_starts = list(range(0, num_input_samples, stft.analysis_hop))
    if not frame_starts:
        frame_starts = [0]

    num_frames = len(frame_starts)
    full_output_len = (num_frames - 1) * stft.synthesis_hop + stft.frame_size

    output_accum = np.zeros((full_output_len, channels), dtype=np.float32)
    window_sum = np.zeros(full_output_len, dtype=np.float32)

    for frame_index, analysis_offset in enumerate(frame_starts):
        analysis_end = analysis_offset + stft.frame_size
        synthesis_offset = frame_index * stft.synthesis_hop
        synthesis_end = synthesis_offset + stft.frame_size

        chunk = samples[analysis_offset:analysis_end]

        frame_in = np.zeros((stft.frame_size, channels), dtype=np.float32)
        valid_len = chunk.shape[0]
        frame_in[:valid_len] = chunk

        frame_ana = frame_in * stft.analysis_window_2d

        ctx = FrameContext(
            stft=stft,
            sample_rate=sample_rate,
            channels=channels,
            frame_index=frame_index,
            analysis_offset=analysis_offset,
            synthesis_offset=synthesis_offset,
            valid_input_length=valid_len,
            input_samples=chunk,
        )

        frame_out = np.asarray(processor(frame_ana, ctx), dtype=np.float32)

        if frame_out.shape != frame_in.shape:
            raise ValueError(
                f"Processor must return shape {frame_in.shape}, but got {frame_out.shape}."
            )

        synth_frame = frame_out * stft.synthesis_window_2d

        output_accum[synthesis_offset:synthesis_end] += synth_frame
        window_sum[synthesis_offset:synthesis_end] += stft.ola_norm_window

    nz = window_sum > stft.ola_normalize_eps
    output_accum[nz, :] /= window_sum[nz, None]

    target_len = min(
        num_input_samples,
        full_output_len,
    )
    return output_accum[:target_len].astype(np.float32, copy=False)
