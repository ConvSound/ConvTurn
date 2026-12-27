# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Run the source, target and displacement clock once per audio block."""

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view

from . import _carrier
from ._analysis import aliases, detect, finer_grid, prefer_fine, span
from ._bank import ORDERS, SourceBank, clean
from ._control import Displacement, NoteReader
from ._envelope import Envelope
from ._joint import vote
from ._period import loss_evidence
from ._pressure import Pressure
from ._signal import EXIT, SR, TAU, H, N, control, ramp, short_edge

_RELEASE = ramp(1.0 - np.arange(24) / 24.0)
EDGE = ramp(np.arange(H) / 24.0)
ENTRY = ramp(np.arange(H) / 20.0)
L = 40


def sustain(raw, threshold=0.002, transition=0.010):
    """Released if the real level has fallen far below the previous local scale."""
    p = np.max(abs(raw))
    if p < 1.0e-12:
        return np.zeros(H)
    left = abs(raw[-H - L + 1 :])
    a = np.pad(left, (H + L - 1 - len(left), L - 1), mode="edge")
    energetic = sliding_window_view(a, L).max(axis=-1)
    pre, post = energetic[:H], energetic[-H:].copy()
    # A single last sample cannot establish a release. The release detector
    # holds only the last forward observation, so a new attack can still enter.
    # Once all 13 samples are quiet, falling back to pre can reopen silence.
    # A new attack anywhere in the suffix still vetoes the latch.
    closed = post[-13] <= threshold * p
    post[-12:] = post[-13] if closed else pre[-12:]
    quiet = np.minimum(pre, post)
    return ramp((quiet / p - threshold) / transition)


