// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "continuity.hpp"
#include <numeric>
namespace convturn {
void Clock::finish(double angle) noexcept {
    constexpr std::int64_t modulus = 184884258895036416LL; // 12^16
    double rem = std::fmod(angle, TAU);
    auto count = std::int64_t(std::nearbyint((angle - rem) / TAU));
    if (rem < 0) {
        rem += TAU;
        count--;
    }
    phase = rem;
    turns = (turns + count) % modulus;
    if (turns < -modulus / 2) turns += modulus;
    if (turns >= modulus / 2) turns -= modulus;
}
void Clock::bind(int a, int b) noexcept {
    auto whole = turns * a;
    turns = whole / b;
    auto part = whole % b;
    if (part < 0) {
        part += b;
        turns--;
    }
    finish(phase * (double(a) / b) + TAU * (double(part) / b));
}
void Clock::tick(Frame& f) noexcept {
    double sum = 0;
    for (int i = 0; i < H; i++) {
        f.theta[i] = phase + sum;
        sum += (TAU / SR) * f.hz[i] * (f.ratio[i] - 1.);
    }
    finish(phase + sum);
}
namespace {
inline double sq(double x) {
    return x * x;
}
inline double energy(const double* x, int n = H) {
    return std::inner_product(x, x + n, x, 0.);
}
struct Fit {
    double explained, freq;
    C coefficient;
};
// Project on a two-column sinusoidal design using the 2x2 normal equations.
Fit fit(const double* x, int n, double freq, int start, bool rising = false) {
    double aa = 0, ab = 0, bb = 0, ax = 0, bx = 0;
    C w = cis(TAU / SR * freq * start), step = cis(TAU / SR * freq);
    for (int i = 0; i < n; i++, w *= step) {
        double weight = rising ? (i + .5) / H : 1.;
        double a = w.real() * weight, b = -w.imag() * weight;
        aa += a * a;
        ab += a * b;
        bb += b * b;
        ax += a * x[i];
        bx += b * x[i];
    }
    double det = aa * bb - ab * ab;
    C c((ax * bb - bx * ab) / det, (bx * aa - ax * ab) / det);
    return {ax * c.real() + bx * c.imag(), freq, c};
}
Fit single(const double* x, bool rising = false) {
    Fit best{-1, 0, {}};
    for (double f = 55; f <= 1400; f += SR / (6 * H)) {
        auto m = fit(x, rising ? H : H / 2, f, 0, rising);
        if (m.explained > best.explained) best = m;
    }
    return best;
}
bool compatible(const double* x, double f, double tolerance) {
    double best = 1e6, near = 1e6, mass = energy(x);
    for (int q = 65; q <= 155; q++) {
        double gram[8][8]{}, rhs[8]{}, coef[8]{};
        C step = cis(q * .01 * TAU * f / SR), w = 1.;
        for (int t = 0; t < H; t++, w *= step) {
            double a[8];
            C v = w;
            for (int j = 0; j < 4; j++, v *= w) {
                a[j] = v.real();
                a[j + 4] = v.imag();
            }
            for (int i = 0; i < 8; i++) {
                rhs[i] += a[i] * x[t];
                for (int j = 0; j < 8; j++)
                    gram[i][j] += a[i] * a[j];
            }
        }
        // Ridge regression, with residual computed from the same moments.
        double saved = 0;
        for (int i = 0; i < 8; i++)
            gram[i][i] += .025 * H;
        for (int i = 0; i < 8; i++) {
            for (int j = 0; j < i; j++) {
                for (int k = 0; k < j; k++)
                    gram[i][j] -= gram[i][k] * gram[j][k];
                gram[i][j] /= gram[j][j];
                gram[i][i] -= sq(gram[i][j]);
            }
            gram[i][i] = std::sqrt(gram[i][i]);
            double a = rhs[i];
            for (int j = 0; j < i; j++)
                a -= gram[i][j] * coef[j];
            coef[i] = a / gram[i][i];
        }
        for (int i = 7; i >= 0; i--) {
            for (int j = i + 1; j < 8; j++)
                coef[i] -= gram[j][i] * coef[j];
            coef[i] /= gram[i][i];
            saved += coef[i] * (rhs[i] + .025 * H * coef[i]);
        }
        double error = (mass - saved) / (mass + 1.e-16);
        best = std::min(best, error);
        if (q >= 85 && q <= 115) near = std::min(near, error);
    }
    return near < tolerance && near <= 1.25 * best;
}
bool newcomer(const double* x, double f, C old) {
    auto tail = single(x + H / 2);
    if (tail.explained > .9 * (energy(x + H / 2, H / 2) + 1.e-16) && std::abs(tail.freq / f - 1.) > .15)
        return true;
    double residual[H];
    for (int i = 0; i < H; i++)
        residual[i] = x[i] - (1 - (i + .5) / H) * (cis(TAU * f / SR * (i - H)) * old).real();
    auto rise = single(residual, true);
    return energy(residual) - rise.explained < .1 * (energy(x) + 1.e-16) &&
           std::abs(rise.freq / f - 1) > .15;
}
} // namespace
bool Carrier::supported(const Frame& f, Front& front, double old) const noexcept {
    double freq = front.carrierProposal(f, old);
    if (!freq) return false;
    const double* x = f.raw + f.m - H;
    C a = 0, b = 0;
    for (int i = 0; i < H; i++) {
        a += x[i - H] * cis(-TAU / SR * freq * (i - 2 * H));
        b += x[i] * cis(-TAU / SR * freq * (i - H));
    }
    a *= 2. / H;
    b *= 2. / H;
    if (std::norm(b) < .12 * (2. * energy(x) / H + 1.e-16) ||
        std::abs(std::arg(b * std::conj(a))) > 1.35 || std::abs(b) < .25 * (std::abs(a) + 1.e-12))
        return false;
    double mass = energy(x - 4 * H, 4 * H);
    if (mass - fit(x - 4 * H, 4 * H, freq, 0).explained >= .1 * (mass + 1.e-16)) return false;
    return single(x + H / 2).explained < .9 * (energy(x + H / 2, H / 2) + 1.e-16) &&
           compatible(x, freq, .10);
}
bool Carrier::returns(const double* x, double now) const noexcept {
    if (std::abs(now / frequency - 1.) > .15) return false;
    C z = 0;
    for (int i = 0; i < H; i++)
        z += x[i] * cis(-TAU / SR * frequency * i);
    return std::norm(z) >= .06 * H * (energy(x) + 1.e-16) && compatible(x, frequency, .25);
}
void Carrier::bind(int a, int b) noexcept {
    if (active()) {
        remap(offset, a, b);
        travel *= double(a) / b;
    }
}
void Carrier::start(const Frame& f, const double* x, double* y, double phase, double freq) noexcept {
    double motion = 0, delta = 0;
    C adjust[K];
    adjust[0] = 1.;
    for (int j = 1; j < f.n; j++)
        adjust[j] = cis(-phase * (j + 1));
    for (int i = 0; i < H; i++) {
        double add = 0;
        for (int j = 0; j < f.n; j++)
            add += (f.dest[i][j] * (f.w[i][j] * adjust[j]) - f.z[i][j]).real();
        extra = ramp(motion) * ramp(i / 96.) * add;
        y[i] += extra;
        motion += std::abs(f.ratio[i] - 1);
        delta += f.ratio[i] - 1;
    }
    amount = ramp(motion);
    if (!amount) return;
    age = 0;
    std::fill_n(offset, K, 0.);
    offset[0] = std::arg(cis(phase));
    frequency = freq;
    travel = freq * (TAU / SR) * delta;
    left[0] = y[H - 2] - x[H - 2];
    left[1] = y[H - 1] - x[H - 1];
}
void Carrier::advance(const Frame& f, const double* x, double* y, bool shifted) noexcept {
    for (int i = 0; i < H; i++) {
        double fade = ramp(1. - double(age + i) / span),
               delta = travel * ramp(1. - double(age + i) / (9 * H));
        double add = 0;
        for (int j = 0; j < f.n; j++) {
            C rotated = shifted ? f.dest[i][j] * f.w[i][j] : f.dest[i][j];
            add += (rotated * (cis(fade * offset[j] + delta * (j + 1)) - 1.)).real();
        }
        extra = amount * add;
        y[i] += extra;
    }
    if (age < 2 * H) {
        double d = left[1] - left[0], gap = left[1] + d - (y[0] - x[0]),
               s = d - ((y[1] - x[1]) - (y[0] - x[0]));
        for (int i = 0; i < 24; i++)
            y[i] += amount * (1 - ramp(i / 24.)) * (gap + i * std::exp(-std::max(0, i - 1) / 3.) * s);
    }
    left[0] = y[H - 2] - x[H - 2];
    left[1] = y[H - 1] - x[H - 1];
    frequency = f.frequency[H - 1];
    age += H;
}
void Link::bind(int a, int b) noexcept {
    if (order) {
        int j = order / a * b;
        order = order % a == 0 && j <= K ? j : 0;
    }
}
void Link::handoff(const Frame& f, double peak, double theta) noexcept {
    int old = order;
    order = 0;
    if (f.repeat >= .55 || f.active < 3 * H || peak < SR / H || peak > 1250) return;
    int a = int(std::nearbyint(peak / mean(f.path + f.oldLen - H))),
        b = int(std::nearbyint(peak / mean(f.frequency)));
    if (a == b || std::min(a, b) < 1) return;
    const double* x = f.raw + f.m - H;
    auto u = fit(x - H, H, peak, -2 * H), v = fit(x, H, peak, -H);
    if (u.explained < .12 * (energy(x - H) + 1.e-16) || v.explained < .12 * (energy(x) + 1.e-16)) return;
    double p = std::abs(u.coefficient), q = std::abs(v.coefficient);
    if (std::min(p, q) < .25 * (std::max(p, q) + 1.e-14)) return;
    if (std::abs(std::arg(v.coefficient * std::conj(u.coefficient))) > 1.35 ||
        newcomer(x, peak, u.coefficient))
        return;
    phase = (old == a ? phase : C(1)) * cis((a - b) * theta);
    phase /= std::abs(phase);
    order = b;
}
void Link::meet(const double* x, double* y) const noexcept {
    double slope = tail[24] - tail[23], gap = tail[24] + slope - (y[0] - x[0]), speed = 0, curve = 0;
    for (int i = 1; i < 25; i++) {
        speed += sq(tail[i] - tail[i - 1]);
        if (i >= 2) curve += sq(tail[i] - 2 * tail[i - 1] + tail[i - 2]);
    }
    double width = std::clamp(.25 * TAU * std::abs(gap) / (std::sqrt(speed / 24) + 1.e-13), 6., 32.);
    double amount = ramp(travel) * ramp((std::abs(gap) / (std::sqrt(curve / 23) + 1.e-14) - 2.) / 2.);
    double change = slope - ((y[1] - x[1]) - (y[0] - x[0]));
    for (int i = 0; i < 32; i++)
        y[i] +=
            amount * (1. - ramp(i / width)) * (gap + i * std::exp(-std::max(0, i - 1) / 1.5) * change);
}
} // namespace convturn
