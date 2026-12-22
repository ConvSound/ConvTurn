# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""ConvTurn's private IF-domain harmonic, texture and residual renderer."""

from __future__ import annotations

from collections.abc import Callable
from copy import deepcopy
from dataclasses import dataclass, fields, replace

import numpy as np
from scipy.fft import irfft, rfft

from ._dynamics import PartialDynamics
from ._gh import ResidualGH
from ._stft import FrameContext, STFTConfig, process_samples


def princarg(x: np.ndarray | float) -> np.ndarray | float:
    return (x + np.pi) % (2 * np.pi) - np.pi


@dataclass(slots=True)
class IFEncodedSpectrum:
    """
    One-frame instantaneous-frequency domain representation.

    magnitude:
        |X[k]| for each rFFT bin.
    inst_freq_hz:
        Estimated instantaneous frequency for each bin in Hz, derived from
        inter-frame phase advance.
    analysis_phase:
        Raw phase angle(X[k]) used to initialize synthesis phase and
        estimate partial phases.
    """

    magnitude: np.ndarray
    inst_freq_hz: np.ndarray
    analysis_phase: np.ndarray

@dataclass(slots=True)
class PeakKernelSafetyConfig:
    """Safety and peak-selection parameters for sinusoidal peak-kernel rendering."""

    peak_mode: str = "band_prominence"
    max_if_offset_bins: float = 0.75
    max_delta_bins: float = 0.75
    min_kernel_ratio: float = 0.10
    max_render_freq_hz: float = 8000.0
    amplitude_cap: float = 0.95
    local_prominence_db: float = 6.0
    local_prominence_radius_bins: int = 8

@dataclass(slots=True)
class PeakKernelTrackingConfig:
    """Cross-frame partial tracking parameters for peak-kernel rendering."""

    track_match_cents: float = 80.0
    transition_match_cents: float = 140.0
    velocity_prediction: float = 0.50
    max_velocity_prediction_cents: float = 80.0
    birth_fade_frames: int = 3
    max_miss_frames: int = 2
    harmonic_identity_hold_frames: int = 6
    death_decay: float = 0.5
    attack_alpha: float = 0.6
    release_alpha: float = 0.3
    phase_correction: float = 0.0

@dataclass(slots=True)
class PeakKernelHarmonicGateConfig:
    """Harmonic-branch admission control for peak-kernel candidates."""

    enabled: bool = True
    f0_min_hz: float = 70.0
    f0_max_hz: float = 400.0
    f0_search_max_freq_hz: float = 3000.0
    harmonic_gate_start_freq_hz: float = 3000.0
    harmonic_tolerance_cents: float = 35.0
    high_harmonic_tolerance_cents: float = 25.0
    # Compatibility field. Candidate admission uses the structure thresholds below.
    min_harmonic_weight: float = 0.25
    min_structure_weight: float = 0.10
    high_min_structure_weight: float = 0.10
    track_create_min_weight: float = 0.45
    track_update_min_weight: float = 0.25
    kernel_fit_radius_bins: int = 4
    min_kernel_fit: float = 0.60
    high_min_kernel_fit: float = 0.72
    contrast_low_db: float = 6.0
    contrast_mid_db: float = 15.0
    contrast_high_db: float = 25.0
    high_freq_contrast_scale: float = 0.75
    low_mid_contrast_floor: float = 0.50
    high_contrast_floor: float = 0.30
    guided_proposal: bool = True
    guided_proposal_low_hz: float = 1500.0
    guided_proposal_high_hz: float = 10000.0
    guided_min_f0_confidence: float = 0.50
    guided_min_prominence_db: float = 2.0
    guided_min_kernel_fit: float = 0.45
    guided_min_continuation_prominence_db: float = 1.0
    guided_min_continuation_kernel_fit: float = 0.20
    guided_track_prior_weight: float = 0.75
    guided_upper_prior_start_hz: float = 8000.0
    guided_upper_prior_end_hz: float = 10000.0
    guided_upper_prior_scale: float = 0.60
    guided_upper_render_support_scale: float = 0.0
    guided_search_fraction_f0: float = 0.35
    guided_f0_stability_cents: float = 120.0
    guided_f0_min_stable_frames: int = 2
    guided_f0_hold_frames: int = 3
    guided_f0_hold_confidence_scale: float = 0.90
    octave_hypothesis_parity_weight: float = 0.25
    octave_hypothesis_track_weight: float = 0.35
    octave_hypothesis_continuity_weight: float = 0.25
    transition_min_cents: float = 25.0
    transition_max_mad_cents: float = 55.0
    transition_f0_agreement_cents: float = 100.0
    transition_min_tracks: int = 3
    transition_min_track_age: int = 3
    low_f0_recovery: bool = True

@dataclass(slots=True)
class PeakKernelEnvelopeConfig:
    """Minimal spectral-envelope preservation for shifted harmonic rendering."""

    enabled: bool = True
    cepstral_lifter: int = 24
    alpha: float = 1.0
    min_gain: float = 0.10
    max_gain: float = 3.0
    log_floor_db: float = -120.0
    temporal_smoothing: float = 0.60
    direct_evidence_start_hz: float = 3000.0
    direct_evidence_floor: float = 0.35

@dataclass(slots=True)
class PeakKernelResidualConfig:
    """Frequency-dependent residual branch mix.

    The scalar residual_mix remains a global trim. This config shapes the
    residual by frequency so low-frequency old-F0 leakage can be suppressed
    while high-frequency breathiness/fricative texture is retained.
    """

    band_limited: bool = True
    low_edge_hz: float = 1000.0
    mid_edge_hz: float = 3000.0
    high_edge_hz: float = 12000.0
    low_mix: float = 0.12
    mid_mix: float = 0.45
    high_mix: float = 0.65
    air_mix: float = 0.95
    transition_hz: float = 800.0
    harmonic_mask: bool = False
    harmonic_mask_start_hz: float = 3000.0
    harmonic_mask_transition_hz: float = 1000.0
    harmonic_mask_strength: float = 0.75
    harmonic_mask_gamma: float = 1.0
    harmonic_mask_floor: float = 0.30
    harmonic_mask_smooth_bins: int = 3
    harmonic_mask_max: float = 0.95
    weak_shift: bool = True
    weak_shift_strength: float = 0.50
    weak_shift_mix: float = 1.00
    weak_shift_start_hz: float = 2500.0
    weak_shift_transition_hz: float = 1000.0
    # Narrow, full-strength de-pitched residual fill for the
    # 1.2kHz-3.5kHz voiced-texture band that sparse harmonic rendering does
    # not represent well. This is intentionally independent from the broader
    # residual weak-shift path.
    core_fill: bool = True
    core_fill_low_hz: float = 1200.0
    core_fill_high_hz: float = 3500.0
    core_fill_transition_hz: float = 800.0
    core_fill_shift_strength: float = 1.00
    core_fill_mix: float = 1.00
    core_fill_gain: float = 1.00
    core_fill_hole_aware: bool = True
    core_fill_hole_margin_db: float = 6.0
    core_fill_hole_range_db: float = 24.0
    risky_band_depitch: bool = True
    risky_band_low_hz: float = 8000.0
    risky_band_high_hz: float = 12000.0
    risky_band_transition_hz: float = 800.0
    risky_band_shift_strength: float = 1.00
    risky_band_mix: float = 1.00
    risky_band_gain: float = 1.00

@dataclass(slots=True)
class PeakKernelTextureConfig:
    """Harmonic-associated texture partition and output controls."""

    enabled: bool = False
    output_enabled: bool = False
    mix: float = 1.0
    low_freq_hz: float = 3500.0
    high_freq_hz: float = 10000.0
    transition_hz: float = 500.0
    inner_radius_bins: float = 0.75
    inner_transition_bins: float = 0.50
    outer_f0_fraction: float = 0.35
    outer_min_bins: float = 2.50
    outer_max_bins: float = 6.00
    outer_max_f0_fraction: float = 0.45

@dataclass(slots=True)
class PartialCandidate:
    """One frame-local sinusoidal partial observation derived from a spectral peak."""

    peak_bin: int
    b_src: float
    f_src_hz: float
    f_out_hz: float
    omega_src: float
    omega_out: float
    amplitude: float
    phase_src_est: float
    confidence: float
    prominence_db: float
    kernel_fit_score: float
    harmonic_error_cents: float
    harmonic_grid_score: float
    harmonic_index: int | None
    proposal_kind: str
    family_support: float
    track_support: float
    structure_weight: float
    contrast_weight: float
    contrast_gain: float
    render_weight: float
    subtract_weight: float
    harmonic_weight: float
    envelope_gain: float
    render_availability: float
    track_id: int | None = None

@dataclass(slots=True)
class PartialTrack:
    """A cross-frame oscillator state. Track identity replaces integer peak-bin identity."""

    track_id: int
    f_src_hz: float
    f_out_hz: float
    omega_src: float
    omega_out: float
    phase_src: float
    phase_out: float
    amplitude_smooth: float
    render_weight_smooth: float
    envelope_gain_smooth: float
    age: int
    miss_count: int
    last_peak_bin: int
    harmonic_index: int | None
    velocity_cents: float

@dataclass(slots=True)
class HarmonicTransition:
    """Frame-local coherent frequency motion shared by several partial tracks."""

    active: bool = False
    frequency_ratio: float = 1.0
    shift_cents: float = 0.0
    dispersion_cents: float = float("inf")
    support_count: int = 0

@dataclass(slots=True)
class HarmonicTexturePartition:
    """Texture and remaining spectra with per-bin track and remapping metadata."""

    texture_spectrum: np.ndarray
    remaining_spectrum: np.ndarray
    mask: np.ndarray
    owner_track_id: np.ndarray
    owner_source_bin: np.ndarray
    owner_output_bin: np.ndarray

@dataclass(slots=True)
class PeakKernelFrameComponents:
    """Output branches and exact source-side three-way partition for one frame."""

    harmonic_output: np.ndarray
    texture_output: np.ndarray
    remaining_output: np.ndarray
    residual_output: np.ndarray
    harmonic_source: np.ndarray
    texture_source: np.ndarray
    remaining_source: np.ndarray

@dataclass(slots=True)
class PeakKernelDiagnosticSignals:
    """WOLA-synthesized main output plus source-side and output-side stems."""

    output: np.ndarray
    harmonic_output: np.ndarray
    texture_output: np.ndarray
    remaining_output: np.ndarray
    harmonic_source: np.ndarray
    texture_source: np.ndarray
    remaining_source: np.ndarray

def cents_to_ratio(cents: float) -> float:
    """cents -> frequency ratio. +1200 cents = +1 octave = 2x."""
    return float(2.0 ** (cents / 1200.0))

class InstantaneousFrequencyVocoder:
    """
    Minimal IF-domain phase vocoder encoder/decoder.

    It converts:
        complex spectrum <-> magnitude + instantaneous_frequency

    Pitch shifting is performed outside the encoder/decoder by remapping the
    IFEncodedSpectrum before decode().
    """

    def __init__(self, frame_size: int, analysis_hop: int, synthesis_hop: int):
        if frame_size <= 0:
            raise ValueError("frame_size must be > 0")
        if analysis_hop <= 0:
            raise ValueError("analysis_hop must be > 0")
        if synthesis_hop <= 0:
            raise ValueError("synthesis_hop must be > 0")

        self.frame_size = frame_size
        self.analysis_hop = analysis_hop
        self.synthesis_hop = synthesis_hop

        num_bins = frame_size // 2 + 1
        k = np.arange(num_bins, dtype=np.float32)
        self.bin_omega = 2.0 * np.pi * k / frame_size
        self.bin_freq_hz_cache: dict[int, np.ndarray] = {}
        self.expected_analysis_advance = self.bin_omega * analysis_hop

        self.prev_phase: np.ndarray | None = None
        self.phase_acc: np.ndarray | None = None

    def _ensure_state(self, channels: int, num_bins: int) -> None:
        if self.prev_phase is None or self.phase_acc is None:
            self.prev_phase = np.zeros((channels, num_bins), dtype=np.float32)
            self.phase_acc = np.zeros((channels, num_bins), dtype=np.float64)

    def bin_freq_hz(self, sample_rate: int) -> np.ndarray:
        cached = self.bin_freq_hz_cache.get(sample_rate)
        if cached is not None:
            return cached
        freq = self.bin_omega * sample_rate / (2.0 * np.pi)
        freq = freq.astype(np.float32, copy=False)
        self.bin_freq_hz_cache[sample_rate] = freq
        return freq

    def encode(
        self,
        spectrum: np.ndarray,
        sample_rate: int,
        ch: int,
        frame_index: int,
    ) -> IFEncodedSpectrum:
        """
        Convert a complex rFFT spectrum into magnitude + instantaneous frequency.
        """
        magnitude = np.abs(spectrum).astype(np.float32, copy=False)
        phase = np.angle(spectrum).astype(np.float32, copy=False)

        if frame_index == 0:
            inst_omega = self.bin_omega.copy()
        else:
            prev_phase_ch = self.prev_phase[ch]
            delta_phase = phase - prev_phase_ch
            phase_deviation = delta_phase - self.expected_analysis_advance
            wrapped_deviation = princarg(phase_deviation)
            inst_omega = self.bin_omega + wrapped_deviation / self.analysis_hop

        inst_freq_hz = (inst_omega * sample_rate / (2.0 * np.pi)).astype(
            np.float32,
            copy=False,
        )
        return IFEncodedSpectrum(
            magnitude=magnitude,
            inst_freq_hz=inst_freq_hz,
            analysis_phase=phase,
        )

    def decode(
        self,
        encoded: IFEncodedSpectrum,
        sample_rate: int,
        ch: int,
        frame_index: int,
    ) -> np.ndarray:
        """
        Convert magnitude + instantaneous frequency back to a complex spectrum.
        """
        if frame_index == 0:
            phase = encoded.analysis_phase.astype(np.float64, copy=False)
        else:
            # Keep phase resolution independent of the duration of a sustained shift.
            inst_omega = encoded.inst_freq_hz.astype(np.float64, copy=False) * (2.0 * np.pi / sample_rate)
            phase = princarg(self.phase_acc[ch] + inst_omega * self.synthesis_hop)

        spectrum = encoded.magnitude * np.exp(1j * phase)
        self.phase_acc[ch] = phase
        return spectrum

    def update_analysis_state(self, encoded: IFEncodedSpectrum, ch: int) -> None:
        self.prev_phase[ch] = encoded.analysis_phase.astype(np.float32, copy=False)

def _interp_linear(values: np.ndarray, positions: np.ndarray) -> np.ndarray:
    """Linear interpolation over bin index positions, zero outside range."""
    n = values.shape[0]
    out = np.zeros_like(positions, dtype=np.float32)
    valid = (positions >= 0.0) & (positions <= (n - 1))
    if not np.any(valid):
        return out

    pos = positions[valid]
    k0 = np.floor(pos).astype(np.int32)
    k1 = np.minimum(k0 + 1, n - 1)
    alpha = (pos - k0).astype(np.float32)
    out[valid] = (1.0 - alpha) * values[k0] + alpha * values[k1]
    return out

def _interp_phase_unit(phase: np.ndarray, positions: np.ndarray) -> np.ndarray:
    """Interpolate phase by interpolating unit complex vectors, then taking angle."""
    unit = np.exp(1j * phase)
    real = _interp_linear(unit.real.astype(np.float32), positions)
    imag = _interp_linear(unit.imag.astype(np.float32), positions)
    return np.angle(real + 1j * imag).astype(np.float32, copy=False)

def gather_remap_if_spectrum(
    encoded: IFEncodedSpectrum,
    pitch_ratio: float,
) -> IFEncodedSpectrum:
    """
    Output-driven IF spectral remap.

    For each output bin k_out, gather from input position:
        k_src = k_out / pitch_ratio

    The weak-shift, core-fill and risky-band residual paths use this remap.
    Tracked partials are synthesized separately.
    """
    if pitch_ratio <= 0.0:
        raise ValueError("pitch_ratio must be > 0")

    num_bins = encoded.magnitude.shape[0]
    k_out = np.arange(num_bins, dtype=np.float32)
    k_src = k_out / float(pitch_ratio)

    magnitude = _interp_linear(encoded.magnitude, k_src)
    inst_freq_hz = _interp_linear(encoded.inst_freq_hz, k_src) * float(pitch_ratio)
    analysis_phase = _interp_phase_unit(encoded.analysis_phase, k_src)

    return IFEncodedSpectrum(
        magnitude=magnitude.astype(np.float32, copy=False),
        inst_freq_hz=inst_freq_hz.astype(np.float32, copy=False),
        analysis_phase=analysis_phase.astype(np.float32, copy=False),
    )

def find_spectral_peaks(
    magnitude: np.ndarray,
    peak_rel_threshold: float = 0.1,
) -> np.ndarray:
    """
    Minimal local-maximum peak picker for peak-region relocation.

    This intentionally mirrors the simple PV/IPL peak-picking intuition:
        mag[k] > mag[k-1]
        mag[k] >= mag[k+1]
        mag[k] > peak_rel_threshold * max(mag)

    DC and Nyquist are ignored.
    """
    mag = np.asarray(magnitude, dtype=np.float32)
    num_bins = mag.shape[0]
    if num_bins < 3:
        return np.array([], dtype=np.int32)

    max_mag = float(np.max(mag))
    if max_mag <= 0.0:
        return np.array([], dtype=np.int32)

    thresh = float(peak_rel_threshold) * max_mag
    peaks: list[int] = []
    for k in range(1, num_bins - 1):
        if mag[k] > mag[k - 1] and mag[k] >= mag[k + 1] and mag[k] > thresh:
            peaks.append(k)
    return np.asarray(peaks, dtype=np.int32)

def _is_local_maximum(mag: np.ndarray, k: int) -> bool:
    return bool(mag[k] > mag[k - 1] and mag[k] >= mag[k + 1])

def _local_median_excluding_center(mag: np.ndarray, k: int, radius_bins: int) -> float:
    radius_bins = max(1, int(radius_bins))
    left = max(1, k - radius_bins)
    right = min(len(mag) - 2, k + radius_bins)
    if right <= left:
        return 0.0
    local = np.concatenate((mag[left:k], mag[k + 1 : right + 1]))
    if local.size == 0:
        return 0.0
    return float(np.median(local))

def _kernel_band_relative_thresholds(
    sample_rate: int,
    threshold_scale: float,
) -> list[tuple[float, float, float]]:
    """Frequency bands and relative thresholds for peak-kernel peak picking."""
    nyquist = 0.5 * float(sample_rate)
    scale = float(threshold_scale) / 0.10 if threshold_scale > 0.0 else 1.0
    raw = [
        (0.0, 1000.0, 0.10),
        (1000.0, 3000.0, 0.05),
        (3000.0, 8000.0, 0.03),
        (8000.0, nyquist, 0.05),
    ]
    bands: list[tuple[float, float, float]] = []
    for low, high, rel in raw:
        high = min(high, nyquist)
        if high <= low:
            continue
        bands.append((low, high, float(np.clip(rel * scale, 1e-4, 1.0))))
    return bands

def find_spectral_peaks_for_kernel(
    magnitude: np.ndarray,
    sample_rate: int,
    frame_size: int,
    peak_rel_threshold: float = 0.1,
    peak_mode: str = "band_prominence",
    local_prominence_db: float = 6.0,
    local_prominence_radius_bins: int = 8,
) -> np.ndarray:
    """Peak picker for sinusoidal peak-kernel rendering.

    global:
        threshold relative to the largest magnitude in the frame.
    band:
        frequency-band relative threshold. This keeps weak high-frequency
        harmonics from being removed by strong low-frequency peaks.
    band_prominence:
        band threshold plus local-prominence check. This is the default for
        speech-like material to avoid rendering noise bumps as oscillators.
    """
    if peak_mode not in {"global", "band", "band_prominence"}:
        raise ValueError("peak_mode must be 'global', 'band', or 'band_prominence'.")

    mag = np.asarray(magnitude, dtype=np.float32)
    num_bins = mag.shape[0]
    if num_bins < 3:
        return np.array([], dtype=np.int32)

    if peak_mode == "global":
        return find_spectral_peaks(mag, peak_rel_threshold=peak_rel_threshold)

    peaks: set[int] = set()
    prominence_ratio = float(10.0 ** (float(local_prominence_db) / 20.0))
    for low_hz, high_hz, rel in _kernel_band_relative_thresholds(
        sample_rate=sample_rate,
        threshold_scale=peak_rel_threshold,
    ):
        low_bin = max(1, int(np.floor(low_hz * frame_size / sample_rate)))
        high_bin = min(num_bins - 2, int(np.ceil(high_hz * frame_size / sample_rate)))
        if high_bin < low_bin:
            continue

        band_mag = mag[low_bin : high_bin + 1]
        band_max = float(np.max(band_mag))
        if band_max <= 0.0:
            continue
        thresh = rel * band_max

        for k in range(low_bin, high_bin + 1):
            if not _is_local_maximum(mag, k):
                continue
            if float(mag[k]) <= thresh:
                continue
            if peak_mode == "band_prominence":
                local_median = _local_median_excluding_center(
                    mag, k, local_prominence_radius_bins
                )
                if local_median > 0.0 and float(mag[k]) < local_median * prominence_ratio:
                    continue
            peaks.add(k)

    if not peaks:
        return np.array([], dtype=np.int32)
    return np.asarray(sorted(peaks), dtype=np.int32)