class Processor:
    """One voice, with independent histories for analysis and pitch control."""

    def __init__(self, correction=None):
        self.correct = correction
        self.reader = NoteReader()
        self.bank = SourceBank()
        self.period = Pressure()
        self.clock = Displacement()
        self.carrier = _carrier.Carrier()
        self.envelope = Envelope()
        self.raw = self.history = self.active = self.hz = np.empty(0)
        self.frequency = np.zeros(H)
        self.live = self.in_shift = self.retained_grid = False
        self.travel = self.distance = 0.0
        self.link = self._tail = None
        self.gate = 1.0

    def _reset_voice(self):
        self.live = False
        self.bank.reset()
        self.hz = np.empty(0)
        self.clock.reset()
        self.period.expire()
        self.period.pressure = self.period.previous = None
        self.period.tail = 1.0
        self.link = self._tail = None
        self.travel = 0.0

    def _observe(self, x):
        self.raw = np.r_[self.raw, x][-N:]
        self.history = np.r_[self.history, short_edge(self.raw)][-N:]
        self.active = span(self.raw)
        obs, self.period_fit, self.repeat = detect(self.active, self.live)
        recent, self.retained_grid = self.retained_grid, False
        if obs is None:
            self.order_gcd = 1
            self.frequency = np.zeros(H)
            return False

        self.frequency, _, self.order_gcd = obs
        if self.period_fit is not None:
            result = vote(self.active, self.period_fit)
            if result is not None:
                new, spread = result
                confidence = 1.0 / (1.0 + (spread / 20.0) ** 2)
                self.period_fit = self.period_fit + confidence * (new - self.period_fit)
                self.frequency = self.period_fit[-H:].copy()

        # Recheck a sudden increase in spacing against earlier cycles.
        if self.live and not recent:
            multiple = finer_grid(self.hz, self.period_fit)
            if multiple and prefer_fine(self.active, self.period_fit, multiple):
                self.period_fit = self.period_fit / multiple
                self.frequency = self.frequency / multiple
                self.retained_grid = True
        return True

    def _rebind(self, a, b):
        """Carry only matching harmonic orders through a change of spacing."""
        if self.link is not None:
            k, phase = self.link
            target = (k // a) * b
            self.link = (target, phase) if k % a == 0 and target <= len(ORDERS) else None

        def mapped(c):
            if c is None:
                return None
            n = len(c) // max(a, b)
            out = np.zeros_like(c)
            out[b - 1 :: b][:n] = c[a - 1 :: a][:n]
            return out

        for state in (self.bank.a, self.bank.target, self.bank.freeze):
            state[:] = mapped(state)
        self.clock.rebind(a, b)
        self.hz = self.hz * (a / b)
        self.bank.trusted = 0.0
        self.period.end = mapped(self.period.end)
        self.period.last = mapped(self.period.last)
        self.period.expire()
        self.period.remap(a, b)
        self.carrier.remap(a, b)
        self.envelope.remap(mapped)

    def _estimate(self, hz, voiced):
        prior = self.carrier.amount if self.carrier.age == 0 and not self.live else 0.0
        self.period.prepare(self.hz, hz, self.period_fit, len(self.history), voiced, prior)
        self.period.observe(self.raw, hz, self.live, voiced)
        self.hz = np.r_[self.hz, hz][-N:]
        if len(self.hz) != len(self.history):
            self.hz = np.full(len(self.history), hz[0])
            self.hz[-H:] = hz
        x = clean(self.history, self.hz, revision=self.period.revision)
        self.orders, self.z, fallback = self.bank.estimate(x, hz)
        dest = self.period.estimate(
            x, self.hz, self.orders, hz, self.live, fallback, self.bank.last_event is not None
        )

        f = self.orders * hz.mean()
        dest = self.period.blend(dest, self.z, self.raw, self.hz[-H:], f, self.live)
        self.dest = self._support(dest, x, f)
        return x

    def _support(self, dest, x, f):
        # Only bridge the evidence gate. Never ramp the waveform across blocks.
        now, prev = loss_evidence(x, self.hz)
        core = (f > 1050.0) & (f < 3430.0)
        pred = 0.5 * np.sum(abs(dest[:, core]) ** 2, axis=1)
        ratio = (now + 1.0e-16) / (np.maximum(prev, 0.08 * pred) + 1.0e-16)
        gate = ramp((ratio - 0.001) / 0.04)
        if self.live:
            gate = gate * EDGE + (1.0 - EDGE) * self.gate
        self.gate = gate[-1]
        profile = ramp((f - 720.0) / 430.0) * ramp((3720.0 - f) / 650.0)
        return dest * (1.0 + (gate[:, None] - 1.0) * profile)

    def _rotate(self, x, hz):
        # Even an unshifted observation has already advanced the source model.
        changing = self.ratio != 1.0
        self.envelope.apply(hz, changing, self)
        self.period.pressure = self.dest
        theta = self.clock.angle(hz, self.ratio)
        active = self.in_shift
        self.in_shift |= bool(np.any(changing))
        if not self.in_shift:
            return x.copy()
        w = self.period.rotation(theta, self.orders, self.frequency.mean(), self.live)
        y = x + (self.dest * w - self.z).real.sum(axis=1)
        if not active:
            y = np.where(np.logical_or.accumulate(changing), y, x)
        return y

    def _peak_excursion(self, d):
        # Settle a new order estimate without smoothing the displacement clock.
        if d[0] > self.distance:
            d[: len(_RELEASE)] -= (d[0] - self.distance) * _RELEASE
        d[0] = self.distance
        return np.maximum.accumulate(d)

    def _shift(self, x, hz):
        # Different source and destination estimates must cancel at zero travel.
        # Use peak excursion: a reversal is not a new voice or a fresh bypass.
        if not self.live:
            self.distance = 0.0
        if self.distance >= 10.0 or not self.in_shift and np.all(self.ratio == 1.0):
            return self._rotate(x, hz)
        theta = self.clock.theta
        active = self.in_shift | np.logical_or.accumulate(self.ratio != 1.0)
        e = (self.z - self.dest).real.sum(1)
        y = self._rotate(x, hz)
        step = (TAU / SR) * hz * (self.ratio - 1.0)
        angle = theta + np.r_[0.0, np.cumsum(step[:-1])]
        speed = np.diff(e)
        omega = np.sqrt((speed @ speed) / max(e @ e, 1.0e-24))
        order = np.maximum(1.0, omega * (SR / TAU) / hz)
        d = abs((angle + np.pi) % TAU - np.pi) * order
        peak = self._peak_excursion(d)
        self.distance = min(10.0, float(peak[-1]))
        return y + active * np.exp(-0.5 * peak**2) * e

    def _render(self, x, hz, signal):
        # Cache before transfer: future controls must not color a power window.
        uncolored = self.dest.copy()
        weight = ramp((self.distance - 1.0) / 2.0) if self.live and self.in_shift else 0.0
        y = self._shift(x, hz)
        keep = self.period.support(signal, self.hz, uncolored, weight)
        if np.all(keep == 1.0):
            return y
        return y + (keep - 1.0) * (self.dest * self.period.w).real.sum(1)

    def _synthesize(self, x, voiced):
        if not self.live and not voiced:
            return x.copy()
        hz = self.frequency if voiced else np.full(H, self.hz[-1])
        if self.live and voiced:
            pair = aliases(self.hz[-1], hz[0])
            if pair is not None:
                self._rebind(*pair)
        elif voiced:
            self.bank.prime(self.history, len(self.active), hz)

        signal = self._estimate(hz, voiced)
        y = self._render(x, hz, signal)
        if not self.live:
            y = x + ENTRY * (y - x)
        if not voiced:
            y = x + EXIT * (y - x)
            self._reset_voice()
        self.live = voiced
        return y

    def _engage(self):
        # A missing Auto note commands unity. For a moving control use only
        # elapsed travel, reaching full weight at one sample of displacement.
        return ramp(np.r_[0.0, np.cumsum(abs(self.ratio - 1.0))])

    def _bridge(self, x, voiced):
        c = self.carrier
        if c.active:
            if not voiced or (
                c.age == 0 and not _carrier.returns(x, c.frequency, self.frequency[0])
            ):
                tail = c.release()
                return self._synthesize(x, voiced) + tail
            y = self._synthesize(x, voiced)
            rotated = self.dest * self.period.w if self.in_shift else self.dest
            return c.advance(x, y, self.frequency[-1], self.orders, rotated)

        if (
            self.live
            and not voiced
            and self.in_shift
            and _carrier.supported(self.active, self.hz[-1])
        ):
            phase, f = self.clock.theta, self.hz[-1]
            y = self._synthesize(x, voiced)
            return c.start(
                x,
                y,
                phase,
                f,
                self.ratio,
                self.orders,
                self.period.w,
                self.dest,
                self.z,
                self._engage(),
            )

        return self._synthesize(x, voiced)

    def _handoff(self):
        old, self.link = self.link, None
        if self.repeat >= 0.55:
            return
        pair = _carrier.correspondence(self.active, self.hz[-H:].mean(), self.frequency.mean())
        if pair is None:
            return
        a, b = pair
        # At the boundary b*theta + bias' must equal a*theta + bias.
        prior = old[1] if old is not None and old[0] == a else 1.0
        phase = prior * np.exp(1j * (a - b) * self.clock.theta)
        self.link = b, phase / abs(phase)

    def _produce(self, x, voiced):
        join = False
        if self.live and voiced and self.in_shift:
            a, b = self.hz[-1], self.frequency[0]
            if aliases(a, b) is not None:
                join = self.carrier.age >= 2 * H
            elif not self.carrier.active and max(a / b, b / a) > 1.2:
                join = True
                self._handoff()
        amount = ramp(self.travel) if join else 0.0
        y = self._bridge(x, voiced)
        if join:
            delta = _carrier.join_delta(self._tail, y[:2] - x[:2])
            y[: len(delta)] += amount * delta
        if self.live:
            self._tail = y[-25:] - x[-25:]

        if self.live and self.travel < 1.0:
            # This block's motion can only enable the *next* boundary.
            self.travel = min(1.0, self.travel + float(np.sum(abs(self.ratio - 1.0))))
        return y

    def process(self, x, ratio, bypass):
        live = self._observe(x)
        support = sustain(self.raw)
        voiced = bool(live and support.any())
        if self.correct is not None:
            note = self.reader.read(voiced, self.frequency, self.period_fit, self.order_gcd)
            ratio = control(2.0 ** (self.correct.update(note) / 1200.0))
        self.ratio = ratio
        if support.any():
            y = self._produce(x, voiced)
            out = x + support * (y - x)
        else:
            out = x.copy()
        if support[-L:].max() == 0.0:
            self._reset_voice()
            self.carrier.clear()
        if not self.live:
            self.in_shift = False
        if bypass or (self.correct is not None and not self.correct.strength):
            return x.copy()
        return out
