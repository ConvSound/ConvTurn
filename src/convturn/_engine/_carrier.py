# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""A short output-only displacement for a measured, nearly isolated carrier."""

from functools import lru_cache

import numpy as np

from ._analysis import candidates, confirm
from ._bank import ORDERS
from ._signal import EXIT, SR, TAU, H, N, ramp

_T = np.arange(H)
_FADE = 1.0 - ramp(_T / 24.0)
_TILT = _T * np.exp(-np.maximum(0.0, _T - 1.0) / 3.0)
_SPAN = 12 * H
_TRAVEL = 9 * H
_SINGLE_HZ = np.arange(55.0, 1401.0, SR / (6 * H))
_RISE = (_T + 0.5) / H


@lru_cache(maxsize=2)
def _singles(rising=False):
    # An unrelated single tone is not support for the earlier carrier.
    p = (TAU / SR) * np.outer(_SINGLE_HZ, _T if rising else _T[: H // 2])
    design = np.stack([np.cos(p), np.sin(p)], axis=-1)
    if rising:
        design *= _RISE[:, None]
    return np.linalg.qr(design)[0].transpose(0, 2, 1)


def _compatible(x, f, tolerance):
    """Can the old family explain this block without losing to a new one?"""
    rates = np.arange(65, 156) / 100.0
    phase = np.multiply.outer(rates[:, None] * (_T * TAU * f / SR), np.arange(1.0, 5.0))
    basis = np.concatenate([np.cos(phase), np.sin(phase)], axis=2)
    left = basis.swapaxes(1, 2)
    coef = np.linalg.solve(left @ basis + 0.025 * H * np.eye(8), left @ x[:, None])
    error = np.sum((x - (basis @ coef)[:, :, 0]) ** 2, axis=1) / (x @ x + 1.0e-16)
    near = error[(rates >= 0.85) & (rates <= 1.15)].min()
    return near < tolerance and near <= 1.25 * error.min()


def supported(x, old):
    if len(x) < 5 * H or old * H < SR:
        return False
    proposal = candidates(x)
    if proposal is None:
        return False
    f, quality, gcd = proposal
    if max(f / old, old / f) > 1.07 or quality < 0.70 or gcd != 1:
        return False
    if confirm(x, np.full(len(x), f)) < 0.62:
        return False
    wave = np.exp((-1j * TAU / SR) * f * np.arange(-2 * H, 0))
    a, b = (x[-2 * H :] * wave).reshape(2, H).sum(1) * (2.0 / H)
    mass = abs(b) ** 2 / (2.0 * np.mean(x[-H:] ** 2) + 1.0e-16)
    if mass < 0.12 or abs(np.angle(b * a.conj())) > 1.35 or abs(b) < 0.25 * (abs(a) + 1.0e-12):
        return False
    t = np.arange(4 * H) * f * (TAU / SR)
    mat = np.column_stack((np.cos(t), np.sin(t)))
    prior = x[-5 * H : -H]
    delta = prior - mat @ np.linalg.lstsq(mat, prior, rcond=None)[0]
    if delta @ delta >= 0.1 * (prior @ prior + 1.0e-16):
        return False
    tail = x[-H // 2 :]
    score = np.max(np.sum((_singles() @ tail) ** 2, axis=1))
    return score < 0.90 * (tail @ tail + 1.0e-16) and _compatible(x[-H:], f, 0.10)


def returns(x, f, now):
    if abs(now / f - 1.0) > 0.15:
        return False
    fundamental = x @ np.exp(-1j * f * (TAU / SR) * _T)
    return abs(fundamental) ** 2 >= 0.06 * H * (x @ x + 1.0e-16) and _compatible(x, f, 0.25)


class Carrier:
    def __init__(self):
        self.offset = np.zeros(len(ORDERS))
        self.clear()

    def clear(self):
        self.age = _SPAN
        self.offset.fill(0.0)
        self.travel = self.frequency = self.amount = 0.0
        self.extra = 0.0
        self.left = None

    @property
    def active(self):
        return self.age < _SPAN

    def remap(self, a, b):
        if self.active:
            n = len(self.offset) // max(a, b)
            saved = self.offset[a - 1 :: a][:n].copy()
            self.offset.fill(0.0)
            self.offset[b - 1 :: b][:n] = saved
            self.travel *= a / b

    def release(self):
        tail = _FADE * self.extra
        self.clear()
        return tail

    def start(self, x, y, phase, f, ratio, orders, rotation, dest, source, weight):
        self.amount = weight[-1]
        if not self.amount:
            return y
        self.age = 0
        self.offset.fill(0.0)
        self.offset[0] = np.angle(np.exp(1j * phase))
        self.frequency = f
        # Only available to the next callback. Newly arriving upper orders
        # did not exist when the first order accumulated the old offset.
        self.travel = f * (TAU / SR) * np.sum(ratio - 1.0)
        shifted = rotation.copy()
        shifted[:, 1:] *= np.exp(-1j * phase * orders[1:])
        out = y + weight[:-1] * (1.0 - EXIT) * (dest * shifted - source).real.sum(1)
        self.left = out[-2:] - x[-2:]
        self.extra = out[-1] - y[-1]
        return out

    def advance(self, x, y, f, orders, rotated):
        t = self.age + _T
        angle = ramp(1.0 - t / _SPAN)[:, None] * self.offset[: len(orders)]
        angle += self.travel * np.outer(ramp(1.0 - t / _TRAVEL), orders)
        out = y + self.amount * (rotated * np.expm1(1j * angle)).real.sum(1)
        if self.age < 2 * H:
            # Only the added pressure is joined. The slope term (which uses
            # control at sample one) has exactly zero weight at sample zero.
            d = self.left[1] - self.left[0]
            q = out[:2] - x[:2]
            gap = self.left[1] + d - q[0]
            out += self.amount * _FADE * (gap + _TILT * (d - (q[1] - q[0])))
        self.left = out[-2:] - x[-2:]
        self.extra = out[-1] - y[-1]
        self.frequency = f
        self.age += H
        return out


_PAST = np.arange(-2 * H, 0)
_JOIN = np.arange(32)
_JOIN_TILT = _JOIN * np.exp(-np.maximum(0.0, _JOIN - 1.0) / 1.5)


def _newcomer(x, f, old):
    # First a full replacement in the tail, then an overlapping entrant.
    # The linear fade is only a competing explanation, never output audio.
    tail = x[-H // 2 :]
    score = np.sum((_singles() @ tail) ** 2, axis=1)
    i = score.argmax()
    if score[i] > 0.9 * (tail @ tail + 1.0e-16) and abs(_SINGLE_HZ[i] / f - 1.0) > 0.15:
        return True
    residual = x - (1.0 - _RISE) * old
    score = np.sum((_singles(rising=True) @ residual) ** 2, axis=1)
    i = score.argmax()
    loss = residual @ residual - score[i]
    return loss < 0.1 * (x @ x + 1.0e-16) and abs(_SINGLE_HZ[i] / f - 1.0) > 0.15


def correspondence(x, before, after):
    """Test the dominant observed carrier across two blocks at the same epoch."""
    if len(x) < 3 * H:
        return None
    spectrum = np.fft.rfft(x * np.hanning(len(x)), 4 * N)
    f = abs(spectrum).argmax() * SR / (4 * N)
    if not SR / H <= f <= 1250.0:
        return None
    a, b = round(f / before), round(f / after)
    if min(a, b) < 1 or a == b:
        return None

    blocks = x[-2 * H :].reshape(2, H)
    phase = ((TAU * f / SR) * _PAST).reshape(2, H)
    basis = np.stack([np.cos(phase), -np.sin(phase)], axis=-1)
    left = basis.transpose(0, 2, 1)
    fit = np.linalg.solve(left @ basis, left @ blocks[:, :, None])
    mass = ((basis @ fit) ** 2).sum((1, 2)) / ((blocks * blocks).sum(1) + 1.0e-16)
    u, v = fit[:, :, 0] @ [1.0, 1j]
    if min(mass) < 0.12 or min(abs(u), abs(v)) < 0.25 * (max(abs(u), abs(v)) + 1.0e-14):
        return None
    if abs(np.angle(v * u.conj())) > 1.35:
        return None
    if _newcomer(blocks[1], f, basis[1] @ fit[0, :, 0]):
        return None
    return a, b


def _meet(past, now):
    """Join only y-x. Control at sample one cannot influence sample zero."""
    slope = past[-1] - past[-2]
    gap = past[-1] + slope - now[0]
    speed = np.sqrt(np.mean(np.diff(past) ** 2))
    width = np.clip(0.5 * np.pi * abs(gap) / (speed + 1.0e-13), 6.0, len(_JOIN))
    return (1.0 - ramp(_JOIN / width)) * (gap + _JOIN_TILT * (slope - (now[1] - now[0])))


def join_delta(tail, now):
    # Leave smooth curvature alone. Only the first sample can gate the join.
    add = _meet(tail, now)
    scale = np.sqrt(np.mean(np.diff(tail, 2) ** 2)) + 1.0e-14
    return ramp((abs(add[0]) / scale - 2.0) / 2.0) * add