def _scatter_contribution(
    dst: float,
    power: float,
    shifted_freq: float,
    phase: float,
    power_out: np.ndarray,
    freq_num: np.ndarray,
    weight_den: np.ndarray,
    phase_real: np.ndarray,
    phase_imag: np.ndarray,
    eps: float,
) -> None:
    """Shared linear power splat + weighted frequency/phase accumulator."""
    num_bins = power_out.shape[0]
    if dst < 0.0 or dst > float(num_bins - 1):
        return
    if power <= eps:
        return

    k0 = int(np.floor(dst))
    k1 = min(k0 + 1, num_bins - 1)
    alpha = dst - k0
    w0 = 1.0 - alpha
    w1 = alpha
    unit_real = float(np.cos(float(phase)))
    unit_imag = float(np.sin(float(phase)))

    def add_to_bin(k: int, w: float) -> None:
        if w <= 0.0:
            return
        weighted_power = w * power
        power_out[k] += weighted_power
        freq_num[k] += weighted_power * shifted_freq
        weight_den[k] += weighted_power
        phase_real[k] += weighted_power * unit_real
        phase_imag[k] += weighted_power * unit_imag

    add_to_bin(k0, w0)
    add_to_bin(k1, w1)

def _finalize_scatter_accumulators(
    power_out: np.ndarray,
    freq_num: np.ndarray,
    weight_den: np.ndarray,
    phase_real: np.ndarray,
    phase_imag: np.ndarray,
    sample_rate: int,
    frame_size: int,
    eps: float,
) -> IFEncodedSpectrum:
    """Convert scatter accumulators back into IFEncodedSpectrum fields."""
    num_bins = power_out.shape[0]
    magnitude = np.sqrt(np.maximum(power_out, 0.0)).astype(np.float32)

    bin_freq_hz = (
        np.arange(num_bins, dtype=np.float32) * float(sample_rate) / float(frame_size)
    )
    inst_freq_hz = bin_freq_hz.astype(np.float64)
    valid = weight_den > eps
    inst_freq_hz[valid] = freq_num[valid] / weight_den[valid]
    inst_freq_hz = inst_freq_hz.astype(np.float32)

    analysis_phase = np.zeros(num_bins, dtype=np.float32)
    phase_valid = (phase_real * phase_real + phase_imag * phase_imag) > eps
    analysis_phase[phase_valid] = np.angle(
        phase_real[phase_valid] + 1j * phase_imag[phase_valid]
    ).astype(np.float32)

    return IFEncodedSpectrum(
        magnitude=magnitude,
        inst_freq_hz=inst_freq_hz,
        analysis_phase=analysis_phase,
    )

def _parabolic_peak_bin(magnitude: np.ndarray, peak: int) -> float:
    """Small parabolic magnitude refinement around a local maximum."""
    mag = np.asarray(magnitude, dtype=np.float32)
    num_bins = mag.shape[0]
    if 1 <= peak < num_bins - 1:
        ym1 = float(mag[peak - 1])
        y0 = float(mag[peak])
        yp1 = float(mag[peak + 1])
        denom = ym1 - 2.0 * y0 + yp1
        if abs(denom) > 1e-20:
            delta = 0.5 * (ym1 - yp1) / denom
            delta = float(np.clip(delta, -0.5, 0.5))
            return float(peak) + delta
    return float(peak)

def _estimate_fractional_peak_bin(
    magnitude: np.ndarray,
    inst_freq_hz: np.ndarray,
    peak: int,
    sample_rate: int,
    frame_size: int,
    frame_index: int,
    max_if_offset_bins: float = 0.75,
) -> float:
    """Estimate source partial fractional-bin position with IF outlier rejection.

    From frame 1 onward the IF estimate is useful for steady off-bin partials,
    but on speech/noisy peaks it can become an outlier. If the IF-implied
    position is too far from the local magnitude peak, fall back to parabolic
    magnitude interpolation.
    """
    b_mag = _parabolic_peak_bin(magnitude, peak)
    if frame_index > 0 and max_if_offset_bins > 0.0:
        b_if = float(inst_freq_hz[peak]) * float(frame_size) / float(sample_rate)
        if abs(b_if - float(peak)) <= float(max_if_offset_bins):
            return b_if
    elif frame_index > 0 and max_if_offset_bins <= 0.0:
        return float(inst_freq_hz[peak]) * float(frame_size) / float(sample_rate)
    return b_mag

def _window_kernel_at_delta(window: np.ndarray, delta_bins: float) -> complex:
    """
    DFT response of the analysis window at a fractional bin offset.

    For a local cosine partial x[n] = A cos(2*pi*b*n/N + phi), the positive
    frequency contribution at analysis bin k is approximately:
        X[k] ~= (A/2) * exp(j*phi) * W(k-b)
    where W(delta) = sum_n w[n] exp(-j*2*pi*delta*n/N).
    """
    w = np.asarray(window, dtype=np.float64)
    n = np.arange(w.shape[0], dtype=np.float64)
    return complex(np.sum(w * np.exp(-1j * 2.0 * np.pi * float(delta_bins) * n / float(w.shape[0]))))

def _estimate_peak_cosine_amplitude_and_phase(
    encoded: IFEncodedSpectrum,
    peak: int,
    sample_rate: int,
    frame_size: int,
    analysis_window: np.ndarray,
    frame_index: int,
    safety: PeakKernelSafetyConfig | None = None,
    eps: float = 1e-12,
) -> tuple[float, float, float] | None:
    """Estimate a sinusoidal partial from one analysis peak.

    Returns None when the peak/kernel combination is not safe enough to render.
    This prevents IF outliers from turning small/noisy peaks into huge oscillators.
    """
    if safety is None:
        safety = PeakKernelSafetyConfig()

    mag = np.asarray(encoded.magnitude, dtype=np.float32)
    phase = np.asarray(encoded.analysis_phase, dtype=np.float32)
    inst_freq = np.asarray(encoded.inst_freq_hz, dtype=np.float32)

    b_src = _estimate_fractional_peak_bin(
        magnitude=mag,
        inst_freq_hz=inst_freq,
        peak=peak,
        sample_rate=sample_rate,
        frame_size=frame_size,
        frame_index=frame_index,
        max_if_offset_bins=float(safety.max_if_offset_bins),
    )
    delta = float(peak) - float(b_src)
    if safety.max_delta_bins > 0.0 and abs(delta) > float(safety.max_delta_bins):
        return None

    kernel = _window_kernel_at_delta(analysis_window, delta)
    kernel_abs = abs(kernel)
    window_sum = float(np.sum(np.asarray(analysis_window, dtype=np.float64)))
    min_kernel_abs = max(eps, float(safety.min_kernel_ratio) * window_sum)
    if kernel_abs < min_kernel_abs:
        return None

    kernel_phase = float(np.angle(kernel))
    amplitude = 2.0 * float(mag[peak]) / kernel_abs
    amplitude = max(0.0, amplitude)
    if safety.amplitude_cap > 0.0:
        amplitude = min(amplitude, float(safety.amplitude_cap))
    phase_start = float(phase[peak]) - kernel_phase
    return amplitude, phase_start, b_src

def _limit_frame_peak(frame: np.ndarray, max_abs: float = 0.98) -> np.ndarray:
    """Emergency frame limiter used only as a safety net against renderer bursts."""
    if max_abs <= 0.0:
        return frame
    peak = float(np.max(np.abs(frame)))
    if peak > max_abs:
        return frame * (max_abs / peak)
    return frame

def _frequency_distance_cents(f_a: float, f_b: float) -> float:
    """Absolute distance between two positive frequencies in cents."""
    if f_a <= 0.0 or f_b <= 0.0:
        return float("inf")
    return abs(1200.0 * np.log2(float(f_a) / float(f_b)))

def _signed_frequency_error_cents(f_a: float, f_b: float) -> float:
    """Signed cents distance from f_b to f_a."""
    if f_a <= 0.0 or f_b <= 0.0:
        return float("inf")
    return float(1200.0 * np.log2(float(f_a) / float(f_b)))

def _birth_gain(age: int, birth_fade_frames: int) -> float:
    """Linear birth fade. age=0 is the first rendered frame."""
    frames = max(1, int(birth_fade_frames))
    return float(min(1.0, (int(age) + 1) / float(frames)))

def _render_availability(
    candidate_amplitude: float,
    track_amplitude: float,
    render_weight: float,
    birth_gain: float,
) -> float:
    """Fraction of candidate source amplitude available from the renderer."""
    rendered_source_amplitude = (
        max(0.0, float(birth_gain))
        * max(0.0, float(track_amplitude))
        * max(0.0, float(render_weight))
    )
    return float(np.clip(
        rendered_source_amplitude / max(float(candidate_amplitude), 1e-20),
        0.0,
        1.0,
    ))

def _soft_threshold_weight(value: float, threshold: float, width: float) -> float:
    """Map value around a threshold into [0, 1] with a linear soft knee."""
    threshold = float(threshold)
    width = max(1e-12, float(width))
    low = threshold - width
    if value <= low:
        return 0.0
    if value >= threshold:
        return 1.0
    return float((float(value) - low) / width)

def _peak_contrast_weight(
    contrast_db: float,
    gate: PeakKernelHarmonicGateConfig,
    high_band: bool,
) -> float:
    """Map peak-to-local-floor contrast into a deterministic-harmonic weight."""
    low = float(gate.contrast_low_db)
    mid = max(low + 1e-6, float(gate.contrast_mid_db))
    high = max(mid + 1e-6, float(gate.contrast_high_db))
    c = float(contrast_db)

    if c <= low:
        weight = 0.0
    elif c < mid:
        weight = 0.5 * (c - low) / (mid - low)
    elif c < high:
        weight = 0.5 + 0.5 * (c - mid) / (high - mid)
    else:
        weight = 1.0

    if high_band:
        weight *= float(np.clip(gate.high_freq_contrast_scale, 0.0, 1.0))
    return float(np.clip(weight, 0.0, 1.0))

def _interp_scalar_at_bin(values: np.ndarray, position: float) -> float:
    """Linear interpolation at a scalar bin position with edge clamping."""
    v = np.asarray(values, dtype=np.float64)
    if v.size == 0:
        return 0.0
    pos = float(np.clip(float(position), 0.0, float(v.size - 1)))
    k0 = int(np.floor(pos))
    k1 = min(k0 + 1, v.size - 1)
    a = pos - float(k0)
    return float((1.0 - a) * v[k0] + a * v[k1])

def _estimate_log_spectral_envelope(
    magnitude: np.ndarray,
    frame_size: int,
    envelope: PeakKernelEnvelopeConfig,
    eps: float = 1e-12,
) -> np.ndarray:
    """Estimate log Env(f) with real-cepstrum low-quefrency liftering.

    The input is an rFFT magnitude spectrum. We mirror it to a full log-magnitude
    spectrum, compute the real cepstrum, keep only low-quefrency coefficients,
    and transform back. Harmonic ripple is pushed to higher quefrencies, while
    the broad vocal-tract/formant envelope remains in the retained coefficients.
    """
    mag = np.asarray(magnitude, dtype=np.float64)
    num_bins = mag.shape[0]
    if num_bins <= 0:
        return np.zeros(0, dtype=np.float32)

    frame_size = int(frame_size)
    if frame_size <= 0:
        raise ValueError("frame_size must be > 0")

    max_mag = float(np.max(mag))
    if max_mag <= eps:
        return np.full(num_bins, np.log(eps), dtype=np.float32)

    relative_floor = 10.0 ** (float(envelope.log_floor_db) / 20.0)
    floor = max(eps, max_mag * relative_floor)
    log_rfft = np.log(np.maximum(mag, floor))

    if frame_size % 2 == 0:
        # [0, ..., Nyquist, Nyquist-1, ..., 1]
        full_log = np.concatenate([log_rfft, log_rfft[-2:0:-1]])
    else:
        full_log = np.concatenate([log_rfft, log_rfft[-1:0:-1]])

    if full_log.shape[0] != frame_size:
        # Defensive fallback for unusual rFFT/frame-size combinations.
        x = np.linspace(0.0, 1.0, full_log.shape[0], endpoint=False)
        xi = np.linspace(0.0, 1.0, frame_size, endpoint=False)
        full_log = np.interp(xi, x, full_log)

    cep = np.fft.ifft(full_log).real
    lifter = max(1, min(int(envelope.cepstral_lifter), frame_size // 2 - 1))
    cep_lifted = np.zeros_like(cep)
    cep_lifted[0] = cep[0]
    cep_lifted[1 : lifter + 1] = cep[1 : lifter + 1]
    cep_lifted[-lifter:] = cep[-lifter:]

    log_env_full = np.fft.fft(cep_lifted).real
    return log_env_full[:num_bins].astype(np.float32, copy=False)

def _envelope_gain_from_log_env(
    log_env: np.ndarray | None,
    b_src: float,
    b_out: float,
    envelope: PeakKernelEnvelopeConfig,
) -> float:
    """Return clamp((Env(f_out) / Env(f_src)) ** alpha)."""
    if log_env is None or not bool(envelope.enabled):
        return 1.0
    log_src = _interp_scalar_at_bin(log_env, float(b_src))
    log_out = _interp_scalar_at_bin(log_env, float(b_out))
    log_gain = float(envelope.alpha) * (log_out - log_src)
    gain = float(np.exp(log_gain))
    gain = float(np.clip(gain, float(envelope.min_gain), float(envelope.max_gain)))
    return gain

def _confidence_weighted_envelope_gain(
    raw_gain: float,
    direct_evidence: float,
    evidence_floor: float,
) -> float:
    """Move an envelope remap toward unity when direct peak evidence is weak."""
    floor = float(np.clip(evidence_floor, 0.0, 1.0))
    confidence = floor + (1.0 - floor) * float(
        np.clip(direct_evidence, 0.0, 1.0)
    )
    return 1.0 + (float(raw_gain) - 1.0) * confidence

def _smoothstep01(x: np.ndarray) -> np.ndarray:
    """Cubic smoothstep on [0, 1], vectorized."""
    x = np.clip(np.asarray(x, dtype=np.float64), 0.0, 1.0)
    return x * x * (3.0 - 2.0 * x)

def _band_limited_residual_mix_curve(
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
) -> np.ndarray:
    """Build a smooth frequency-dependent residual mix curve for rFFT bins."""
    num_bins = int(frame_size) // 2 + 1
    freqs = np.arange(num_bins, dtype=np.float64) * float(sample_rate) / float(frame_size)

    low_edge = max(0.0, float(residual.low_edge_hz))
    mid_edge = max(low_edge + 1.0, float(residual.mid_edge_hz))
    high_edge = max(mid_edge + 1.0, float(residual.high_edge_hz))
    transition = max(1.0, float(residual.transition_hz))

    low_mix = max(0.0, float(residual.low_mix))
    mid_mix = max(0.0, float(residual.mid_mix))
    high_mix = max(0.0, float(residual.high_mix))
    air_mix = max(0.0, float(residual.air_mix))

    curve = np.full(num_bins, low_mix, dtype=np.float64)

    a = _smoothstep01((freqs - (low_edge - 0.5 * transition)) / transition)
    curve = (1.0 - a) * curve + a * mid_mix

    a = _smoothstep01((freqs - (mid_edge - 0.5 * transition)) / transition)
    curve = (1.0 - a) * curve + a * high_mix

    a = _smoothstep01((freqs - (high_edge - 0.5 * transition)) / transition)
    curve = (1.0 - a) * curve + a * air_mix

    return curve.astype(np.float32, copy=False)

def _smooth_frequency_bins(values: np.ndarray, radius_bins: int) -> np.ndarray:
    """Small edge-padded moving average for frequency-bin masks."""
    radius = max(0, int(radius_bins))
    v = np.asarray(values, dtype=np.float64)
    if radius <= 0 or v.size == 0:
        return v
    kernel = np.full(2 * radius + 1, 1.0 / float(2 * radius + 1), dtype=np.float64)
    padded = np.pad(v, (radius, radius), mode="edge")
    return np.convolve(padded, kernel, mode="valid")

def _harmonic_texture_band_curve(
    sample_rate: int,
    frame_size: int,
    texture: PeakKernelTextureConfig,
) -> np.ndarray:
    """Smooth source-frequency support for the passive texture partition."""
    num_bins = int(frame_size) // 2 + 1
    freqs = (
        np.arange(num_bins, dtype=np.float64)
        * float(sample_rate)
        / float(frame_size)
    )
    low_hz = max(0.0, float(texture.low_freq_hz))
    high_hz = max(low_hz + 1.0, float(texture.high_freq_hz))
    transition_hz = max(1.0, float(texture.transition_hz))
    rise = _smoothstep01(
        (freqs - (low_hz - 0.5 * transition_hz)) / transition_hz
    )
    fall = 1.0 - _smoothstep01(
        (freqs - (high_hz - 0.5 * transition_hz)) / transition_hz
    )
    return np.clip(rise * fall, 0.0, 1.0).astype(np.float64, copy=False)

def _partition_harmonic_texture_source(
    residual_spectrum: np.ndarray,
    candidates: list[PartialCandidate],
    sample_rate: int,
    frame_size: int,
    texture: PeakKernelTextureConfig,
) -> HarmonicTexturePartition:
    """Split source residual into track-owned ridge texture and its complement.

    Candidate ownership is only granted when a current observation is attached
    to an actually rendered harmonic track; identity-held missing tracks cannot
    capture nearby noise. ``texture.mix`` is a complementary source handoff,
    not an output gain: reducing it returns the same energy to the remaining
    residual.
    """
    residual = np.asarray(residual_spectrum, dtype=np.complex128)
    expected_bins = int(frame_size) // 2 + 1
    if residual.shape != (expected_bins,):
        raise ValueError(
            f"residual_spectrum must have shape {(expected_bins,)}, got {residual.shape}"
        )

    mask = np.zeros(expected_bins, dtype=np.float64)
    owner_track_id = np.full(expected_bins, -1, dtype=np.int64)
    owner_source_bin = np.full(expected_bins, np.nan, dtype=np.float64)
    owner_output_bin = np.full(expected_bins, np.nan, dtype=np.float64)
    if not bool(texture.enabled) or not candidates:
        return HarmonicTexturePartition(
            texture_spectrum=np.zeros_like(residual),
            remaining_spectrum=residual.copy(),
            mask=mask,
            owner_track_id=owner_track_id,
            owner_source_bin=owner_source_bin,
            owner_output_bin=owner_output_bin,
        )

    bins = np.arange(expected_bins, dtype=np.float64)
    band = _harmonic_texture_band_curve(
        sample_rate=sample_rate,
        frame_size=frame_size,
        texture=texture,
    )
    hz_per_bin = float(sample_rate) / float(frame_size)
    inner_radius = max(0.0, float(texture.inner_radius_bins))
    inner_transition = max(0.05, float(texture.inner_transition_bins))

    for cand in candidates:
        if (
            cand.track_id is None
            or cand.harmonic_index is None
            or cand.harmonic_index <= 0
            or cand.render_availability <= 0.0
        ):
            continue

        source_center = float(cand.b_src)
        output_center = float(cand.f_out_hz) / hz_per_bin
        if not np.isfinite(source_center) or not np.isfinite(output_center):
            continue

        f0_hz = float(cand.f_src_hz) / float(cand.harmonic_index)
        f0_bins = max(1e-6, f0_hz / hz_per_bin)
        desired_outer = float(np.clip(
            float(texture.outer_f0_fraction) * f0_bins,
            float(texture.outer_min_bins),
            float(texture.outer_max_bins),
        ))
        outer_radius = min(
            desired_outer,
            max(0.0, float(texture.outer_max_f0_fraction)) * f0_bins,
        )
        if outer_radius <= inner_radius + 0.10:
            continue

        distance = np.abs(bins - source_center)
        inner_gate = _smoothstep01(
            (distance - inner_radius) / inner_transition
        )
        outer_fade_start = max(
            inner_radius + 0.25,
            0.65 * outer_radius,
        )
        outer_fade_width = max(0.10, outer_radius - outer_fade_start)
        outer_gate = 1.0 - _smoothstep01(
            (distance - outer_fade_start) / outer_fade_width
        )
        annulus = np.clip(inner_gate * outer_gate, 0.0, 1.0)

        association = float(texture.mix) * float(np.clip(
            float(cand.harmonic_grid_score)
            * float(cand.render_availability),
            0.0,
            1.0,
        ))
        score = association * band * annulus
        replace = score > mask
        if not np.any(replace):
            continue
        mask[replace] = score[replace]
        owner_track_id[replace] = int(cand.track_id)
        owner_source_bin[replace] = source_center
        owner_output_bin[replace] = output_center

    texture_spectrum = mask * residual
    remaining_spectrum = residual - texture_spectrum
    return HarmonicTexturePartition(
        texture_spectrum=texture_spectrum.astype(np.complex128, copy=False),
        remaining_spectrum=remaining_spectrum.astype(np.complex128, copy=False),
        mask=mask,
        owner_track_id=owner_track_id,
        owner_source_bin=owner_source_bin,
        owner_output_bin=owner_output_bin,
    )

def _remap_harmonic_texture_if_spectrum(
    encoded: IFEncodedSpectrum,
    partition: HarmonicTexturePartition,
    sample_rate: int,
    frame_size: int,
    source_gain: np.ndarray | None = None,
    eps: float = 1e-12,
) -> IFEncodedSpectrum:
    """Translate track-owned ridge texture around each partial's output center.

    For source bin ``k`` owned by track ``m``:

        dst = owner_output_bin[m] + (k - owner_source_bin[m])
        f_out = owner_output_hz[m] + (f_if[k] - owner_source_hz[m])

    This preserves local linewidth in bin units and the source IF offset around
    the observed partial instead of proportionally stretching the ridge skirt.
    """
    magnitude = np.asarray(encoded.magnitude, dtype=np.float32)
    inst_freq_hz = np.asarray(encoded.inst_freq_hz, dtype=np.float32)
    analysis_phase = np.asarray(encoded.analysis_phase, dtype=np.float32)
    num_bins = int(frame_size) // 2 + 1
    expected_shape = (num_bins,)
    arrays = (
        magnitude,
        inst_freq_hz,
        analysis_phase,
        partition.mask,
        partition.owner_track_id,
        partition.owner_source_bin,
        partition.owner_output_bin,
    )
    if any(np.asarray(values).shape != expected_shape for values in arrays):
        raise ValueError("Texture remap inputs must match the frame rFFT shape.")

    if source_gain is None:
        gain = np.ones(num_bins, dtype=np.float64)
    else:
        gain = np.asarray(source_gain, dtype=np.float64)
        if gain.shape != expected_shape:
            raise ValueError("source_gain must match the frame rFFT shape.")

    power_out = np.zeros(num_bins, dtype=np.float64)
    freq_num = np.zeros(num_bins, dtype=np.float64)
    weight_den = np.zeros(num_bins, dtype=np.float64)
    phase_real = np.zeros(num_bins, dtype=np.float64)
    phase_imag = np.zeros(num_bins, dtype=np.float64)
    hz_per_bin = float(sample_rate) / float(frame_size)
    nyquist_hz = 0.5 * float(sample_rate)

    active_bins = np.flatnonzero(
        (np.asarray(partition.mask, dtype=np.float64) > eps)
        & (np.asarray(partition.owner_track_id, dtype=np.int64) >= 0)
    )
    for k_src in active_bins:
        source_center = float(partition.owner_source_bin[k_src])
        output_center = float(partition.owner_output_bin[k_src])
        if not np.isfinite(source_center) or not np.isfinite(output_center):
            continue

        dst = output_center + (float(k_src) - source_center)
        selected_magnitude = (
            float(magnitude[k_src])
            * float(partition.mask[k_src])
            * max(0.0, float(gain[k_src]))
        )
        power = selected_magnitude * selected_magnitude
        if power <= eps:
            continue

        source_center_hz = source_center * hz_per_bin
        output_center_hz = output_center * hz_per_bin
        shifted_freq = output_center_hz + (
            float(inst_freq_hz[k_src]) - source_center_hz
        )
        shifted_freq = float(np.clip(shifted_freq, 0.0, nyquist_hz))
        _scatter_contribution(
            dst=dst,
            power=power,
            shifted_freq=shifted_freq,
            phase=float(analysis_phase[k_src]),
            power_out=power_out,
            freq_num=freq_num,
            weight_den=weight_den,
            phase_real=phase_real,
            phase_imag=phase_imag,
            eps=eps,
        )

    return _finalize_scatter_accumulators(
        power_out=power_out,
        freq_num=freq_num,
        weight_den=weight_den,
        phase_real=phase_real,
        phase_imag=phase_imag,
        sample_rate=sample_rate,
        frame_size=frame_size,
        eps=eps,
    )

def _harmonic_mask_strength_curve(
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
) -> np.ndarray:
    """Frequency soft-start for harmonic residual masking."""
    num_bins = int(frame_size) // 2 + 1
    freqs = np.arange(num_bins, dtype=np.float64) * float(sample_rate) / float(frame_size)
    start_hz = max(0.0, float(residual.harmonic_mask_start_hz))
    transition_hz = max(1.0, float(residual.harmonic_mask_transition_hz))
    ramp = _smoothstep01((freqs - start_hz) / transition_hz)
    strength = float(np.clip(residual.harmonic_mask_strength, 0.0, 1.0))
    return (strength * ramp).astype(np.float64, copy=False)

def _harmonic_residual_mask_gain(
    input_spectrum: np.ndarray,
    harmonic_input_est: np.ndarray,
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
    eps: float = 1e-12,
) -> np.ndarray:
    """Build residual-bin attenuation from source-frequency harmonic estimate.

    The input spectrum is reused from the main analysis rFFT. Therefore enabling
    this mask adds one rFFT for harmonic_input_est, not another rFFT for x.
    """
    X = np.asarray(input_spectrum, dtype=np.complex128)
    H = rfft(np.asarray(harmonic_input_est, dtype=np.float64))
    num_bins = int(frame_size) // 2 + 1
    if X.shape[0] != num_bins:
        X = X[:num_bins]
    if H.shape[0] != num_bins:
        H = H[:num_bins]

    x_power = np.abs(X) ** 2.0
    h_power = np.abs(H) ** 2.0
    power_floor = max(float(eps), float(np.max(x_power)) * 1e-12)
    mask = h_power / (x_power + power_floor)
    mask = np.clip(mask, 0.0, float(np.clip(residual.harmonic_mask_max, 0.0, 1.0)))
    mask = _smooth_frequency_bins(mask, int(residual.harmonic_mask_smooth_bins))
    mask = np.clip(mask, 0.0, float(np.clip(residual.harmonic_mask_max, 0.0, 1.0)))

    strength = _harmonic_mask_strength_curve(sample_rate, frame_size, residual)
    base_gain = np.clip(1.0 - strength * mask, 0.0, 1.0)
    gamma = max(0.01, float(residual.harmonic_mask_gamma))
    if abs(gamma - 1.0) > 1e-12:
        base_gain = np.power(base_gain, gamma)
    floor = float(np.clip(residual.harmonic_mask_floor, 0.0, 1.0))
    return np.maximum(floor, base_gain).astype(np.float64, copy=False)

def _residual_weak_shift_mix_curve(
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
) -> np.ndarray:
    """Frequency-dependent replacement ratio for IF weak-shift.

    The default reaches ``weak_shift_mix`` above the transition band. Keeping
    the default mix at 1.0 means the high-band residual is replaced by the
    weak-shifted branch instead of being permanently paralleled with the
    unshifted branch, which reduces coherent cancellation / combing risk.
    """
    num_bins = int(frame_size) // 2 + 1
    freqs = np.arange(num_bins, dtype=np.float64) * float(sample_rate) / float(frame_size)
    start_hz = max(0.0, float(residual.weak_shift_start_hz))
    transition_hz = max(1.0, float(residual.weak_shift_transition_hz))
    mix = float(np.clip(residual.weak_shift_mix, 0.0, 1.0))
    return (mix * _smoothstep01((freqs - start_hz) / transition_hz)).astype(
        np.float64,
        copy=False,
    )

def _residual_core_fill_band_curve(
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
) -> np.ndarray:
    """Band selector for core-band de-pitched residual fill.

    The curve is a smooth band-pass over the voiced-texture region. It is used
    as a replacement/crossfade weight before the normal band-limited residual
    gain is applied, so the final level is still controlled by residual_mid_mix
    and residual_mix.
    """
    num_bins = int(frame_size) // 2 + 1
    freqs = np.arange(num_bins, dtype=np.float64) * float(sample_rate) / float(frame_size)
    low_hz = max(0.0, float(residual.core_fill_low_hz))
    high_hz = max(low_hz + 1.0, float(residual.core_fill_high_hz))
    transition_hz = max(1.0, float(residual.core_fill_transition_hz))

    rise = _smoothstep01((freqs - (low_hz - 0.5 * transition_hz)) / transition_hz)
    fall = 1.0 - _smoothstep01((freqs - (high_hz - 0.5 * transition_hz)) / transition_hz)
    mix = float(np.clip(residual.core_fill_mix, 0.0, 1.0))
    return (mix * np.clip(rise * fall, 0.0, 1.0)).astype(np.float64, copy=False)

def _residual_core_fill_hole_curve(
    shifted_core_spectrum: np.ndarray,
    harmonic_shifted_spectrum: np.ndarray | None,
    residual: PeakKernelResidualConfig,
    eps: float = 1e-20,
) -> np.ndarray:
    """Estimate where the harmonic branch leaves room for core residual fill.

    This is a conservative, local heuristic rather than a full target-envelope
    solver. The shifted residual candidate is favored only when it is stronger
    than the already-rendered harmonic branch by ``hole_margin_db``; the fade-in
    width is controlled by ``hole_range_db``. When hole-aware mode is disabled,
    the caller receives an all-pass weight.
    """
    S = np.asarray(shifted_core_spectrum, dtype=np.complex128)
    if (
        not bool(residual.core_fill_hole_aware)
        or harmonic_shifted_spectrum is None
        or S.size == 0
    ):
        return np.ones(S.shape[0], dtype=np.float64)

    H = np.asarray(harmonic_shifted_spectrum, dtype=np.complex128)
    if H.shape != S.shape:
        n = min(H.shape[0], S.shape[0])
        H2 = np.zeros_like(S, dtype=np.complex128)
        H2[:n] = H[:n]
        H = H2

    mag_s = np.abs(S)
    mag_h = np.abs(H)
    ref = max(float(np.max(mag_s)) if mag_s.size else 0.0, float(np.max(mag_h)) if mag_h.size else 0.0, eps)
    s_db = 20.0 * np.log10(np.maximum(mag_s, eps) / ref)
    h_db = 20.0 * np.log10(np.maximum(mag_h, eps) / ref)
    margin_db = max(0.0, float(residual.core_fill_hole_margin_db))
    range_db = max(1.0, float(residual.core_fill_hole_range_db))
    return _smoothstep01((s_db - h_db - margin_db) / range_db).astype(np.float64, copy=False)

def _residual_risky_band_curve(
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
) -> np.ndarray:
    """Soft band selector for high-risk residual de-pitch.

    This targets the perceptually risky air/presence band, typically 8kHz-12kHz,
    without pulling the very-high-frequency air band into a separate hybrid path.
    """
    num_bins = int(frame_size) // 2 + 1
    freqs = np.arange(num_bins, dtype=np.float64) * float(sample_rate) / float(frame_size)
    low_hz = max(0.0, float(residual.risky_band_low_hz))
    high_hz = max(low_hz + 1.0, float(residual.risky_band_high_hz))
    transition_hz = max(1.0, float(residual.risky_band_transition_hz))

    rise = _smoothstep01((freqs - (low_hz - 0.5 * transition_hz)) / transition_hz)
    fall = 1.0 - _smoothstep01((freqs - (high_hz - 0.5 * transition_hz)) / transition_hz)
    return np.clip(rise * fall, 0.0, 1.0).astype(np.float64, copy=False)

def _power_phase_spectral_crossfade(
    original_spectrum: np.ndarray,
    shifted_spectrum: np.ndarray,
    alpha: np.ndarray,
    eps: float = 1e-20,
) -> np.ndarray:
    """Crossfade two spectra without direct complex-vector cancellation.

    Directly evaluating ``(1-a)R + aR_shift`` can create deep notches when the
    two branches carry related energy but have different synthesis phases.
    Here the magnitude is interpolated in power and the phase follows the
    shortest angular path. Bins with combined magnitude at or below
    ``eps`` are set to zero.
    """
    R0 = np.asarray(original_spectrum, dtype=np.complex128)
    R1 = np.asarray(shifted_spectrum, dtype=np.complex128)
    a = np.clip(np.asarray(alpha, dtype=np.float64), 0.0, 1.0)
    if R0.shape != R1.shape or R0.shape != a.shape:
        raise ValueError("Spectral crossfade inputs must have the same shape.")

    mag0 = np.abs(R0)
    mag1 = np.abs(R1)
    mag = np.sqrt(np.maximum((1.0 - a) * mag0 * mag0 + a * mag1 * mag1, 0.0))

    phase0 = np.angle(R0)
    phase1 = np.angle(R1)
    delta = princarg(phase1 - phase0)
    phase = phase0 + a * delta

    out = mag * np.exp(1j * phase)
    silent = (mag0 + mag1) <= eps
    out[silent] = 0.0
    return out.astype(np.complex128, copy=False)

def _apply_residual_branch_processing(
    residual_frame: np.ndarray,
    input_spectrum: np.ndarray,
    harmonic_input_est: np.ndarray,
    sample_rate: int,
    frame_size: int,
    residual: PeakKernelResidualConfig,
    residual_mix: float,
    residual_spectrum_override: np.ndarray | None = None,
    skip_harmonic_mask: bool = False,
) -> np.ndarray:
    """Process the residual with optional harmonic masking.

    Fast paths are preserved:
    - scalar residual only: no extra FFT when no spectrum override is supplied.
    - band-limited residual only: one rFFT + one irFFT.
    - harmonic mask enabled: adds one rFFT for harmonic_input_est and O(N_bins)
      mask work, while reusing the already-computed input spectrum.
    - IF weak-shift can supply a precomputed residual spectrum so the
      static band/mask gains are applied after the weak spectral remap.
    """
    residual_frame = np.asarray(residual_frame, dtype=np.float64)
    global_mix = float(residual_mix)
    if global_mix == 0.0:
        return np.zeros_like(residual_frame, dtype=np.float64)

    use_band = bool(residual.band_limited)
    use_mask = bool(residual.harmonic_mask) and not bool(skip_harmonic_mask)
    if residual_spectrum_override is None and not use_band and not use_mask:
        return global_mix * residual_frame

    if residual_spectrum_override is None:
        R = rfft(residual_frame)
    else:
        R = np.asarray(residual_spectrum_override, dtype=np.complex128).copy()
        expected_bins = int(frame_size) // 2 + 1
        if R.shape != (expected_bins,):
            raise ValueError(
                f"residual_spectrum_override must have shape {(expected_bins,)}, got {R.shape}"
            )
    gain = np.ones(R.shape[0], dtype=np.float64)
    if use_mask:
        gain *= _harmonic_residual_mask_gain(
            input_spectrum=input_spectrum,
            harmonic_input_est=harmonic_input_est,
            sample_rate=sample_rate,
            frame_size=frame_size,
            residual=residual,
        )
    if use_band:
        gain *= _band_limited_residual_mix_curve(sample_rate, frame_size, residual).astype(np.float64)

    R *= global_mix * gain
    return irfft(R, n=int(frame_size)).astype(np.float64, copy=False)

def _candidate_prominence_db(
    magnitude: np.ndarray,
    peak: int,
    radius_bins: int,
    eps: float = 1e-12,
) -> float:
    """Peak prominence against local median in dB."""
    local_median = _local_median_excluding_center(magnitude, peak, radius_bins)
    peak_mag = float(np.asarray(magnitude, dtype=np.float32)[peak])
    if local_median <= eps:
        return 120.0 if peak_mag > eps else 0.0
    return float(20.0 * np.log10(max(peak_mag, eps) / max(local_median, eps)))

def _kernel_fit_score(
    spectrum: np.ndarray,
    peak: int,
    b_src: float,
    amplitude: float,
    phase_src_est: float,
    analysis_window: np.ndarray,
    radius_bins: int,
    eps: float = 1e-12,
) -> float:
    """How well the local complex spectrum matches a single windowed sinusoid.

    The model is:
        X[k] ~= A/2 * exp(j*phi) * W(k-b)

    A high score means the candidate is close to an isolated sinusoidal partial.
    A low score usually means a broad resonance/noise texture/mixed lobe.
    """
    radius = max(1, int(radius_bins))
    num_bins = int(spectrum.shape[0])
    left = max(1, int(peak) - radius)
    right = min(num_bins - 2, int(peak) + radius)
    if right < left:
        return 0.0

    bins = np.arange(left, right + 1, dtype=np.float64)
    observed = np.asarray(spectrum[left : right + 1], dtype=np.complex128)
    if observed.size == 0:
        return 0.0

    phase_factor = complex(np.exp(1j * float(phase_src_est)))
    predicted = np.empty_like(observed, dtype=np.complex128)
    for i, k in enumerate(bins):
        predicted[i] = 0.5 * float(amplitude) * phase_factor * _window_kernel_at_delta(
            analysis_window,
            float(k) - float(b_src),
        )

    obs_energy = float(np.vdot(observed, observed).real)
    pred_energy = float(np.vdot(predicted, predicted).real)
    if obs_energy <= eps or pred_energy <= eps:
        return 0.0

    corr = np.vdot(predicted, observed)
    score = (float(abs(corr)) ** 2.0) / (obs_energy * pred_energy + eps)
    return float(np.clip(score, 0.0, 1.0))

def _estimate_frame_f0_from_candidates(
    candidates: list[PartialCandidate],
    gate: PeakKernelHarmonicGateConfig,
) -> tuple[float | None, float]:
    """Estimate a simple frame-level F0 using a low/mid-frequency comb score.

    This returns a harmonic grid for the renderer. A grid that explains the
    peaks need not be the observed musical pitch (e.g. only even slots filled).
    """
    f0_min = max(20.0, float(gate.f0_min_hz))
    f0_max = max(f0_min + 1.0, float(gate.f0_max_hz))
    search_max = max(f0_max, float(gate.f0_search_max_freq_hz))

    support = [
        cand
        for cand in candidates
        if f0_min <= cand.f_src_hz <= search_max and cand.amplitude > 0.0
    ]
    if len(support) < 2:
        return None, 0.0

    freqs = np.asarray([c.f_src_hz for c in support], dtype=np.float64)
    weights = np.asarray([max(float(c.amplitude), 0.0) ** 2.0 for c in support], dtype=np.float64)
    total_weight = float(np.sum(weights))
    if total_weight <= 1e-20:
        return None, 0.0

    step_hz = 1.0
    f0_values = np.arange(f0_min, f0_max + 0.5 * step_hz, step_hz, dtype=np.float64)
    if f0_values.size == 0:
        return None, 0.0

    sigma_cents = max(10.0, float(gate.harmonic_tolerance_cents) * 0.6)
    best_f0 = None
    best_score = -1.0
    # A submultiple can explain the same peaks with larger harmonic indices.
    # Keep the higher grid unless the lower one explains more peak energy.
    score_margin = 0.005 * total_weight
    for f0 in reversed(f0_values):
        score = 0.0
        used_harmonics: set[int] = set()
        for f, w in zip(freqs, weights):
            h = int(round(float(f) / float(f0)))
            if h < 1:
                continue
            target = h * float(f0)
            err = abs(_signed_frequency_error_cents(float(f), target))
            if err > 2.5 * sigma_cents:
                continue
            # Penalize repeatedly explaining many local bumps as the same harmonic.
            harmonic_penalty = 0.70 if h in used_harmonics else 1.0
            used_harmonics.add(h)
            score += harmonic_penalty * float(w) * float(np.exp(-0.5 * (err / sigma_cents) ** 2.0))
        if score > best_score + score_margin:
            best_score = score
            best_f0 = float(f0)

    if best_f0 is None or best_score <= 0.0:
        return None, 0.0

    confidence = float(np.clip(best_score / (total_weight + 1e-20), 0.0, 1.0))
    return best_f0, confidence

def _score_f0_hypothesis(
    candidates: list[PartialCandidate],
    f0_hz: float,
    gate: PeakKernelHarmonicGateConfig,
) -> tuple[float, float]:
    """Return spectral grid coverage and odd/even slot balance for one F0."""
    search_max = max(float(gate.f0_max_hz), float(gate.f0_search_max_freq_hz))
    support = [
        cand
        for cand in candidates
        if f0_hz <= cand.f_src_hz <= search_max and cand.amplitude > 0.0
    ]
    if len(support) < 2:
        return 0.0, 0.0

    total_weight = sum(max(float(cand.amplitude), 0.0) ** 2.0 for cand in support)
    if total_weight <= 1e-20:
        return 0.0, 0.0

    sigma_cents = max(10.0, float(gate.harmonic_tolerance_cents) * 0.6)
    explained = 0.0
    slot_weights: dict[int, float] = {}
    for cand in support:
        harmonic_index = max(1, int(round(float(cand.f_src_hz) / float(f0_hz))))
        target_hz = float(harmonic_index) * float(f0_hz)
        error_cents = abs(_signed_frequency_error_cents(cand.f_src_hz, target_hz))
        if error_cents > 2.5 * sigma_cents:
            continue
        weight = max(float(cand.amplitude), 0.0) ** 2.0
        evidence = weight * float(np.exp(-0.5 * (error_cents / sigma_cents) ** 2.0))
        explained += evidence
        slot_weights[harmonic_index] = max(slot_weights.get(harmonic_index, 0.0), evidence)

    grid_coverage = float(np.clip(explained / (total_weight + 1e-20), 0.0, 1.0))
    odd_weight = sum(weight for h, weight in slot_weights.items() if h % 2 == 1)
    even_weight = sum(weight for h, weight in slot_weights.items() if h % 2 == 0)
    parity_total = odd_weight + even_weight
    parity_balance = (
        2.0 * min(odd_weight, even_weight) / parity_total
        if parity_total > 1e-20
        else 0.0
    )
    return grid_coverage, float(np.clip(parity_balance, 0.0, 1.0))

def _octave_aware_f0_hypotheses(
    raw_f0_hz: float | None,
    gate: PeakKernelHarmonicGateConfig,
) -> list[float]:
    """Return unique F0/2, F0, and 2F0 hypotheses inside the search range."""
    if raw_f0_hz is None or raw_f0_hz <= 0.0:
        return []
    low_hz = float(gate.f0_min_hz)
    high_hz = float(gate.f0_max_hz)
    hypotheses: list[float] = []
    for factor in (0.5, 1.0, 2.0):
        value = float(raw_f0_hz) * factor
        if value < low_hz or value > high_hz:
            continue
        if all(abs(value - existing) > 0.5 for existing in hypotheses):
            hypotheses.append(value)
    return hypotheses

def _f0_hypothesis_track_support(
    f0_hz: float,
    candidates: list[PartialCandidate],
    tracks: list[PartialTrack] | None,
    gate: PeakKernelHarmonicGateConfig,
) -> float:
    """Measure how well one F0 predicts current observations for existing h tracks."""
    if not tracks or not candidates:
        return 0.0

    search_max = max(float(gate.f0_search_max_freq_hz), float(gate.harmonic_gate_start_freq_hz))
    scores: list[float] = []
    weights: list[float] = []
    for track in tracks:
        if track.harmonic_index is None:
            continue
        target_hz = float(track.harmonic_index) * float(f0_hz)
        if target_hz <= 0.0 or target_hz > search_max:
            continue
        best_distance = min(
            (
                _frequency_distance_cents(cand.f_src_hz, target_hz)
                for cand in candidates
                if cand.f_src_hz > 0.0
            ),
            default=float("inf"),
        )
        if best_distance > 240.0:
            continue
        age_weight = float(np.clip((float(track.age) + 1.0) / 6.0, 0.25, 1.0))
        scores.append(float(np.exp(-0.5 * (best_distance / 80.0) ** 2.0)))
        weights.append(age_weight)
    if not weights:
        return 0.0
    return float(np.average(np.asarray(scores), weights=np.asarray(weights)))

def _select_octave_aware_f0(
    raw_f0_hz: float | None,
    raw_confidence: float,
    candidates: list[PartialCandidate],
    tracks: list[PartialTrack] | None,
    previous_f0_hz: float | None,
    gate: PeakKernelHarmonicGateConfig,
) -> tuple[float | None, float]:
    """Choose one octave hypothesis from spectral, track, and continuity evidence."""
    hypotheses = _octave_aware_f0_hypotheses(raw_f0_hz, gate)
    if not hypotheses:
        return raw_f0_hz, raw_confidence

    parity_weight = float(np.clip(gate.octave_hypothesis_parity_weight, 0.0, 1.0))
    track_weight = float(np.clip(gate.octave_hypothesis_track_weight, 0.0, 1.0))
    continuity_weight = float(
        np.clip(gate.octave_hypothesis_continuity_weight, 0.0, 1.0)
    )
    best: tuple[float, float, float] | None = None
    for hypothesis in hypotheses:
        grid_coverage, parity_balance = _score_f0_hypothesis(
            candidates,
            hypothesis,
            gate,
        )
        track_support = _f0_hypothesis_track_support(
            hypothesis,
            candidates,
            tracks,
            gate,
        )
        continuity = 0.0
        if previous_f0_hz is not None and previous_f0_hz > 0.0:
            distance = _frequency_distance_cents(hypothesis, previous_f0_hz)
            continuity = float(np.exp(-0.5 * (distance / 160.0) ** 2.0))
        raw_preference = (
            0.02
            if raw_f0_hz is not None
            and _frequency_distance_cents(hypothesis, raw_f0_hz) < 25.0
            else 0.0
        )
        score = (
            grid_coverage
            + parity_weight * parity_balance
            + track_weight * track_support
            + continuity_weight * continuity
            + raw_preference
        )
        ranked = (score, hypothesis, grid_coverage)
        if best is None or ranked > best:
            best = ranked

    assert best is not None
    selected_confidence = float(
        np.clip(max(float(raw_confidence), float(best[2])), 0.0, 1.0)
    )
    return float(best[1]), selected_confidence

def _detect_harmonic_transition(
    current_f0_hz: float | None,
    previous_f0_hz: float | None,
    candidates: list[PartialCandidate],
    tracks: list[PartialTrack] | None,
    gate: PeakKernelHarmonicGateConfig,
) -> HarmonicTransition:
    """Detect coherent note motion from several same-order partial observations."""
    if (
        current_f0_hz is None
        or previous_f0_hz is None
        or current_f0_hz <= 0.0
        or previous_f0_hz <= 0.0
        or not tracks
        or not candidates
    ):
        return HarmonicTransition()

    f0_shift_cents = _signed_frequency_error_cents(current_f0_hz, previous_f0_hz)
    if (
        abs(f0_shift_cents) < float(gate.transition_min_cents)
        or abs(f0_shift_cents) >= 1000.0
    ):
        return HarmonicTransition()

    movements: list[float] = []
    used_candidates: set[int] = set()
    for track in sorted(tracks, key=lambda item: item.age, reverse=True):
        if (
            track.harmonic_index is None
            or track.age < int(gate.transition_min_track_age)
        ):
            continue
        target_hz = float(track.harmonic_index) * float(current_f0_hz)
        possible: list[tuple[float, int, PartialCandidate]] = []
        for index, cand in enumerate(candidates):
            if index in used_candidates or cand.f_src_hz <= 0.0:
                continue
            candidate_index = max(1, int(round(cand.f_src_hz / float(current_f0_hz))))
            if candidate_index != track.harmonic_index:
                continue
            distance = _frequency_distance_cents(cand.f_src_hz, target_hz)
            possible.append((distance, index, cand))
        if not possible:
            continue
        distance, index, cand = min(possible, key=lambda item: item[0])
        if distance > float(gate.transition_f0_agreement_cents):
            continue
        used_candidates.add(index)
        movements.append(_signed_frequency_error_cents(cand.f_src_hz, track.f_src_hz))

    min_tracks = max(2, int(gate.transition_min_tracks))
    if len(movements) < min_tracks:
        return HarmonicTransition()

    movement_array = np.asarray(movements, dtype=np.float64)
    median_shift = float(np.median(movement_array))
    dispersion = float(np.median(np.abs(movement_array - median_shift)))
    agreement = abs(median_shift - f0_shift_cents)
    active = (
        abs(median_shift) >= float(gate.transition_min_cents)
        and dispersion <= float(gate.transition_max_mad_cents)
        and agreement <= float(gate.transition_f0_agreement_cents)
    )
    if not active:
        return HarmonicTransition(
            shift_cents=median_shift,
            dispersion_cents=dispersion,
            support_count=len(movements),
        )
    return HarmonicTransition(
        active=True,
        frequency_ratio=cents_to_ratio(median_shift),
        shift_cents=median_shift,
        dispersion_cents=dispersion,
        support_count=len(movements),
    )

def _candidate_track_support(
    f_src_hz: float,
    harmonic_index: int | None,
    tracks: list[PartialTrack] | None,
    f0_hz: float | None,
    track_match_cents: float,
    track_frequency_ratio: float = 1.0,
) -> float:
    """Return soft continuation support from an existing compatible track."""
    if harmonic_index is None or not tracks:
        return 0.0

    sigma_cents = max(10.0, 0.5 * float(track_match_cents))
    best = 0.0
    for track in tracks:
        if track.harmonic_index is not None and track.harmonic_index != harmonic_index:
            if f0_hz is None or abs(float(track.f_src_hz) - float(f_src_hz)) > 0.20 * float(f0_hz):
                continue
        predicted_frequency = float(track.f_src_hz) * max(
            1e-12,
            float(track_frequency_ratio),
        )
        distance = _frequency_distance_cents(float(f_src_hz), predicted_frequency)
        if distance > float(track_match_cents):
            continue
        age_support = float(np.clip((float(track.age) + 1.0) / 3.0, 0.35, 1.0))
        miss_support = float(0.5 ** max(0, int(track.miss_count)))
        score = (
            age_support
            * miss_support
            * float(np.exp(-0.5 * (distance / sigma_cents) ** 2.0))
        )
        best = max(best, score)
    return float(np.clip(best, 0.0, 1.0))

def _peak_kernel_render_limit_hz(
    f_src_hz: float,
    harmonic_index: int | None,
    safety: PeakKernelSafetyConfig,
    gate: PeakKernelHarmonicGateConfig,
) -> float:
    """Return the output-frequency limit for one candidate or track."""
    limit_hz = float(safety.max_render_freq_hz)
    if (
        limit_hz > 0.0
        and bool(gate.guided_proposal)
        and harmonic_index is not None
        and f_src_hz >= float(gate.guided_proposal_low_hz)
        and f_src_hz <= float(gate.guided_proposal_high_hz)
    ):
        limit_hz = max(limit_hz, float(gate.guided_proposal_high_hz))
    return limit_hz

def _update_guided_f0_stability(
    f0_hz: float | None,
    f0_confidence: float,
    previous_f0_hz: float | None,
    previous_stable_frames: int,
    gate: PeakKernelHarmonicGateConfig,
    transition_active: bool = False,
) -> tuple[float | None, int, bool, bool]:
    """Debounce F0 and briefly hold a previously stable harmonic identity.

    The fourth return value says whether the current observation is reliable
    enough to create new guided tracks. During a hold, the old F0 may only help
    existing tracks continue.
    """
    min_stable = max(1, int(gate.guided_f0_min_stable_frames))
    max_credit = min_stable + max(0, int(gate.guided_f0_hold_frames))
    previous_frames = max(0, int(previous_stable_frames))
    current_valid = (
        f0_hz is not None
        and f0_confidence >= float(gate.guided_min_f0_confidence)
    )

    if current_valid and bool(transition_active):
        return float(f0_hz), min_stable, True, True

    if current_valid:
        assert f0_hz is not None
        if previous_f0_hz is not None and previous_f0_hz > 0.0:
            distance_cents = _frequency_distance_cents(float(f0_hz), float(previous_f0_hz))
            if distance_cents <= float(gate.guided_f0_stability_cents):
                stable_frames = min(max_credit, max(1, previous_frames) + 1)
                ready = stable_frames >= min_stable
                return float(f0_hz), stable_frames, ready, ready

            if previous_frames > min_stable:
                held_frames = previous_frames - 1
                return float(previous_f0_hz), held_frames, True, False

        return float(f0_hz), 1, min_stable <= 1, min_stable <= 1

    if (
        previous_f0_hz is not None
        and previous_f0_hz > 0.0
        and previous_frames > min_stable
    ):
        held_frames = previous_frames - 1
        return float(previous_f0_hz), held_frames, True, False

    return None, 0, False, False

def _find_f0_guided_peak_proposals(
    magnitude: np.ndarray,
    sample_rate: int,
    frame_size: int,
    f0_hz: float | None,
    f0_confidence: float,
    gate: PeakKernelHarmonicGateConfig,
    tracks: list[PartialTrack] | None,
    track_match_cents: float,
    track_frequency_ratio: float = 1.0,
    max_source_freq_hz: float | None = None,
) -> np.ndarray:
    """Find weak real peaks near reliable harmonic-grid locations.

    The grid only narrows the search. Returned bins are observed local maxima;
    their final partial frequencies are still estimated from magnitude/IF data.
    """
    if (
        not bool(gate.enabled)
        or not bool(gate.guided_proposal)
        or f0_hz is None
        or f0_confidence < float(gate.guided_min_f0_confidence)
    ):
        return np.array([], dtype=np.int32)

    mag = np.asarray(magnitude, dtype=np.float32)
    num_bins = int(mag.shape[0])
    if num_bins < 3:
        return np.array([], dtype=np.int32)

    bin_hz = float(sample_rate) / float(frame_size)
    nyquist = 0.5 * float(sample_rate)
    low_hz = max(float(gate.guided_proposal_low_hz), float(f0_hz))
    high_hz = min(float(gate.guided_proposal_high_hz), nyquist - bin_hz)
    if max_source_freq_hz is not None and max_source_freq_hz > 0.0:
        high_hz = min(high_hz, float(max_source_freq_hz))
    if high_hz <= low_hz:
        return np.array([], dtype=np.int32)

    h_min = max(1, int(np.ceil(low_hz / float(f0_hz))))
    h_max = int(np.floor(high_hz / float(f0_hz)))
    search_fraction = float(np.clip(gate.guided_search_fraction_f0, 0.05, 0.49))
    min_prominence = float(gate.guided_min_prominence_db)
    proposals: set[int] = set()

    for harmonic_index in range(h_min, h_max + 1):
        target_hz = float(harmonic_index) * float(f0_hz)
        tolerance_cents = max(
            1.0,
            float(
                gate.high_harmonic_tolerance_cents
                if target_hz >= float(gate.harmonic_gate_start_freq_hz)
                else gate.harmonic_tolerance_cents
            ),
        )
        cents_radius_hz = target_hz * (2.0 ** (tolerance_cents / 1200.0) - 1.0)
        radius_hz = max(bin_hz, min(search_fraction * float(f0_hz), cents_radius_hz))
        center_bin = target_hz / bin_hz
        radius_bins = max(1, int(np.ceil(radius_hz / bin_hz)))
        left = max(1, int(np.floor(center_bin)) - radius_bins)
        right = min(num_bins - 2, int(np.ceil(center_bin)) + radius_bins)
        if right < left:
            continue

        best: tuple[float, float, int] | None = None
        for peak in range(left, right + 1):
            if not _is_local_maximum(mag, peak):
                continue
            f_peak = float(peak) * bin_hz
            err_cents = abs(_signed_frequency_error_cents(f_peak, target_hz))
            grid_score = float(np.exp(-0.5 * (err_cents / tolerance_cents) ** 2.0))
            prominence_db = _candidate_prominence_db(
                mag,
                peak,
                radius_bins=max(1, int(gate.kernel_fit_radius_bins)),
            )
            track_support = _candidate_track_support(
                f_src_hz=f_peak,
                harmonic_index=harmonic_index,
                tracks=tracks,
                f0_hz=f0_hz,
                track_match_cents=track_match_cents,
                track_frequency_ratio=track_frequency_ratio,
            )
            if (
                prominence_db
                < float(gate.guided_min_continuation_prominence_db)
            ):
                continue
            if prominence_db < min_prominence and track_support < 0.25:
                continue

            spectral_evidence = float(np.clip(prominence_db / 20.0, 0.0, 1.0))
            track_prior = (
                float(gate.guided_track_prior_weight)
                * track_support
                * spectral_evidence
            )
            score = (
                grid_score * (0.75 + 0.25 * spectral_evidence)
                + track_prior
            )
            ranked = (score, float(mag[peak]), int(peak))
            if best is None or ranked > best:
                best = ranked

        if best is not None:
            proposals.add(int(best[2]))

    if not proposals:
        return np.array([], dtype=np.int32)
    return np.asarray(sorted(proposals), dtype=np.int32)

def _apply_harmonic_gate_to_candidates(
    candidates: list[PartialCandidate],
    gate: PeakKernelHarmonicGateConfig,
    f0_hint: tuple[float | None, float] | None = None,
    baseline_f0_hint: tuple[float | None, float] | None = None,
    tracks: list[PartialTrack] | None = None,
    track_match_cents: float = 80.0,
    track_frequency_ratio: float = 1.0,
    enable_guided_evidence: bool | None = None,
    guided_continuation_only: bool = False,
) -> tuple[list[PartialCandidate], float | None, float]:
    """Weight candidates for tracking, rendering and source subtraction.

    ``structure_weight`` determines which candidates can start or update a
    track. Multiplying it by ``contrast_gain`` gives ``render_weight``, also
    stored as ``harmonic_weight``.

    ``subtract_weight`` equals ``structure_weight`` so attenuating a low-contrast
    partial during rendering does not leave more of it in the unshifted residual.
    """
    if not candidates:
        return [], None, 0.0
    if not bool(gate.enabled):
        for cand in candidates:
            cand.harmonic_error_cents = 0.0
            cand.harmonic_grid_score = 1.0
            cand.harmonic_index = None
            cand.family_support = 1.0
            cand.track_support = 1.0
            cand.structure_weight = 1.0
            cand.contrast_weight = 1.0
            cand.contrast_gain = 1.0
            cand.render_weight = 1.0
            cand.subtract_weight = 1.0
            cand.harmonic_weight = 1.0
            cand.confidence = 1.0
        return candidates, None, 1.0

    if f0_hint is None:
        f0_hz, f0_confidence = _estimate_frame_f0_from_candidates(candidates, gate)
    else:
        f0_hz, f0_confidence = f0_hint
    if baseline_f0_hint is None:
        baseline_f0_hz, baseline_f0_confidence = f0_hz, f0_confidence
    else:
        baseline_f0_hz, baseline_f0_confidence = baseline_f0_hint
    use_guided_evidence = bool(gate.guided_proposal) and (
        True if enable_guided_evidence is None else bool(enable_guided_evidence)
    )

    fit_scores: dict[int, float] = {}
    for cand in candidates:
        high_band = cand.f_src_hz >= float(gate.harmonic_gate_start_freq_hz)
        in_guided_range = (
            cand.f_src_hz >= float(gate.guided_proposal_low_hz)
            and cand.f_src_hz <= float(gate.guided_proposal_high_hz)
        )
        candidate_f0_hz, candidate_f0_confidence = (
            (f0_hz, f0_confidence)
            if use_guided_evidence and in_guided_range
            else (baseline_f0_hz, baseline_f0_confidence)
        )
        if (
            bool(guided_continuation_only)
            and use_guided_evidence
            and in_guided_range
            and candidate_f0_hz is not None
        ):
            continuation_index = max(
                1,
                int(round(cand.f_src_hz / float(candidate_f0_hz))),
            )
            continuation_support = _candidate_track_support(
                f_src_hz=cand.f_src_hz,
                harmonic_index=continuation_index,
                tracks=tracks,
                f0_hz=candidate_f0_hz,
                track_match_cents=track_match_cents,
                track_frequency_ratio=track_frequency_ratio,
            )
            if continuation_support < 0.25:
                candidate_f0_hz = baseline_f0_hz
                candidate_f0_confidence = baseline_f0_confidence
        tolerance = float(gate.high_harmonic_tolerance_cents if high_band else gate.harmonic_tolerance_cents)
        min_fit = float(gate.high_min_kernel_fit if high_band else gate.min_kernel_fit)

        if candidate_f0_hz is not None and candidate_f0_confidence > 0.05:
            harmonic_index = max(1, int(round(cand.f_src_hz / candidate_f0_hz)))
            target = harmonic_index * candidate_f0_hz
            err_cents = _signed_frequency_error_cents(cand.f_src_hz, target)
            abs_err = abs(err_cents)
            if abs_err > 2.0 * tolerance:
                grid_score = 0.0
            else:
                grid_score = float(np.exp(-0.5 * (abs_err / max(1e-6, tolerance)) ** 2.0))
            grid_score *= float(np.clip(candidate_f0_confidence * 1.5, 0.0, 1.0))
        else:
            harmonic_index = None
            err_cents = float("inf")
            # No reliable frame-F0: low/mid can still pass by kernel fit; high-band
            # cannot create tracks with the default create_min=0.45, but can still
            # participate weakly in source subtraction if its kernel fit is strong.
            grid_score = 0.35 if high_band else 1.0

        fit_width = 0.20 if high_band else 0.25
        fit_score = _soft_threshold_weight(cand.kernel_fit_score, min_fit, fit_width)
        fit_scores[id(cand)] = fit_score
        cand.harmonic_error_cents = float(err_cents)
        cand.harmonic_grid_score = float(grid_score)
        cand.harmonic_index = harmonic_index if use_guided_evidence else None
        cand.family_support = 0.0
        cand.track_support = (
            _candidate_track_support(
                f_src_hz=cand.f_src_hz,
                harmonic_index=harmonic_index,
                tracks=tracks,
                f0_hz=candidate_f0_hz,
                track_match_cents=track_match_cents,
                track_frequency_ratio=track_frequency_ratio,
            )
            if use_guided_evidence
            else 0.0
        )

    candidates_by_harmonic: dict[int, list[PartialCandidate]] = {}
    if use_guided_evidence:
        for cand in candidates:
            if cand.harmonic_index is not None:
                candidates_by_harmonic.setdefault(cand.harmonic_index, []).append(cand)

    neighbor_weights = ((-2, 0.15), (-1, 0.35), (1, 0.35), (2, 0.15))
    for cand in candidates:
        if cand.harmonic_index is None:
            continue
        if bool(guided_continuation_only) and cand.track_support < 0.25:
            continue
        family_support = 0.0
        for offset, weight in neighbor_weights:
            neighbors = candidates_by_harmonic.get(cand.harmonic_index + offset, ())
            if not neighbors:
                continue
            neighbor_evidence = max(
                float(neighbor.harmonic_grid_score)
                * float(neighbor.kernel_fit_score)
                for neighbor in neighbors
            )
            family_support += float(weight) * neighbor_evidence
        cand.family_support = float(np.clip(family_support, 0.0, 1.0))

    out: list[PartialCandidate] = []
    for cand in candidates:
        high_band = cand.f_src_hz >= float(gate.harmonic_gate_start_freq_hz)
        guided_band = (
            use_guided_evidence
            and cand.f_src_hz >= float(gate.guided_proposal_low_hz)
            and cand.f_src_hz <= float(gate.guided_proposal_high_hz)
        )
        fit_score = fit_scores[id(cand)]
        base_contrast_weight = _peak_contrast_weight(cand.prominence_db, gate, high_band=False)
        if high_band:
            scaled_contrast = base_contrast_weight * float(np.clip(gate.high_freq_contrast_scale, 0.0, 1.0))
            contrast_floor = float(np.clip(gate.high_contrast_floor, 0.0, 1.0))
            base_contrast_gain = contrast_floor + (1.0 - contrast_floor) * float(
                np.clip(scaled_contrast, 0.0, 1.0)
            )
            structure_weight = float(cand.harmonic_grid_score) * fit_score
            contrast_gain = base_contrast_gain
            structure_min = float(gate.high_min_structure_weight)
        else:
            # Low and mid bands have separate floors for structure and contrast.
            structure_weight = max(0.35, float(cand.harmonic_grid_score)) * max(0.50, fit_score)
            contrast_floor = float(np.clip(gate.low_mid_contrast_floor, 0.0, 1.0))
            contrast_gain = max(contrast_floor, base_contrast_weight)
            structure_min = float(gate.min_structure_weight)

        if guided_band:
            current_evidence = 1.0 - (
                (1.0 - fit_score)
                * (1.0 - float(cand.family_support))
            )
            upper_start_hz = float(gate.guided_upper_prior_start_hz)
            upper_end_hz = max(
                upper_start_hz + 1.0,
                float(gate.guided_upper_prior_end_hz),
            )
            upper_amount = float(np.clip(
                (float(cand.f_src_hz) - upper_start_hz)
                / (upper_end_hz - upper_start_hz),
                0.0,
                1.0,
            ))
            upper_scale = 1.0 - upper_amount * (
                1.0 - float(np.clip(gate.guided_upper_prior_scale, 0.0, 1.0))
            )
            track_prior = (
                float(gate.guided_track_prior_weight)
                * upper_scale
                * float(cand.track_support)
            )
            evidence_union = current_evidence + (
                1.0 - current_evidence
            ) * track_prior
            guided_structure = float(cand.harmonic_grid_score) * evidence_union
            structure_weight = (
                guided_structure
                if high_band
                else max(float(structure_weight), guided_structure)
            )
            harmonic_support = float(cand.harmonic_grid_score) * max(
                float(current_evidence),
                float(cand.family_support),
                track_prior,
            )
            upper_render_scale = 1.0 - upper_amount * (
                1.0
                - float(np.clip(
                    gate.guided_upper_render_support_scale,
                    0.0,
                    1.0,
                ))
            )
            harmonic_support *= upper_render_scale
            contrast_gain = 1.0 - (1.0 - float(contrast_gain)) * (1.0 - harmonic_support)

        structure_weight = float(np.clip(structure_weight, 0.0, 1.0))
        contrast_weight = float(np.clip(base_contrast_weight, 0.0, 1.0))
        contrast_gain = float(np.clip(contrast_gain, 0.0, 1.0))
        render_weight = float(np.clip(structure_weight * contrast_gain, 0.0, 1.0))
        subtract_weight = structure_weight

        cand.structure_weight = structure_weight
        cand.contrast_weight = contrast_weight
        cand.contrast_gain = contrast_gain
        cand.render_weight = render_weight
        cand.subtract_weight = subtract_weight
        cand.harmonic_weight = render_weight
        cand.confidence = structure_weight

        if structure_weight >= structure_min:
            out.append(cand)

    out.sort(key=lambda c: c.f_src_hz)
    return out, f0_hz, f0_confidence

def _parameterize_peak_kernel_candidates(
    encoded: IFEncodedSpectrum,
    spectrum: np.ndarray,
    peaks: np.ndarray,
    sample_rate: int,
    frame_size: int,
    analysis_window: np.ndarray,
    frame_index: int,
    pitch_ratio: float,
    safety: PeakKernelSafetyConfig,
    harmonic_gate: PeakKernelHarmonicGateConfig,
    guided_peaks: set[int] | None = None,
) -> list[PartialCandidate]:
    """Convert observed spectral peaks into frame-local partial observations."""
    candidates: list[PartialCandidate] = []
    guided = guided_peaks or set()
    nyquist = 0.5 * float(sample_rate)
    mag = np.asarray(encoded.magnitude, dtype=np.float32)
    for peak in peaks:
        p = int(peak)
        if p <= 0 or p >= encoded.magnitude.shape[0] - 1:
            continue

        estimate = _estimate_peak_cosine_amplitude_and_phase(
            encoded=encoded,
            peak=p,
            sample_rate=sample_rate,
            frame_size=frame_size,
            analysis_window=analysis_window,
            frame_index=frame_index,
            safety=safety,
        )
        if estimate is None:
            continue

        amplitude, phase_est, b_src = estimate
        f_src = float(b_src) * float(sample_rate) / float(frame_size)
        if not (0.0 < f_src < nyquist):
            continue

        f_out = f_src * float(pitch_ratio)
        omega_src = 2.0 * np.pi * f_src / float(sample_rate)
        omega_out = 2.0 * np.pi * f_out / float(sample_rate)
        prominence_db = _candidate_prominence_db(
            mag,
            p,
            radius_bins=int(safety.local_prominence_radius_bins),
        )
        kernel_fit = _kernel_fit_score(
            spectrum=spectrum,
            peak=p,
            b_src=float(b_src),
            amplitude=float(amplitude),
            phase_src_est=float(phase_est),
            analysis_window=analysis_window,
            radius_bins=int(harmonic_gate.kernel_fit_radius_bins),
        )

        candidates.append(
            PartialCandidate(
                peak_bin=p,
                b_src=float(b_src),
                f_src_hz=float(f_src),
                f_out_hz=float(f_out),
                omega_src=float(omega_src),
                omega_out=float(omega_out),
                amplitude=float(amplitude),
                phase_src_est=float(phase_est),
                confidence=1.0,
                prominence_db=float(prominence_db),
                kernel_fit_score=float(kernel_fit),
                harmonic_error_cents=0.0,
                harmonic_grid_score=1.0,
                harmonic_index=None,
                proposal_kind="f0_guided" if p in guided else "strict",
                family_support=0.0,
                track_support=0.0,
                structure_weight=1.0,
                contrast_weight=1.0,
                contrast_gain=1.0,
                render_weight=1.0,
                subtract_weight=1.0,
                harmonic_weight=1.0,
                envelope_gain=1.0,
                render_availability=0.0,
                track_id=None,
            )
        )
    candidates.sort(key=lambda c: c.f_src_hz)
    return candidates

def _recover_low_f0_peaks(
    strict_candidates: list[PartialCandidate], occupied_bins: set[int],
    f0_hz: float, confidence: float, encoded: IFEncodedSpectrum, spectrum: np.ndarray,
    sample_rate: int, frame_size: int, analysis_window: np.ndarray, frame_index: int,
    pitch_ratio: float, safety: PeakKernelSafetyConfig, gate: PeakKernelHarmonicGateConfig,
) -> list[PartialCandidate]:
    bin_hz = sample_rate / frame_size
    spacing = f0_hz / bin_hz
    if not 3 <= spacing <= 4.5 or confidence < 0.8:
        return []
    # Require direct observations of both anchors before looking for weak orders.
    for order in (1, 2):
        if not any(_frequency_distance_cents(c.f_src_hz, order * f0_hz) <= 30
                   for c in strict_candidates):
            return []
    lower = 3 * f0_hz
    upper = min(1500.0, gate.guided_proposal_low_hz)
    peaks = _find_f0_guided_peak_proposals(
        encoded.magnitude, sample_rate, frame_size, f0_hz, confidence,
        replace(gate, guided_proposal_low_hz=lower, guided_proposal_high_hz=upper),
        tracks=None, track_match_cents=0.0,
    )
    new_peaks = np.array([p for p in peaks if p not in occupied_bins], dtype=np.int32)
    # At 3-4.5 bins per harmonic a +/-4-bin complex fit includes adjacent centers.
    observations = _parameterize_peak_kernel_candidates(
        encoded, spectrum, new_peaks, sample_rate, frame_size, analysis_window,
        frame_index, pitch_ratio, safety, replace(gate, kernel_fit_radius_bins=1),
    )
    supported = []
    for c in observations:
        h = round(c.f_src_hz / f0_hz)
        f_if = float(encoded.inst_freq_hz[c.peak_bin])
        if (h < 3 or c.f_src_hz >= upper or c.kernel_fit_score < 0.90
                or abs(f_if / bin_hz - c.peak_bin) > safety.max_if_offset_bins
                or abs(f_if - h * f0_hz) > 0.15 * f0_hz
                or _frequency_distance_cents(f_if, h * f0_hz) > gate.harmonic_tolerance_cents):
            continue
        c.proposal_kind = "low_f0_observed"
        supported.append(c)
    # Keep the existing low/mid contrast attenuation; no family or history boost.
    accepted, _, _ = _apply_harmonic_gate_to_candidates(
        supported, gate, f0_hint=(f0_hz, confidence), enable_guided_evidence=False,
    )
    for c in accepted:
        c.harmonic_index = round(c.f_src_hz / f0_hz)
    return accepted


def _adjacent_note_anchor(
    candidates: list[PartialCandidate], anchor_order: int, anchor_hz: float,
    grid_hz: float, encoded: IFEncodedSpectrum, spectrum: np.ndarray,
    window: np.ndarray, bin_hz: float, max_if_offset_bins: float,
    min_amplitude: float, gate: PeakKernelHarmonicGateConfig,
) -> tuple[PartialCandidate, int] | None:
    """Recheck an observed neighbour for note control only; never promote a partial."""
    for c in candidates:
        order = round(c.f_src_hz / grid_hz)
        if (order not in (1, 2, 3) or abs(order - anchor_order) != 1
                or c.f_src_hz > gate.f0_search_max_freq_hz or c.amplitude < min_amplitude
                or _frequency_distance_cents(c.f_src_hz, order * grid_hz) > gate.harmonic_tolerance_cents):
            continue
        k = c.peak_bin
        mag = encoded.magnitude
        f_if = float(encoded.inst_freq_hz[k])
        if (not mag[k-1] < mag[k] > mag[k+1] or not np.isfinite(f_if) or f_if <= 0
                or abs(f_if / bin_hz - k) > max_if_offset_bins
                or _frequency_distance_cents(f_if, order * grid_hz) > gate.harmonic_tolerance_cents
                or _frequency_distance_cents(f_if / order, anchor_hz) > 20
                or _frequency_distance_cents(c.f_src_hz / order, anchor_hz) > 20):
            continue
        # The wide fit includes adjacent harmonics at this spacing.
        fit = _kernel_fit_score(spectrum, k, c.b_src, c.amplitude, c.phase_src_est, window, 1)
        if fit >= 0.90:
            return c, order
    return None


def _observed_control_f0(
    candidates: list[PartialCandidate], encoded: IFEncodedSpectrum,
    current_grid_hz: float | None, gate: PeakKernelHarmonicGateConfig,
    *, spectrum: np.ndarray, window: np.ndarray, bin_hz: float,
    grid_confidence: float, max_if_offset_bins: float,
) -> float | None:
    """Read a musical F0 from this frame's strict peaks and selected grid."""
    if not candidates:
        return None
    strongest = max(candidates, key=lambda c: c.amplitude)
    if strongest.amplitude < 1e-4:
        return None
    power = np.square(encoded.magnitude, dtype=np.float64)
    total = power.sum()
    if total <= 0:
        return None
    k = strongest.peak_bin
    # A resolved, isolated sinusoid can supply its own frequency without a comb.
    if (gate.f0_min_hz <= strongest.f_src_hz <= gate.f0_max_hz
            and strongest.kernel_fit_score >= 0.95
            and power[k-1:k+2].sum() >= 0.95 * total):
        return strongest.f_src_hz
    if current_grid_hz is None:
        return None

    orders = []
    estimates = []
    weights = []
    covered_bins = np.zeros(power.size, dtype=bool)
    for c in candidates:
        if (c.f_src_hz > gate.f0_search_max_freq_hz or c.kernel_fit_score < 0.45
                or c.amplitude < 0.05 * strongest.amplitude):
            continue
        order = round(c.f_src_hz / current_grid_hz)
        if (order < 1 or _frequency_distance_cents(c.f_src_hz, order * current_grid_hz)
                > gate.harmonic_tolerance_cents):
            continue
        covered_bins[c.peak_bin-1:c.peak_bin+2] = True
        orders.append(order)
        estimates.append(c.f_src_hz / order)
        weights.append(c.amplitude ** 2)
    if power[covered_bins].sum() < 0.45 * total:
        return None
    if len(set(orders)) < 2:
        if (not orders or orders[0] not in (1, 2) or grid_confidence < 0.8
                or not 3 <= current_grid_hz / bin_hz <= 4.5):
            return None
        second = _adjacent_note_anchor(
            candidates, orders[0], float(np.average(estimates, weights=weights)),
            current_grid_hz, encoded, spectrum, window, bin_hz, max_if_offset_bins,
            0.05 * strongest.amplitude, gate,
        )
        if second is None:
            return None
        c, order = second
        orders.append(order)
        estimates.append(c.f_src_hz / order)
        weights.append(c.amplitude ** 2)
    # The comb can select a submultiple. Orders 4,8,12 carry a period four
    # times faster than that grid; orders 2,3,4 still support a missing F0.
    hz = float(np.gcd.reduce(orders) * np.average(estimates, weights=weights))
    return hz if gate.f0_min_hz <= hz <= gate.f0_max_hz else None


def _build_peak_kernel_candidates(
    encoded: IFEncodedSpectrum,
    spectrum: np.ndarray,
    peaks: np.ndarray,
    sample_rate: int,
    frame_size: int,
    analysis_window: np.ndarray,
    frame_index: int,
    pitch_ratio: float,
    safety: PeakKernelSafetyConfig,
    harmonic_gate: PeakKernelHarmonicGateConfig,
    tracks: list[PartialTrack] | None = None,
    track_match_cents: float = 80.0,
    previous_guided_f0_hz: float | None = None,
    previous_guided_f0_stable_frames: int = 0,
    pitch_control: Callable[[float | None], float] | None = None,
) -> tuple[list[PartialCandidate], float | None, int, HarmonicTransition, float]:
    """Build strict candidates, then add F0-guided weak harmonic proposals."""
    strict_peaks = np.asarray(peaks, dtype=np.int32)
    strict_candidates = _parameterize_peak_kernel_candidates(
        encoded=encoded,
        spectrum=spectrum,
        peaks=strict_peaks,
        sample_rate=sample_rate,
        frame_size=frame_size,
        analysis_window=analysis_window,
        frame_index=frame_index,
        pitch_ratio=pitch_ratio,
        safety=safety,
        harmonic_gate=harmonic_gate,
    )
    raw_f0_hint = _estimate_frame_f0_from_candidates(strict_candidates, harmonic_gate)
    selected_f0_hint = (
        _select_octave_aware_f0(
            raw_f0_hz=raw_f0_hint[0],
            raw_confidence=raw_f0_hint[1],
            candidates=strict_candidates,
            tracks=tracks,
            previous_f0_hz=previous_guided_f0_hz,
            gate=harmonic_gate,
        )
        if bool(harmonic_gate.guided_proposal)
        else raw_f0_hint
    )
    transition = HarmonicTransition()
    if (
        bool(harmonic_gate.guided_proposal)
        and int(previous_guided_f0_stable_frames)
        >= int(harmonic_gate.guided_f0_min_stable_frames)
    ):
        transition = _detect_harmonic_transition(
            current_f0_hz=selected_f0_hint[0],
            previous_f0_hz=previous_guided_f0_hz,
            candidates=strict_candidates,
            tracks=tracks,
            gate=harmonic_gate,
        )
    (
        guided_f0_hz,
        guided_f0_stable_frames,
        guided_f0_ready,
        guided_f0_can_create,
    ) = _update_guided_f0_stability(
        f0_hz=selected_f0_hint[0],
        f0_confidence=selected_f0_hint[1],
        previous_f0_hz=previous_guided_f0_hz,
        previous_stable_frames=previous_guided_f0_stable_frames,
        gate=harmonic_gate,
        transition_active=transition.active,
    )
    if pitch_control is not None:
        measured = _observed_control_f0(
            strict_candidates, encoded,
            guided_f0_hz if guided_f0_can_create else None, harmonic_gate,
            spectrum=spectrum, window=analysis_window, bin_hz=sample_rate / frame_size,
            grid_confidence=selected_f0_hint[1], max_if_offset_bins=safety.max_if_offset_bins,
        )
        pitch_ratio = cents_to_ratio(pitch_control(measured))
        for cand in strict_candidates:
            cand.f_out_hz = cand.f_src_hz * pitch_ratio
            cand.omega_out = 2.0 * np.pi * cand.f_out_hz / sample_rate

    guided_proposal_f0_confidence = 0.0
    guided_evidence_f0_confidence = 0.0
    if guided_f0_ready:
        guided_proposal_f0_confidence = (
            max(
                float(raw_f0_hint[1]),
                float(selected_f0_hint[1]),
                float(harmonic_gate.guided_min_f0_confidence),
            )
            if guided_f0_can_create
            else float(harmonic_gate.guided_min_f0_confidence)
        )
        guided_evidence_f0_confidence = (
            guided_proposal_f0_confidence
            if guided_f0_can_create
            else guided_proposal_f0_confidence
            * float(np.clip(harmonic_gate.guided_f0_hold_confidence_scale, 0.0, 1.0))
        )
    guided_render_limit_hz = float(safety.max_render_freq_hz)
    if guided_render_limit_hz > 0.0:
        guided_render_limit_hz = max(
            guided_render_limit_hz,
            float(harmonic_gate.guided_proposal_high_hz),
        )

    guided_peaks_array = _find_f0_guided_peak_proposals(
        magnitude=encoded.magnitude,
        sample_rate=sample_rate,
        frame_size=frame_size,
        f0_hz=guided_f0_hz,
        f0_confidence=guided_proposal_f0_confidence,
        gate=harmonic_gate,
        tracks=tracks,
        track_match_cents=track_match_cents,
        track_frequency_ratio=transition.frequency_ratio,
        max_source_freq_hz=(
            guided_render_limit_hz / max(float(pitch_ratio), 1e-12)
            if guided_render_limit_hz > 0.0
            else None
        ),
    )
    strict_peak_set = {int(peak) for peak in strict_peaks}
    guided_peak_set = {
        int(peak)
        for peak in guided_peaks_array
        if int(peak) not in strict_peak_set
    }
    guided_candidates = _parameterize_peak_kernel_candidates(
        encoded=encoded,
        spectrum=spectrum,
        peaks=np.asarray(sorted(guided_peak_set), dtype=np.int32),
        sample_rate=sample_rate,
        frame_size=frame_size,
        analysis_window=analysis_window,
        frame_index=frame_index,
        pitch_ratio=pitch_ratio,
        safety=safety,
        harmonic_gate=harmonic_gate,
        guided_peaks=guided_peak_set,
    )
    candidates = sorted(strict_candidates + guided_candidates, key=lambda c: c.f_src_hz)

    if guided_f0_hz is not None:
        filtered: list[PartialCandidate] = []
        for cand in candidates:
            if cand.proposal_kind != "f0_guided":
                filtered.append(cand)
                continue
            if (
                cand.f_src_hz < float(harmonic_gate.guided_proposal_low_hz)
                or cand.f_src_hz > float(harmonic_gate.guided_proposal_high_hz)
            ):
                continue
            if (
                guided_render_limit_hz > 0.0
                and cand.f_out_hz > guided_render_limit_hz
            ):
                continue
            if (
                cand.kernel_fit_score
                < float(harmonic_gate.guided_min_continuation_kernel_fit)
            ):
                continue
            harmonic_index = max(1, int(round(cand.f_src_hz / float(guided_f0_hz))))
            track_support = _candidate_track_support(
                f_src_hz=cand.f_src_hz,
                harmonic_index=harmonic_index,
                tracks=tracks,
                f0_hz=guided_f0_hz,
                track_match_cents=track_match_cents,
                track_frequency_ratio=transition.frequency_ratio,
            )
            if not guided_f0_can_create and track_support < 0.25:
                continue
            if (
                cand.kernel_fit_score >= float(harmonic_gate.guided_min_kernel_fit)
                or track_support >= 0.25
            ):
                filtered.append(cand)
        candidates = filtered

    candidates, _, _ = _apply_harmonic_gate_to_candidates(
        candidates,
        harmonic_gate,
        f0_hint=(
            (guided_f0_hz, guided_evidence_f0_confidence)
            if guided_f0_ready
            else selected_f0_hint
        ),
        baseline_f0_hint=selected_f0_hint,
        tracks=tracks,
        track_match_cents=track_match_cents,
        track_frequency_ratio=transition.frequency_ratio,
        enable_guided_evidence=guided_f0_ready,
        guided_continuation_only=guided_f0_ready and not guided_f0_can_create,
    )
    candidates = [
        cand
        for cand in candidates
        if (
            cand.proposal_kind != "f0_guided"
            or cand.structure_weight
            >= (
                float(harmonic_gate.track_update_min_weight)
                if cand.track_support >= 0.25
                else float(harmonic_gate.track_create_min_weight)
            )
        )
    ]
    if (harmonic_gate.enabled and harmonic_gate.guided_proposal and harmonic_gate.low_f0_recovery
            and guided_f0_can_create and guided_f0_hz is not None):
        extra = _recover_low_f0_peaks(
            strict_candidates, strict_peak_set | guided_peak_set, guided_f0_hz,
            selected_f0_hint[1], encoded, spectrum, sample_rate, frame_size,
            analysis_window, frame_index, pitch_ratio, safety, harmonic_gate,
        )
        candidates = sorted(candidates + extra, key=lambda c: c.f_src_hz)
    if bool(harmonic_gate.guided_proposal):
        renderable: list[PartialCandidate] = []
        for cand in candidates:
            render_limit_hz = _peak_kernel_render_limit_hz(
                f_src_hz=cand.f_src_hz,
                harmonic_index=cand.harmonic_index,
                safety=safety,
                gate=harmonic_gate,
            )
            if render_limit_hz <= 0.0 or cand.f_out_hz <= render_limit_hz:
                renderable.append(cand)
        candidates = renderable
    return candidates, guided_f0_hz, guided_f0_stable_frames, transition, pitch_ratio

def _match_candidates_to_tracks(
    candidates: list[PartialCandidate],
    tracks: list[PartialTrack],
    tracking: PeakKernelTrackingConfig,
    frequency_ratio: float = 1.0,
    transition_active: bool = False,
    use_velocity_prediction: bool = True,
) -> tuple[list[tuple[int, int]], list[int], list[int]]:
    """Greedy nearest-frequency matching between candidates and existing tracks.

    Returns:
        matched_pairs: list of (candidate_index, track_index)
        unmatched_candidate_indices
        unmatched_track_indices
    """
    if not candidates or not tracks:
        return [], list(range(len(candidates))), list(range(len(tracks)))

    def is_octave_relabel(candidate_index: int, track_index: int) -> bool:
        if candidate_index <= 0 or track_index <= 0:
            return False
        return (
            candidate_index == 2 * track_index
            or track_index == 2 * candidate_index
        )

    possible: list[tuple[float, int, int]] = []
    gate = float(
        tracking.transition_match_cents
        if bool(transition_active)
        else tracking.track_match_cents
    )
    for ci, cand in enumerate(candidates):
        for ti, track in enumerate(tracks):
            if bool(transition_active):
                predicted_ratio = max(1e-12, float(frequency_ratio))
            elif bool(use_velocity_prediction):
                predicted_cents = float(np.clip(
                    float(track.velocity_cents) * float(tracking.velocity_prediction),
                    -float(tracking.max_velocity_prediction_cents),
                    float(tracking.max_velocity_prediction_cents),
                ))
                predicted_ratio = cents_to_ratio(predicted_cents)
            else:
                predicted_ratio = 1.0
            predicted_frequency = float(track.f_src_hz) * predicted_ratio
            if (
                cand.harmonic_index is not None
                and track.harmonic_index is not None
                and cand.harmonic_index != track.harmonic_index
            ):
                # A grid change can relabel a continuous partial. Keep the wider
                # octave tolerance, but require a tight prediction for other changes.
                candidate_f0 = float(cand.f_src_hz) / float(cand.harmonic_index)
                if is_octave_relabel(cand.harmonic_index, track.harmonic_index):
                    tolerance_hz = 0.20 * candidate_f0
                else:
                    tolerance_hz = min(14.0, 0.11 * candidate_f0)
                if abs(float(cand.f_src_hz) - predicted_frequency) > tolerance_hz:
                    continue
            d = _frequency_distance_cents(cand.f_src_hz, predicted_frequency)
            if d <= gate:
                possible.append((d, ci, ti))

    possible.sort(key=lambda item: item[0])
    used_candidates: set[int] = set()
    used_tracks: set[int] = set()
    matched: list[tuple[int, int]] = []
    for _, ci, ti in possible:
        if ci in used_candidates or ti in used_tracks:
            continue
        used_candidates.add(ci)
        used_tracks.add(ti)
        matched.append((ci, ti))

    unmatched_candidates = [i for i in range(len(candidates)) if i not in used_candidates]
    unmatched_tracks = [i for i in range(len(tracks)) if i not in used_tracks]
    return matched, unmatched_candidates, unmatched_tracks

class _TrackedPeakKernelRenderer:
    """Tracked harmonic renderer shared by the hybrid processor internals."""

    def __init__(
        self,
        frame_size: int,
        analysis_hop: int,
        synthesis_hop: int,
        cents: float,
        peak_rel_threshold: float = 0.1,
        amplitude_gain: float = 1.0,
        peak_mode: str = "band_prominence",
        max_if_offset_bins: float = 0.75,
        max_delta_bins: float = 0.75,
        min_kernel_ratio: float = 0.10,
        max_render_freq_hz: float = 8000.0,
        amplitude_cap: float = 0.95,
        local_prominence_db: float = 6.0,
        local_prominence_radius_bins: int = 8,
        track_match_cents: float = 80.0,
        track_birth_fade_frames: int = 3,
        track_max_miss_frames: int = 2,
        track_death_decay: float = 0.5,
        track_attack_alpha: float = 0.6,
        track_release_alpha: float = 0.3,
        track_phase_correction: float = 0.0,
        enable_harmonic_gate: bool = True,
        harmonic_f0_min_hz: float = 70.0,
        harmonic_f0_max_hz: float = 400.0,
        harmonic_f0_search_max_freq_hz: float = 3000.0,
        harmonic_gate_start_freq_hz: float = 3000.0,
        harmonic_tolerance_cents: float = 35.0,
        high_harmonic_tolerance_cents: float = 25.0,
        min_harmonic_weight: float = 0.25,
        track_create_min_weight: float = 0.45,
        track_update_min_weight: float = 0.25,
        kernel_fit_radius_bins: int = 4,
        min_kernel_fit: float = 0.60,
        high_min_kernel_fit: float = 0.72,
        contrast_low_db: float = 6.0,
        contrast_mid_db: float = 15.0,
        contrast_high_db: float = 25.0,
        high_freq_contrast_scale: float = 0.75,
        min_structure_weight: float = 0.10,
        high_min_structure_weight: float = 0.10,
        low_mid_contrast_floor: float = 0.50,
        high_contrast_floor: float = 0.30,
        enable_harmonic_guided_proposal: bool = True,
        harmonic_guided_proposal_low_hz: float = 1500.0,
        harmonic_guided_proposal_high_hz: float = 10000.0,
        harmonic_guided_min_f0_confidence: float = 0.50,
        harmonic_guided_min_prominence_db: float = 2.0,
        harmonic_guided_min_kernel_fit: float = 0.45,
        harmonic_guided_search_fraction_f0: float = 0.35,
        enable_envelope_preservation: bool = True,
        envelope_alpha: float = 1.0,
        envelope_min_gain: float = 0.10,
        envelope_max_gain: float = 3.0,
        envelope_cepstral_lifter: int = 24,
        envelope_log_floor_db: float = -120.0,
        envelope_temporal_smoothing: float = 0.60,
        limit_frame_peak: bool = False,
        enable_harmonic_texture_partition: bool = False,
        enable_low_f0_recovery: bool = True,
        pitch_control: Callable[[float | None], float] | None = None,
    ):
        self.vocoder = InstantaneousFrequencyVocoder(frame_size, analysis_hop, synthesis_hop)
        self.frame_size = frame_size
        self.analysis_hop = analysis_hop
        self.synthesis_hop = synthesis_hop
        self.pitch_ratio = cents_to_ratio(cents)
        self.pitch_control = pitch_control
        self.peak_rel_threshold = peak_rel_threshold
        self.amplitude_gain = amplitude_gain
        self.limit_frame_peak = bool(limit_frame_peak)
        self.safety = PeakKernelSafetyConfig(
            peak_mode=peak_mode,
            max_if_offset_bins=max_if_offset_bins,
            max_delta_bins=max_delta_bins,
            min_kernel_ratio=min_kernel_ratio,
            max_render_freq_hz=max_render_freq_hz,
            amplitude_cap=amplitude_cap,
            local_prominence_db=local_prominence_db,
            local_prominence_radius_bins=local_prominence_radius_bins,
        )
        self.tracking = PeakKernelTrackingConfig(
            track_match_cents=track_match_cents,
            birth_fade_frames=max(1, int(track_birth_fade_frames)),
            max_miss_frames=max(0, int(track_max_miss_frames)),
            death_decay=float(np.clip(track_death_decay, 0.0, 1.0)),
            attack_alpha=float(np.clip(track_attack_alpha, 0.0, 1.0)),
            release_alpha=float(np.clip(track_release_alpha, 0.0, 1.0)),
            phase_correction=float(np.clip(track_phase_correction, 0.0, 1.0)),
        )
        self.harmonic_gate = PeakKernelHarmonicGateConfig(
            low_f0_recovery=enable_low_f0_recovery,
            enabled=bool(enable_harmonic_gate),
            f0_min_hz=float(harmonic_f0_min_hz),
            f0_max_hz=float(harmonic_f0_max_hz),
            f0_search_max_freq_hz=float(harmonic_f0_search_max_freq_hz),
            harmonic_gate_start_freq_hz=float(harmonic_gate_start_freq_hz),
            harmonic_tolerance_cents=float(harmonic_tolerance_cents),
            high_harmonic_tolerance_cents=float(high_harmonic_tolerance_cents),
            min_harmonic_weight=float(np.clip(min_harmonic_weight, 0.0, 1.0)),
            track_create_min_weight=float(np.clip(track_create_min_weight, 0.0, 1.0)),
            track_update_min_weight=float(np.clip(track_update_min_weight, 0.0, 1.0)),
            kernel_fit_radius_bins=max(1, int(kernel_fit_radius_bins)),
            min_kernel_fit=float(np.clip(min_kernel_fit, 0.0, 1.0)),
            high_min_kernel_fit=float(np.clip(high_min_kernel_fit, 0.0, 1.0)),
            contrast_low_db=float(contrast_low_db),
            contrast_mid_db=float(contrast_mid_db),
            contrast_high_db=float(contrast_high_db),
            high_freq_contrast_scale=float(np.clip(high_freq_contrast_scale, 0.0, 1.0)),
            min_structure_weight=float(np.clip(min_structure_weight, 0.0, 1.0)),
            high_min_structure_weight=float(np.clip(high_min_structure_weight, 0.0, 1.0)),
            low_mid_contrast_floor=float(np.clip(low_mid_contrast_floor, 0.0, 1.0)),
            high_contrast_floor=float(np.clip(high_contrast_floor, 0.0, 1.0)),
            guided_proposal=bool(enable_harmonic_guided_proposal),
            guided_proposal_low_hz=max(0.0, float(harmonic_guided_proposal_low_hz)),
            guided_proposal_high_hz=max(0.0, float(harmonic_guided_proposal_high_hz)),
            guided_min_f0_confidence=float(
                np.clip(harmonic_guided_min_f0_confidence, 0.0, 1.0)
            ),
            guided_min_prominence_db=float(harmonic_guided_min_prominence_db),
            guided_min_kernel_fit=float(np.clip(harmonic_guided_min_kernel_fit, 0.0, 1.0)),
            guided_search_fraction_f0=float(
                np.clip(harmonic_guided_search_fraction_f0, 0.05, 0.49)
            ),
        )
        self.envelope = PeakKernelEnvelopeConfig(
            enabled=bool(enable_envelope_preservation),
            cepstral_lifter=max(1, int(envelope_cepstral_lifter)),
            alpha=float(envelope_alpha),
            min_gain=max(0.0, float(envelope_min_gain)),
            max_gain=max(float(envelope_min_gain), float(envelope_max_gain)),
            log_floor_db=float(envelope_log_floor_db),
            temporal_smoothing=float(np.clip(envelope_temporal_smoothing, 0.0, 0.99)),
        )
        self.texture = PeakKernelTextureConfig(
            enabled=bool(enable_harmonic_texture_partition),
        )
        self.tracks_by_channel: list[list[PartialTrack]] | None = None
        self.prev_log_envelopes_by_channel: list[np.ndarray | None] | None = None
        self.prev_guided_f0_by_channel: list[float | None] | None = None
        self.guided_f0_stable_frames_by_channel: list[int] | None = None
        self.transition_by_channel: list[HarmonicTransition] | None = None
        self.next_track_id = 1
        self.dynamics: list[PartialDynamics] = []

    def _ensure_track_state(self, channels: int) -> None:
        if self.tracks_by_channel is None or len(self.tracks_by_channel) != channels:
            self.tracks_by_channel = [[] for _ in range(channels)]
            self.dynamics = [PartialDynamics() for _ in range(channels)]
            self.prev_log_envelopes_by_channel = [None for _ in range(channels)]
            self.prev_guided_f0_by_channel = [None for _ in range(channels)]
            self.guided_f0_stable_frames_by_channel = [0 for _ in range(channels)]
            self.transition_by_channel = [HarmonicTransition() for _ in range(channels)]
            self.next_track_id = 1

    def _log_envelope_for_channel(self, magnitude: np.ndarray, ch: int) -> np.ndarray | None:
        if not bool(self.envelope.enabled):
            return None
        current = _estimate_log_spectral_envelope(
            magnitude=magnitude,
            frame_size=self.frame_size,
            envelope=self.envelope,
        ).astype(np.float64, copy=False)
        if self.prev_log_envelopes_by_channel is None:
            return current
        prev = self.prev_log_envelopes_by_channel[ch]
        smoothing = float(self.envelope.temporal_smoothing)
        if prev is not None and prev.shape == current.shape and smoothing > 0.0:
            current = smoothing * prev + (1.0 - smoothing) * current
        self.prev_log_envelopes_by_channel[ch] = current.astype(np.float32, copy=True)
        return current

    def _attach_envelope_gains(
        self,
        candidates: list[PartialCandidate],
        log_env: np.ndarray | None,
        sample_rate: int,
    ) -> None:
        if not candidates:
            return
        for cand in candidates:
            b_out = float(cand.f_out_hz) * float(self.frame_size) / float(sample_rate)
            raw_gain = _envelope_gain_from_log_env(
                log_env=log_env,
                b_src=float(cand.b_src),
                b_out=b_out,
                envelope=self.envelope,
            )
            if cand.f_src_hz >= float(self.envelope.direct_evidence_start_hz):
                high_band = (
                    cand.f_src_hz
                    >= float(self.harmonic_gate.harmonic_gate_start_freq_hz)
                )
                min_fit = float(
                    self.harmonic_gate.high_min_kernel_fit
                    if high_band
                    else self.harmonic_gate.min_kernel_fit
                )
                fit_evidence = _soft_threshold_weight(
                    cand.kernel_fit_score,
                    min_fit,
                    0.20 if high_band else 0.25,
                )
                contrast_evidence = _peak_contrast_weight(
                    cand.prominence_db,
                    self.harmonic_gate,
                    high_band=False,
                )
                raw_gain = _confidence_weighted_envelope_gain(
                    raw_gain=raw_gain,
                    direct_evidence=max(fit_evidence, contrast_evidence),
                    evidence_floor=self.envelope.direct_evidence_floor,
                )
            cand.envelope_gain = float(np.clip(
                raw_gain,
                self.envelope.min_gain,
                self.envelope.max_gain,
            ))

    def _find_candidates(
        self,
        encoded: IFEncodedSpectrum,
        spectrum: np.ndarray,
        sample_rate: int,
        frame_index: int,
        analysis_window: np.ndarray,
        ch: int,
    ) -> list[PartialCandidate]:
        peaks = find_spectral_peaks_for_kernel(
            encoded.magnitude,
            sample_rate=sample_rate,
            frame_size=self.frame_size,
            peak_rel_threshold=self.peak_rel_threshold,
            peak_mode=self.safety.peak_mode,
            local_prominence_db=self.safety.local_prominence_db,
            local_prominence_radius_bins=self.safety.local_prominence_radius_bins,
        )
        previous_guided_f0 = (
            self.prev_guided_f0_by_channel[ch]
            if self.prev_guided_f0_by_channel is not None
            else None
        )
        previous_stable_frames = (
            self.guided_f0_stable_frames_by_channel[ch]
            if self.guided_f0_stable_frames_by_channel is not None
            else 0
        )
        (
            candidates,
            guided_f0_hz,
            guided_f0_stable_frames,
            transition,
            self.pitch_ratio,
        ) = _build_peak_kernel_candidates(
            encoded=encoded,
            spectrum=spectrum,
            peaks=peaks,
            sample_rate=sample_rate,
            frame_size=self.frame_size,
            analysis_window=analysis_window,
            frame_index=frame_index,
            pitch_ratio=self.pitch_ratio,
            safety=self.safety,
            harmonic_gate=self.harmonic_gate,
            tracks=(
                self.tracks_by_channel[ch]
                if self.tracks_by_channel is not None
                else None
            ),
            track_match_cents=float(self.tracking.track_match_cents),
            previous_guided_f0_hz=previous_guided_f0,
            previous_guided_f0_stable_frames=previous_stable_frames,
            pitch_control=self.pitch_control,
        )
        if self.prev_guided_f0_by_channel is not None:
            self.prev_guided_f0_by_channel[ch] = guided_f0_hz
        if self.guided_f0_stable_frames_by_channel is not None:
            self.guided_f0_stable_frames_by_channel[ch] = guided_f0_stable_frames
        if self.transition_by_channel is not None:
            self.transition_by_channel[ch] = transition
        log_env = self._log_envelope_for_channel(encoded.magnitude, ch)
        self._attach_envelope_gains(candidates, log_env, sample_rate)
        return candidates

    def _resolved_peaks(
        self, candidates: list[PartialCandidate], encoded: IFEncodedSpectrum,
        spectrum: np.ndarray, sample_rate: int, frame_index: int,
        window: np.ndarray, ch: int,
    ) -> list[PartialCandidate]:
        """Recover isolated weak peaks below the low band's relative threshold.

        Estimate the audible spacing again using only strict peaks. The tracking
        grid can be a subharmonic, and a single anchor cannot establish a note.
        """
        gate = self.harmonic_gate
        grid = self.prev_guided_f0_by_channel[ch]
        if (not gate.enabled or not gate.low_f0_recovery or grid is None
                or self.guided_f0_stable_frames_by_channel[ch] < gate.guided_f0_min_stable_frames):
            return []
        strict = [c for c in candidates if c.proposal_kind == "strict"]
        step = sample_rate / self.frame_size
        note = _observed_control_f0(
            strict, encoded, grid, gate, spectrum=spectrum, window=window, bin_hz=step,
            grid_confidence=0., max_if_offset_bins=self.safety.max_if_offset_bins,
        )
        if note is None or note / step <= 4.5:
            return []
        for order in (1, 2):
            if not any(_frequency_distance_cents(c.f_src_hz, note * order) <= 30 for c in strict):
                return []

        mag = encoded.magnitude
        limit = min(len(mag) - 5, int(np.ceil(1000 / step)))
        if limit < 4:
            return []
        threshold = self.peak_rel_threshold * mag[1:limit + 1].max()
        peaks = []
        for k in range(max(4, int(2.5 * note / step)), limit + 1):
            if mag[k] > threshold or not _is_local_maximum(mag, k):
                continue
            hz = float(encoded.inst_freq_hz[k])
            if not 0 < hz < 1000 or abs(hz / step - k) > self.safety.max_if_offset_bins:
                continue
            order = round(hz / note)
            if (order < 3 or abs(hz - order * note) > .15 * note
                    or _frequency_distance_cents(hz, order * note) > gate.harmonic_tolerance_cents):
                continue
            if any(abs(c.peak_bin - k) <= 3 for c in candidates):
                continue
            if any(_is_local_maximum(mag, j) and mag[j] >= mag[k] * 10**(-15 / 20)
                   for j in range(k - 3, k + 4) if j != k):
                continue
            peaks.append(k)
        if not peaks:
            return []
        nodes = _parameterize_peak_kernel_candidates(
            encoded, spectrum, np.array(peaks), sample_rate, self.frame_size, window,
            frame_index, self.pitch_ratio, self.safety, replace(gate, kernel_fit_radius_bins=1),
        )
        supported = [c for c in nodes if c.kernel_fit_score >= .90
                     and c.prominence_db >= self.safety.local_prominence_db]
        accepted, _, _ = _apply_harmonic_gate_to_candidates(
            supported, gate, f0_hint=(note, 1.), enable_guided_evidence=False,
        )
        for c in accepted:
            c.proposal_kind = "resolved_observed"
            c.harmonic_index = round(c.f_src_hz / grid)
        return accepted

    def _create_track(self, cand: PartialCandidate) -> PartialTrack:
        track = PartialTrack(
            track_id=self.next_track_id,
            f_src_hz=cand.f_src_hz,
            f_out_hz=cand.f_out_hz,
            omega_src=cand.omega_src,
            omega_out=cand.omega_out,
            phase_src=cand.phase_src_est,
            phase_out=cand.phase_src_est,
            amplitude_smooth=cand.amplitude,
            render_weight_smooth=cand.render_weight,
            envelope_gain_smooth=cand.envelope_gain,
            age=0,
            miss_count=0,
            last_peak_bin=cand.peak_bin,
            harmonic_index=cand.harmonic_index,
            velocity_cents=0.0,
        )
        self.next_track_id += 1
        return track

    def _oscillator(
        self, track: PartialTrack, n: np.ndarray, analysis_window: np.ndarray,
        nyquist: float, gain: float, phase: float,
    ) -> np.ndarray | float:
        max_render_freq = _peak_kernel_render_limit_hz(
            f_src_hz=track.f_src_hz,
            harmonic_index=track.harmonic_index,
            safety=self.safety,
            gate=self.harmonic_gate,
        )
        if max_render_freq > 0.0 and track.f_out_hz > max_render_freq:
            return 0.0
        if not (0.0 < track.f_out_hz < nyquist):
            return 0.0
        amp = (
            float(self.amplitude_gain)
            * float(gain)
            * float(track.amplitude_smooth)
            * float(track.render_weight_smooth)
            * float(track.envelope_gain_smooth)
        )
        if amp <= 0.0:
            return 0.0
        return amp * analysis_window * np.cos(float(phase) + float(track.omega_out) * n)

    def _advance_tracks_and_render(
        self,
        candidates: list[PartialCandidate],
        ch: int,
        n: np.ndarray,
        analysis_window: np.ndarray,
        sample_rate: int,
        voices: list[tuple[PartialTrack, float]] | None = None,
    ) -> np.ndarray:
        assert self.tracks_by_channel is not None
        tracks = self.tracks_by_channel[ch]
        transition = (
            self.transition_by_channel[ch]
            if self.transition_by_channel is not None
            else HarmonicTransition()
        )
        update_min = float(self.harmonic_gate.track_update_min_weight)
        create_min = float(self.harmonic_gate.track_create_min_weight)
        for cand in candidates:
            cand.render_availability = 0.0
            cand.track_id = None
        track_candidates = [cand for cand in candidates if cand.structure_weight >= update_min]
        matched, unmatched_candidates, unmatched_tracks = _match_candidates_to_tracks(
            candidates=track_candidates,
            tracks=tracks,
            tracking=self.tracking,
            frequency_ratio=transition.frequency_ratio,
            transition_active=transition.active,
            use_velocity_prediction=bool(self.harmonic_gate.guided_proposal),
        )

        y = np.zeros(self.frame_size, dtype=np.float64)
        nyquist = 0.5 * float(sample_rate)

        def emit(track: PartialTrack, gain: float) -> None:
            nonlocal y
            y += self._oscillator(track, n, analysis_window, nyquist, gain, track.phase_out)
            if voices is not None:
                voices.append((track, gain))

        keep_tracks: list[PartialTrack] = []
        matched_track_indices = {ti for _, ti in matched}

        for ci, ti in matched:
            cand = track_candidates[ci]
            track = tracks[ti]
            movement_cents = _signed_frequency_error_cents(
                cand.f_src_hz,
                track.f_src_hz,
            )

            # Integrate between window centers. The oscillator stores phase at
            # sample zero, so translate back using the new frame's frequency.
            prev_omega = float(track.omega_out)
            next_omega = float(cand.omega_out)
            phase_out = float(track.phase_out) + 0.5 * (prev_omega + next_omega) * self.synthesis_hop
            phase_out += 0.5 * self.frame_size * (prev_omega - next_omega)

            # Optional PLL-like source phase correction. Default is 0.0, so the
            # shifted oscillator is governed by its own integrated phase.
            gamma = float(self.tracking.phase_correction)
            phase_src_pred = float(track.phase_src) + 0.5 * (float(track.omega_src) + float(cand.omega_src)) * float(self.analysis_hop)
            src_err = float(princarg(float(cand.phase_src_est) - phase_src_pred))
            if gamma > 0.0:
                phase_out += gamma * src_err
                track.phase_src = phase_src_pred + gamma * src_err
            else:
                track.phase_src = phase_src_pred

            if cand.amplitude > track.amplitude_smooth:
                alpha = float(self.tracking.attack_alpha)
            else:
                alpha = float(self.tracking.release_alpha)
            track.amplitude_smooth = (1.0 - alpha) * float(track.amplitude_smooth) + alpha * float(cand.amplitude)
            if cand.render_weight > track.render_weight_smooth:
                weight_alpha = float(self.tracking.attack_alpha)
            else:
                weight_alpha = float(self.tracking.release_alpha)
            track.render_weight_smooth = (
                (1.0 - weight_alpha) * float(track.render_weight_smooth)
                + weight_alpha * float(cand.render_weight)
            )
            if cand.envelope_gain > track.envelope_gain_smooth:
                env_alpha = float(self.tracking.attack_alpha)
            else:
                env_alpha = float(self.tracking.release_alpha)
            track.envelope_gain_smooth = (
                (1.0 - env_alpha) * float(track.envelope_gain_smooth)
                + env_alpha * float(cand.envelope_gain)
            )
            track.phase_out = phase_out
            track.f_src_hz = cand.f_src_hz
            track.f_out_hz = cand.f_out_hz
            track.omega_src = cand.omega_src
            track.omega_out = cand.omega_out
            track.miss_count = 0
            track.last_peak_bin = cand.peak_bin
            if cand.harmonic_index is not None:
                track.harmonic_index = cand.harmonic_index
            track.velocity_cents = (
                0.5 * float(track.velocity_cents)
                + 0.5 * float(movement_cents)
            )

            gain = _birth_gain(track.age, self.tracking.birth_fade_frames)
            cand.render_availability = _render_availability(
                candidate_amplitude=cand.amplitude,
                track_amplitude=track.amplitude_smooth,
                render_weight=track.render_weight_smooth,
                birth_gain=gain,
            )
            cand.track_id = track.track_id
            emit(track, gain)
            track.age += 1
            keep_tracks.append(track)

        for ci in unmatched_candidates:
            cand = track_candidates[ci]
            if cand.structure_weight < create_min:
                continue
            track = self._create_track(cand)
            gain = _birth_gain(track.age, self.tracking.birth_fade_frames)
            cand.render_availability = _render_availability(
                candidate_amplitude=cand.amplitude,
                track_amplitude=track.amplitude_smooth,
                render_weight=track.render_weight_smooth,
                birth_gain=gain,
            )
            cand.track_id = track.track_id
            emit(track, gain)
            track.age += 1
            keep_tracks.append(track)

        for ti in unmatched_tracks:
            if ti in matched_track_indices:
                continue
            track = tracks[ti]
            next_miss = int(track.miss_count) + 1
            render_miss_limit = int(self.tracking.max_miss_frames)
            hold_identity = (
                bool(self.harmonic_gate.guided_proposal)
                and track.harmonic_index is not None
                and track.f_src_hz >= float(self.harmonic_gate.guided_proposal_low_hz)
                and track.f_src_hz <= float(self.harmonic_gate.guided_proposal_high_hz)
            )
            identity_hold_limit = (
                max(
                    render_miss_limit,
                    int(self.tracking.harmonic_identity_hold_frames),
                )
                if hold_identity
                else render_miss_limit
            )
            if next_miss > identity_hold_limit:
                continue
            track.miss_count = next_miss
            track.phase_out = float(track.phase_out) + float(track.omega_out) * float(self.synthesis_hop)
            track.phase_src = float(track.phase_src) + float(track.omega_src) * float(self.analysis_hop)
            track.velocity_cents *= 0.5
            track.amplitude_smooth *= float(self.tracking.death_decay)
            track.render_weight_smooth *= float(self.tracking.death_decay)
            can_render_miss = (
                next_miss <= render_miss_limit
                and track.amplitude_smooth * track.render_weight_smooth > 1e-8
            )
            if can_render_miss:
                # Missing tracks are not new births; their gain is controlled by
                # death_decay and miss_count.
                emit(track, 1.0)
            if can_render_miss or hold_identity:
                track.age += 1
                keep_tracks.append(track)

        keep_tracks.sort(key=lambda t: t.f_src_hz)
        self.tracks_by_channel[ch] = keep_tracks
        return y

    def _harmonic_input_estimate(
        self,
        candidates: list[PartialCandidate],
        n: np.ndarray,
        analysis_window: np.ndarray,
    ) -> np.ndarray:
        """Frame-local source-frequency harmonic model for residual subtraction."""
        y = np.zeros(self.frame_size, dtype=np.float64)
        for cand in candidates:
            effective_subtract_weight = min(
                float(cand.subtract_weight),
                float(cand.render_availability),
            )
            amp = effective_subtract_weight * float(cand.amplitude)
            if amp <= 0.0:
                continue
            y += amp * analysis_window * np.cos(
                float(cand.phase_src_est) + float(cand.omega_src) * n
            )
        return y

class IFSpectralPeakKernelResidualHybridProcessor(_TrackedPeakKernelRenderer):
    """Tracked harmonic renderer with local GH on the remaining residual."""

    def __init__(
        self,
        *args,
        residual_mix: float = 1.0,
        enable_band_limited_residual: bool = True,
        residual_low_edge_hz: float = 1000.0,
        residual_mid_edge_hz: float = 3000.0,
        residual_high_edge_hz: float = 12000.0,
        residual_low_mix: float = 0.12,
        residual_mid_mix: float = 0.45,
        residual_high_mix: float = 0.65,
        residual_air_mix: float = 0.95,
        residual_transition_hz: float = 800.0,
        enable_harmonic_mask_residual: bool = False,
        harmonic_mask_start_hz: float = 3000.0,
        harmonic_mask_transition_hz: float = 1000.0,
        harmonic_mask_strength: float = 0.75,
        harmonic_mask_gamma: float = 1.0,
        harmonic_mask_floor: float = 0.30,
        harmonic_mask_smooth_bins: int = 3,
        harmonic_mask_max: float = 0.95,
        enable_residual_weak_shift: bool = True,
        residual_weak_shift_strength: float = 0.50,
        residual_weak_shift_mix: float = 1.00,
        residual_weak_shift_start_hz: float = 2500.0,
        residual_weak_shift_transition_hz: float = 1000.0,
        enable_core_residual_fill: bool = True,
        core_residual_fill_low_hz: float = 1200.0,
        core_residual_fill_high_hz: float = 3500.0,
        core_residual_fill_transition_hz: float = 800.0,
        core_residual_fill_shift_strength: float = 1.00,
        core_residual_fill_mix: float = 1.00,
        core_residual_fill_gain: float = 1.00,
        enable_core_residual_fill_hole_aware: bool = True,
        core_residual_fill_hole_margin_db: float = 6.0,
        core_residual_fill_hole_range_db: float = 24.0,
        enable_residual_risky_band_depitch: bool = True,
        residual_risky_band_low_hz: float = 8000.0,
        residual_risky_band_high_hz: float = 12000.0,
        residual_risky_band_transition_hz: float = 800.0,
        residual_risky_band_shift_strength: float = 1.00,
        residual_risky_band_mix: float = 1.00,
        residual_risky_band_gain: float = 1.00,
        enable_harmonic_texture: bool = True,
        harmonic_texture_mix: float = 1.0,
        enable_gh: bool = True,
        **kwargs,
    ):
        super().__init__(*args, **kwargs)
        self.enable_gh = enable_gh
        self.gh: ResidualGH | None = None
        self.input_prefix = 0
        self.preview = False
        self.vocal = None
        self.observations: list[PartialCandidate] = []
        self.residual_mix = float(residual_mix)
        self.residual_config = PeakKernelResidualConfig(
            band_limited=bool(enable_band_limited_residual),
            low_edge_hz=float(residual_low_edge_hz),
            mid_edge_hz=float(residual_mid_edge_hz),
            high_edge_hz=float(residual_high_edge_hz),
            low_mix=max(0.0, float(residual_low_mix)),
            mid_mix=max(0.0, float(residual_mid_mix)),
            high_mix=max(0.0, float(residual_high_mix)),
            air_mix=max(0.0, float(residual_air_mix)),
            transition_hz=max(1.0, float(residual_transition_hz)),
            harmonic_mask=bool(enable_harmonic_mask_residual),
            harmonic_mask_start_hz=max(0.0, float(harmonic_mask_start_hz)),
            harmonic_mask_transition_hz=max(1.0, float(harmonic_mask_transition_hz)),
            harmonic_mask_strength=float(np.clip(harmonic_mask_strength, 0.0, 1.0)),
            harmonic_mask_gamma=max(0.01, float(harmonic_mask_gamma)),
            harmonic_mask_floor=float(np.clip(harmonic_mask_floor, 0.0, 1.0)),
            harmonic_mask_smooth_bins=max(0, int(harmonic_mask_smooth_bins)),
            harmonic_mask_max=float(np.clip(harmonic_mask_max, 0.0, 1.0)),
            weak_shift=bool(enable_residual_weak_shift),
            weak_shift_strength=float(np.clip(residual_weak_shift_strength, 0.0, 1.0)),
            weak_shift_mix=float(np.clip(residual_weak_shift_mix, 0.0, 1.0)),
            weak_shift_start_hz=max(0.0, float(residual_weak_shift_start_hz)),
            weak_shift_transition_hz=max(1.0, float(residual_weak_shift_transition_hz)),
            core_fill=bool(enable_core_residual_fill),
            core_fill_low_hz=max(0.0, float(core_residual_fill_low_hz)),
            core_fill_high_hz=max(0.0, float(core_residual_fill_high_hz)),
            core_fill_transition_hz=max(1.0, float(core_residual_fill_transition_hz)),
            core_fill_shift_strength=float(np.clip(core_residual_fill_shift_strength, 0.0, 1.0)),
            core_fill_mix=float(np.clip(core_residual_fill_mix, 0.0, 1.0)),
            core_fill_gain=max(0.0, float(core_residual_fill_gain)),
            core_fill_hole_aware=bool(enable_core_residual_fill_hole_aware),
            core_fill_hole_margin_db=max(0.0, float(core_residual_fill_hole_margin_db)),
            core_fill_hole_range_db=max(1.0, float(core_residual_fill_hole_range_db)),
            risky_band_depitch=bool(enable_residual_risky_band_depitch),
            risky_band_low_hz=max(0.0, float(residual_risky_band_low_hz)),
            risky_band_high_hz=max(0.0, float(residual_risky_band_high_hz)),
            risky_band_transition_hz=max(1.0, float(residual_risky_band_transition_hz)),
            risky_band_shift_strength=float(np.clip(residual_risky_band_shift_strength, 0.0, 1.0)),
            risky_band_mix=float(np.clip(residual_risky_band_mix, 0.0, 1.0)),
            risky_band_gain=float(np.clip(residual_risky_band_gain, 0.0, 1.0)),
        )
        self.residual_weak_vocoder: InstantaneousFrequencyVocoder | None = None
        self.residual_core_vocoder: InstantaneousFrequencyVocoder | None = None
        self.residual_risky_vocoder: InstantaneousFrequencyVocoder | None = None
        self.texture.output_enabled = bool(enable_harmonic_texture)
        self.texture.mix = float(np.clip(harmonic_texture_mix, 0.0, 1.0))
        self.texture.enabled = bool(
            self.texture.enabled or self.texture.output_enabled
        )
        self.texture_vocoder: InstantaneousFrequencyVocoder | None = None
        if self.residual_config.weak_shift:
            self.residual_weak_vocoder = InstantaneousFrequencyVocoder(
                frame_size=self.frame_size,
                analysis_hop=self.analysis_hop,
                synthesis_hop=self.synthesis_hop,
            )
        if self.texture.output_enabled:
            self.texture_vocoder = InstantaneousFrequencyVocoder(
                frame_size=self.frame_size,
                analysis_hop=self.analysis_hop,
                synthesis_hop=self.synthesis_hop,
            )
        if self.residual_config.core_fill:
            self.residual_core_vocoder = InstantaneousFrequencyVocoder(
                frame_size=self.frame_size,
                analysis_hop=self.analysis_hop,
                synthesis_hop=self.synthesis_hop,
            )
        if self.residual_config.risky_band_depitch:
            self.residual_risky_vocoder = InstantaneousFrequencyVocoder(
                frame_size=self.frame_size,
                analysis_hop=self.analysis_hop,
                synthesis_hop=self.synthesis_hop,
            )

    def _harmonic_texture_output_spectrum(
        self,
        residual_spectrum: np.ndarray,
        partition: HarmonicTexturePartition,
        input_spectrum: np.ndarray,
        harmonic_input_est: np.ndarray,
        sample_rate: int,
        ch: int,
        frame_index: int,
        channels: int,
    ) -> np.ndarray:
        """Render track-owned texture with an independent IF phase state."""
        vocoder = self.texture_vocoder
        if vocoder is None:
            raise RuntimeError("Harmonic texture IF vocoder was not initialized.")

        R = np.asarray(residual_spectrum, dtype=np.complex128)
        vocoder._ensure_state(channels, R.shape[0])
        encoded = vocoder.encode(
            spectrum=R,
            sample_rate=sample_rate,
            ch=ch,
            frame_index=frame_index,
        )

        source_gain = None
        if self.residual_config.harmonic_mask:
            source_gain = _harmonic_residual_mask_gain(
                input_spectrum=input_spectrum,
                harmonic_input_est=harmonic_input_est,
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                residual=self.residual_config,
            )

        if abs(self.pitch_ratio - 1.0) <= 1e-12:
            shifted = np.asarray(
                partition.texture_spectrum,
                dtype=np.complex128,
            ).copy()
            if source_gain is not None:
                shifted *= source_gain
            vocoder.phase_acc[ch] = encoded.analysis_phase
        else:
            remapped = _remap_harmonic_texture_if_spectrum(
                encoded=encoded,
                partition=partition,
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                source_gain=source_gain,
            )
            shifted = vocoder.decode(
                encoded=remapped,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )

        vocoder.update_analysis_state(encoded, ch)
        return np.asarray(shifted, dtype=np.complex128)

    def _if_gather_weak_shift_spectrum(
        self,
        residual_spectrum: np.ndarray,
        input_spectrum: np.ndarray,
        harmonic_input_est: np.ndarray,
        sample_rate: int,
        ch: int,
        frame_index: int,
        channels: int,
        harmonic_shifted_frame: np.ndarray | None = None,
    ) -> np.ndarray:
        """Weakly remap the residual with optional high-risk-band de-pitch.

        A broad IF-gather weak-shift lets residual texture follow
        pitch movement without being converted into deterministic partials.

        The optional core-band stage fills gaps with de-pitched residual
        (default 1.2kHz-3.5kHz). It replaces/fades residual texture toward a
        full-ratio IF gather result where sparse harmonic rendering leaves a
        mid-band hole, without changing the harmonic branch itself.

        A stricter de-pitch stage operates only inside the risky band
        (default 8kHz-12kHz). That band can carry audible source-pitch / source
        color cues, but it is also part of the perceived air band. Therefore it
        is not hard-muted: it receives a stronger IF remap and a configurable
        post gain. No extra stretch-resample/high-air hybrid is inserted here.
        """
        cfg = self.residual_config
        R = np.asarray(residual_spectrum, dtype=np.complex128).copy()
        gh = self.gh
        if cfg.harmonic_mask:
            R *= _harmonic_residual_mask_gain(
                input_spectrum=input_spectrum,
                harmonic_input_est=harmonic_input_est,
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                residual=cfg,
            )

        if abs(self.pitch_ratio - 1.0) <= 1e-12:
            # A variable-ratio caller can leave unity on the next frame.
            if gh is not None:
                gh.reset_shift()
            phase = np.angle(R).astype(np.float32)
            for vocoder in (
                self.residual_weak_vocoder, self.residual_core_vocoder, self.residual_risky_vocoder,
            ):
                if vocoder is not None:
                    vocoder._ensure_state(channels, R.shape[0])
                    vocoder.prev_phase[ch] = phase
                    vocoder.phase_acc[ch] = phase
            return R.copy()

        out = R.copy()
        gradient = R
        risky_ratio, beta = 1., None
        if cfg.weak_shift and cfg.weak_shift_strength > 0.0 and cfg.weak_shift_mix > 0.0:
            vocoder = self.residual_weak_vocoder
            if vocoder is None:
                raise RuntimeError("Residual IF weak-shift vocoder was not initialized.")
            vocoder._ensure_state(channels, R.shape[0])
            encoded = vocoder.encode(
                spectrum=R,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            weak_ratio = float(self.pitch_ratio) ** float(cfg.weak_shift_strength)
            remapped = gather_remap_if_spectrum(encoded, weak_ratio)
            shifted = vocoder.decode(
                encoded=remapped,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            vocoder.update_analysis_state(encoded, ch)
            alpha = _residual_weak_shift_mix_curve(
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                residual=cfg,
            )
            out = _power_phase_spectral_crossfade(R, shifted, alpha)
            if gh is not None:
                weak_gh = gh.gradient("weak", R, shifted, remapped.inst_freq_hz, weak_ratio)
                gradient = _power_phase_spectral_crossfade(R, weak_gh, alpha)

        if (
            cfg.core_fill
            and cfg.core_fill_shift_strength > 0.0
            and cfg.core_fill_mix > 0.0
            and cfg.core_fill_high_hz > cfg.core_fill_low_hz
        ):
            core_vocoder = self.residual_core_vocoder
            if core_vocoder is None:
                raise RuntimeError("Residual core-fill IF vocoder was not initialized.")
            core_vocoder._ensure_state(channels, R.shape[0])
            core_encoded = core_vocoder.encode(
                spectrum=R,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            core_ratio = float(self.pitch_ratio) ** float(cfg.core_fill_shift_strength)
            core_remapped = gather_remap_if_spectrum(core_encoded, core_ratio)
            core_shifted = core_vocoder.decode(
                encoded=core_remapped,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            core_vocoder.update_analysis_state(core_encoded, ch)

            if gh is not None:
                core_gh = gh.gradient("core", R, core_shifted, core_remapped.inst_freq_hz, core_ratio)
                core_gh = core_gh * float(cfg.core_fill_gain)
            if cfg.core_fill_gain != 1.0:
                core_shifted = core_shifted * float(cfg.core_fill_gain)

            core_alpha = _residual_core_fill_band_curve(
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                residual=cfg,
            )
            harmonic = None
            if cfg.core_fill_hole_aware and harmonic_shifted_frame is not None:
                harmonic = rfft(np.asarray(harmonic_shifted_frame, dtype=np.float64))

            def fill(base, core):
                # Hole weights belong to the endpoint, not the final crossfade.
                weight = core_alpha
                if harmonic is not None:
                    weight = weight * _residual_core_fill_hole_curve(
                        shifted_core_spectrum=core, harmonic_shifted_spectrum=harmonic, residual=cfg,
                    )
                return _power_phase_spectral_crossfade(base, core, weight)

            out = fill(out, core_shifted)
            if gh is not None:
                gradient = fill(gradient, core_gh)

        if (
            cfg.risky_band_depitch
            and cfg.risky_band_shift_strength > 0.0
            and cfg.risky_band_mix > 0.0
        ):
            risky_vocoder = self.residual_risky_vocoder
            if risky_vocoder is None:
                raise RuntimeError("Residual risky-band IF vocoder was not initialized.")
            risky_vocoder._ensure_state(channels, R.shape[0])
            risky_encoded = risky_vocoder.encode(
                spectrum=R,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            risky_ratio = float(self.pitch_ratio) ** float(cfg.risky_band_shift_strength)
            risky_remapped = gather_remap_if_spectrum(risky_encoded, risky_ratio)
            risky_shifted = risky_vocoder.decode(
                encoded=risky_remapped,
                sample_rate=sample_rate,
                ch=ch,
                frame_index=frame_index,
            )
            risky_vocoder.update_analysis_state(risky_encoded, ch)

            risky_band = _residual_risky_band_curve(
                sample_rate=sample_rate,
                frame_size=self.frame_size,
                residual=cfg,
            )
            beta = float(cfg.risky_band_mix) * risky_band
            out = _power_phase_spectral_crossfade(out, risky_shifted, beta)

            # Optional post gain only where risky-band de-pitch is active.
            # The default is unity so de-pitched texture is not
            # attenuated a second time after the static residual band curve.
            band_gain = 1.0 - beta * (1.0 - float(cfg.risky_band_gain))
            out = out * band_gain
            if gh is not None:
                risky_gh = gh.gradient("risky", R, risky_shifted, risky_remapped.inst_freq_hz, risky_ratio)
                gradient = _power_phase_spectral_crossfade(gradient, risky_gh, beta) * band_gain

        if gh is not None:
            out = gh.mix(out, gradient, R, _power_phase_spectral_crossfade, risky_ratio, beta)
        return out.astype(np.complex128, copy=False)

    def process_frame_components(
        self,
        frame: np.ndarray,
        ctx: FrameContext,
        *,
        pitch_ratio: float | None = None,
    ) -> PeakKernelFrameComponents:
        """Run one window with an optional linear ratio at its analysis center."""
        if pitch_ratio is not None:
            if self.pitch_control is not None:
                raise ValueError("Cannot combine Auto with an external pitch_ratio")
            if not np.isfinite(pitch_ratio) or pitch_ratio <= 0:
                raise ValueError("pitch_ratio must be positive and finite")
            self.pitch_ratio = float(pitch_ratio)
        if self.pitch_control is not None and ctx.channels != 1:
            raise ValueError("frame pitch control requires mono input")
        if (self.enable_gh and ctx.channels == 1 and ctx.sample_rate > 20000
                and self.frame_size % 2 == 0 and self.analysis_hop == self.synthesis_hop
                and self.analysis_hop <= self.frame_size // 2):
            if self.gh is None or ctx.frame_index == 0:
                self.gh = ResidualGH(ctx.stft, ctx.sample_rate)
            raw = ctx.input_samples
            if raw is None:
                # Only windowed samples are available here. The first Hann
                # coefficient is zero, so the first sample cannot be recovered.
                window = ctx.stft.analysis_window_2d
                raw = np.divide(frame, window, out=np.zeros_like(frame), where=window != 0.)
            self.gh.observe(ctx.analysis_offset - self.input_prefix, raw[:ctx.valid_input_length, 0])
        else:
            self.gh = None
        harmonic_out = np.zeros_like(frame, dtype=np.float64)
        texture_out_all = np.zeros_like(frame, dtype=np.float64)
        remaining_out_all = np.zeros_like(frame, dtype=np.float64)
        residual_out_all = np.zeros_like(frame, dtype=np.float64)
        collect_source_partition = bool(self.texture.enabled)
        if collect_source_partition:
            harmonic_source_all = np.zeros_like(frame, dtype=np.float64)
            texture_source_all = np.zeros_like(frame, dtype=np.float64)
            remaining_source_all = np.zeros_like(frame, dtype=np.float64)
        else:
            harmonic_source_all = np.empty((0, 0), dtype=np.float64)
            texture_source_all = np.empty((0, 0), dtype=np.float64)
            remaining_source_all = np.empty((0, 0), dtype=np.float64)
        n = np.arange(self.frame_size, dtype=np.float64)
        analysis_window = np.asarray(ctx.stft.analysis_window, dtype=np.float64)

        self._ensure_track_state(ctx.channels)
        for ch in range(ctx.channels):
            x = np.asarray(frame[:, ch], dtype=np.float64)
            X = rfft(x)
            self.vocoder._ensure_state(ctx.channels, X.shape[0])
            encoded = self.vocoder.encode(X, ctx.sample_rate, ch, ctx.frame_index)

            if self.vocal is not None:
                self.vocal.layer.read_peaks(encoded)
            candidates = self._find_candidates(
                encoded=encoded,
                spectrum=X,
                sample_rate=ctx.sample_rate,
                frame_index=ctx.frame_index,
                analysis_window=analysis_window,
                ch=ch,
            )
            # Auto's padded stream is real input. Only the detached file-head
            # preview skips weak-peak recovery and the envelope corrections.
            if not self.preview and ctx.valid_input_length == self.frame_size:
                extra = self._resolved_peaks(
                    candidates, encoded, X, ctx.sample_rate, ctx.frame_index, analysis_window, ch,
                )
                if extra:
                    self._attach_envelope_gains(extra, self.prev_log_envelopes_by_channel[ch], ctx.sample_rate)
                    candidates = sorted(candidates + extra, key=lambda c: c.f_src_hz)
            self.observations = candidates
            voices = []
            harmonic_shifted = self._advance_tracks_and_render(
                voices=voices,
                candidates=candidates,
                ch=ch,
                n=n,
                analysis_window=analysis_window,
                sample_rate=ctx.sample_rate,
            )
            harmonic_input_est = self._harmonic_input_estimate(
                candidates=candidates,
                n=n,
                analysis_window=analysis_window,
            )

            residual_frame = x - harmonic_input_est
            residual_spectrum = None
            texture_out = np.zeros(self.frame_size, dtype=np.float64)
            remaining_frame = residual_frame
            remaining_spectrum = None
            if collect_source_partition:
                residual_spectrum = rfft(residual_frame)
                partition = _partition_harmonic_texture_source(
                    residual_spectrum=residual_spectrum,
                    candidates=candidates,
                    sample_rate=ctx.sample_rate,
                    frame_size=self.frame_size,
                    texture=self.texture,
                )
                texture_source = irfft(
                    partition.texture_spectrum,
                    n=self.frame_size,
                ).astype(np.float64, copy=False)
                remaining_source = irfft(
                    partition.remaining_spectrum,
                    n=self.frame_size,
                ).astype(np.float64, copy=False)
                if self.texture.output_enabled:
                    texture_shifted_spectrum = (
                        self._harmonic_texture_output_spectrum(
                            residual_spectrum=residual_spectrum,
                            partition=partition,
                            input_spectrum=X,
                            harmonic_input_est=harmonic_input_est,
                            sample_rate=ctx.sample_rate,
                            ch=ch,
                            frame_index=ctx.frame_index,
                            channels=ctx.channels,
                        )
                    )
                    texture_out = _apply_residual_branch_processing(
                        residual_frame=texture_source,
                        input_spectrum=X,
                        harmonic_input_est=harmonic_input_est,
                        sample_rate=ctx.sample_rate,
                        frame_size=self.frame_size,
                        residual=self.residual_config,
                        residual_mix=self.residual_mix,
                        residual_spectrum_override=texture_shifted_spectrum,
                        skip_harmonic_mask=True,
                    )
                    remaining_frame = remaining_source
                    remaining_spectrum = partition.remaining_spectrum

            residual_spectrum_override = None
            if (self.residual_config.weak_shift or self.residual_config.risky_band_depitch
                    or self.residual_config.core_fill):
                if remaining_spectrum is None:
                    if residual_spectrum is None:
                        residual_spectrum = rfft(residual_frame)
                    remaining_spectrum = residual_spectrum
                residual_spectrum_override = self._if_gather_weak_shift_spectrum(
                    residual_spectrum=remaining_spectrum,
                    input_spectrum=X,
                    harmonic_input_est=harmonic_input_est,
                    sample_rate=ctx.sample_rate,
                    ch=ch,
                    frame_index=ctx.frame_index,
                    channels=ctx.channels,
                    harmonic_shifted_frame=harmonic_shifted,
                )

            remaining_out = _apply_residual_branch_processing(
                residual_frame=remaining_frame,
                input_spectrum=X,
                harmonic_input_est=harmonic_input_est,
                sample_rate=ctx.sample_rate,
                frame_size=self.frame_size,
                residual=self.residual_config,
                residual_mix=self.residual_mix,
                residual_spectrum_override=residual_spectrum_override,
                skip_harmonic_mask=(
                    residual_spectrum_override is not None
                    and self.residual_config.harmonic_mask
                ),
            )
            residual_out = texture_out + remaining_out

            # Use the original harmonic frame for residual hole detection.
            # Output-side phase and gain changes must not affect subtraction.
            self.dynamics[ch].apply(
                self, ch, ctx, frame[:, ch], n, analysis_window, encoded.magnitude,
                candidates, voices, harmonic_shifted,
            )
            harmonic_out[:, ch] = harmonic_shifted
            texture_out_all[:, ch] = texture_out
            remaining_out_all[:, ch] = remaining_out
            residual_out_all[:, ch] = residual_out
            if collect_source_partition:
                harmonic_source_all[:, ch] = harmonic_input_est
                texture_source_all[:, ch] = texture_source
                remaining_source_all[:, ch] = remaining_source
            self.vocoder.update_analysis_state(encoded, ch)

        return PeakKernelFrameComponents(
            harmonic_output=harmonic_out,
            texture_output=texture_out_all,
            remaining_output=remaining_out_all,
            residual_output=residual_out_all,
            harmonic_source=harmonic_source_all,
            texture_source=texture_source_all,
            remaining_source=remaining_source_all,
        )

    def process_branches(
        self,
        frame: np.ndarray,
        ctx: FrameContext,
        *,
        pitch_ratio: float | None = None,
    ) -> tuple[np.ndarray, np.ndarray]:
        """Return the existing pre-window harmonic and residual output branches."""
        components = self.process_frame_components(frame, ctx, pitch_ratio=pitch_ratio)
        return components.harmonic_output, components.residual_output

    def __call__(self, frame: np.ndarray, ctx: FrameContext, *,
                 pitch_ratio: float | None = None) -> np.ndarray:
        harmonic_out, residual_out = self.process_branches(frame, ctx, pitch_ratio=pitch_ratio)
        combined = harmonic_out + residual_out
        out = np.zeros_like(frame, dtype=np.float32)
        for ch in range(ctx.channels):
            y = np.asarray(combined[:, ch], dtype=np.float64)
            if self.limit_frame_peak:
                y = _limit_frame_peak(y)
            out[:, ch] = y.astype(np.float32)
        return out


def _process_samples_peak_kernel_diagnostics(
    samples: np.ndarray,
    sample_rate: int,
    stft: STFTConfig,
    processor: IFSpectralPeakKernelResidualHybridProcessor,
    ratio_at: Callable[[FrameContext], float | None],
) -> PeakKernelDiagnosticSignals:
    """WOLA-synthesize the main output plus source-side and output-side stems."""
    if not bool(processor.texture.enabled):
        raise ValueError(
            "Peak-kernel source diagnostics require texture partitioning to be enabled."
        )
    samples = _normalize_samples(samples)
    num_input_samples, channels = samples.shape
    frame_starts = list(range(0, num_input_samples, stft.analysis_hop))
    if not frame_starts:
        frame_starts = [0]

    num_frames = len(frame_starts)
    full_output_len = (num_frames - 1) * stft.synthesis_hop + stft.frame_size
    output_accum = np.zeros((full_output_len, channels), dtype=np.float32)
    harmonic_output_accum = np.zeros_like(output_accum)
    texture_output_accum = np.zeros_like(output_accum)
    remaining_output_accum = np.zeros_like(output_accum)
    harmonic_source_accum = np.zeros_like(output_accum)
    texture_source_accum = np.zeros_like(output_accum)
    remaining_source_accum = np.zeros_like(output_accum)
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
        components = processor.process_frame_components(frame_ana, ctx, pitch_ratio=ratio_at(ctx))
        expected_shape = frame_in.shape
        component_frames = (
            components.harmonic_output,
            components.texture_output,
            components.remaining_output,
            components.residual_output,
            components.harmonic_source,
            components.texture_source,
            components.remaining_source,
        )
        if any(part.shape != expected_shape for part in component_frames):
            raise ValueError(
                "Peak-kernel diagnostic processor returned an unexpected frame shape."
            )

        harmonic_output_frame = components.harmonic_output.astype(
            np.float32,
            copy=True,
        )
        texture_output_frame = components.texture_output.astype(
            np.float32,
            copy=True,
        )
        remaining_output_frame = components.remaining_output.astype(
            np.float32,
            copy=True,
        )
        combined_frame = np.zeros_like(frame_in, dtype=np.float32)
        combined = components.harmonic_output + components.residual_output
        for ch in range(channels):
            y = np.asarray(combined[:, ch], dtype=np.float64)
            if processor.limit_frame_peak:
                peak = float(np.max(np.abs(y)))
                if peak > 0.98:
                    gain = 0.98 / peak
                    harmonic_output_frame[:, ch] *= gain
                    texture_output_frame[:, ch] *= gain
                    remaining_output_frame[:, ch] *= gain
                    y *= gain
            combined_frame[:, ch] = y.astype(np.float32)

        harmonic_source_frame = components.harmonic_source.astype(
            np.float32,
            copy=False,
        )
        texture_source_frame = components.texture_source.astype(
            np.float32,
            copy=False,
        )
        remaining_source_frame = components.remaining_source.astype(
            np.float32,
            copy=False,
        )
        synthesis_window = stft.synthesis_window_2d
        output_accum[synthesis_offset:synthesis_end] += (
            combined_frame * synthesis_window
        )
        harmonic_output_accum[synthesis_offset:synthesis_end] += (
            harmonic_output_frame * synthesis_window
        )
        texture_output_accum[synthesis_offset:synthesis_end] += (
            texture_output_frame * synthesis_window
        )
        remaining_output_accum[synthesis_offset:synthesis_end] += (
            remaining_output_frame * synthesis_window
        )
        harmonic_source_accum[synthesis_offset:synthesis_end] += (
            harmonic_source_frame * synthesis_window
        )
        texture_source_accum[synthesis_offset:synthesis_end] += (
            texture_source_frame * synthesis_window
        )
        remaining_source_accum[synthesis_offset:synthesis_end] += (
            remaining_source_frame * synthesis_window
        )
        window_sum[synthesis_offset:synthesis_end] += stft.ola_norm_window

    nz = window_sum > stft.ola_normalize_eps
    for accum in (
        output_accum,
        harmonic_output_accum,
        texture_output_accum,
        remaining_output_accum,
        harmonic_source_accum,
        texture_source_accum,
        remaining_source_accum,
    ):
        accum[nz, :] /= window_sum[nz, None]

    target_len = min(
        num_input_samples,
        full_output_len,
    )
    return PeakKernelDiagnosticSignals(
        output=output_accum[:target_len].astype(np.float32, copy=False),
        harmonic_output=harmonic_output_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
        texture_output=texture_output_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
        remaining_output=remaining_output_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
        harmonic_source=harmonic_source_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
        texture_source=texture_source_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
        remaining_source=remaining_source_accum[:target_len].astype(
            np.float32,
            copy=False,
        ),
    )


def make_processor(stft: STFTConfig, cents: float, **settings) -> IFSpectralPeakKernelResidualHybridProcessor:
    return IFSpectralPeakKernelResidualHybridProcessor(
        frame_size=stft.frame_size,
        analysis_hop=stft.analysis_hop,
        synthesis_hop=stft.synthesis_hop,
        cents=cents,
        **settings,
    )


def _normalize_samples(samples: np.ndarray) -> np.ndarray:
    samples = np.asarray(samples, dtype=np.float32)
    if samples.ndim == 1:
        samples = samples[:, None]
    if samples.ndim != 2:
        raise ValueError("samples must be 1-D or 2-D [num_samples, channels]")
    return samples


def _file_start_blend(stft: STFTConfig, length: int) -> np.ndarray:
    hop = stft.analysis_hop
    n = min(length, stft.frame_size - hop)
    window = stft.ola_norm_window
    if n <= 0 or window[0] != 0:
        return np.empty(0, np.float32)
    full = np.bincount(np.arange(len(window)) % hop, weights=window, minlength=hop)
    available = np.zeros(n)
    for start in range(0, n, hop):
        available[start:] += window[:n-start]
    ratio = available / np.maximum(full[np.arange(n) % hop], stft.ola_normalize_eps)
    weight = np.clip(1.0 - 64.0 * ratio, 0.0, 1.0)
    active = np.flatnonzero(weight)
    return weight[:active[-1]+1].astype(np.float32) if active.size else np.empty(0, np.float32)


def render(
    samples: np.ndarray,
    sample_rate: int,
    cents: float = 0.0,
    *,
    pitch_ratio: float | Callable[[float], float] | None = None,
    frame_size: int = 2048,
    analysis_hop: int = 512,
    analysis_window_type: str = "hann",
    synthesis_window_type: str | None = None,
    diagnostic_source_partition: bool = False,
    diagnostic_output_branches: bool = False,
    enable_gh: bool = True,
    limit_frame_peak: bool = False,
) -> np.ndarray | PeakKernelDiagnosticSignals:
    """Render fixed cents or a linear pitch ratio, optionally with branch signals.

    Ratio curves are pure functions of seconds at analysis centers. The short
    file-head preview can query the same time as the main stream.
    """
    if pitch_ratio is not None and cents != 0:
        raise ValueError("Choose cents or pitch_ratio")
    stft = STFTConfig(frame_size, analysis_hop, analysis_hop, analysis_window_type, synthesis_window_type)
    normalized = _normalize_samples(samples)
    processor = make_processor(
        stft, cents, enable_gh=enable_gh, limit_frame_peak=limit_frame_peak,
        harmonic_f0_max_hz=1000.0,
        enable_harmonic_texture_partition=True,
    )
    diagnostics = bool(diagnostic_source_partition or diagnostic_output_branches)
    blend = _file_start_blend(stft, len(normalized))

    def run(x, proc):
        def ratio_at(ctx: FrameContext) -> float | None:
            if not callable(pitch_ratio):
                return pitch_ratio
            center = ctx.analysis_offset - proc.input_prefix + frame_size // 2
            sample = max(0, min(center, len(normalized) - 1))
            return float(pitch_ratio(sample / sample_rate))

        def step(frame, ctx):
            if proc.preview and ctx.analysis_offset - proc.input_prefix >= len(blend):
                return np.zeros_like(frame)
            return proc(frame, ctx, pitch_ratio=ratio_at(ctx))

        if diagnostics:
            return _process_samples_peak_kernel_diagnostics(x, sample_rate, stft, proc, ratio_at)
        return process_samples(x, sample_rate, stft, step)

    if not blend.size:
        return run(normalized, processor)

    # Zero-extend only the ill-conditioned file head, without seeding the main tracks.
    hop = stft.analysis_hop
    prefix = ((stft.frame_size - 1) // hop) * hop
    needed = ((len(blend) - 1) // hop) * hop + stft.frame_size
    preview_processor = deepcopy(processor)
    preview_processor.input_prefix = prefix
    preview_processor.preview = True
    preview = run(np.pad(normalized[:needed], ((prefix, 0), (0, 0))), preview_processor)
    main = run(normalized, processor)

    def mix_head(signal, padded):
        head = signal[:len(blend)]
        head[:] = (1 - blend[:, None]) * head + blend[:, None] * padded[prefix:prefix+len(blend)]

    if diagnostics:
        for field in fields(main):
            mix_head(getattr(main, field.name), getattr(preview, field.name))
    else:
        mix_head(main, preview)
    return main
