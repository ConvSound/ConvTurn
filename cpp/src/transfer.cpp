// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "transfer.hpp"
#include <numeric>
#include <Accelerate/Accelerate.h>
namespace convturn {
namespace {
constexpr double db = std::numbers::ln10 / 20., limit = 12. * db;
constexpr int U = 252, M = 78; // 13.8 and 4.2 kHz at 55 Hz; allow one spare column
inline double sq(double x) {
    return x * x;
}
inline double clip(double x, double a) {
    return std::clamp(x, -a, a);
}
inline double linear(const double* v, int n, double x) {
    if (x <= 0) return v[0];
    if (x >= n - 1) return v[n - 1];
    int i = int(x);
    return v[i] + (v[i + 1] - v[i]) * (x - i);
}
struct Gaussian {
    int radius;
    double kernel[48], taps[97];
    explicit Gaussian(double sd) : radius(int(sd * 4 + .5)) {
        double total = 0;
        for (int i = 0; i <= radius; ++i) {
            kernel[i] = std::exp(-.5 * sq(i / sd));
            total += (i ? 2 : 1) * kernel[i];
        }
        for (int i = 0; i <= radius; ++i)
            kernel[i] /= total;
        for (int i = 0; i <= 2 * radius; i++)
            taps[i] = kernel[std::abs(i - radius)];
    }
    void smooth(const double* x, double* y, int n) const {
        double t[U + 96];
        double* p = t + radius;
        std::fill_n(t, radius, x[0]);
        std::copy_n(x, n, p);
        std::fill_n(p + n, radius, x[n - 1]);
        vDSP_convD(t, 1, taps + 2 * radius, -1, y, 1, n, 2 * radius + 1);
    }
};
// Low-band power matching uses a symmetric Toeplitz Gram matrix. Beyond 16 orders
// the omitted overlap is <1e-55 even at the smallest supported ratio.
struct Mid {
    int n;
    double pad[M + 28]{}, v[M], band[M], scale[M];
    void init(const Frame& f, const double* power, int count, double freq) {
        n = count;
        for (int j = 0; j < n; j++) {
            pad[14 + j] = power[j];
            v[j] = std::log((j + 1) * std::sqrt(std::max(1.e-20, power[j])));
            band[j] = ramp(((j + 1) * freq - 700) / 300) * ramp((2950 - (j + 1) * freq) / 180);
            double adj = std::max(power[j ? j - 1 : n - 1], power[(j + 1) % n]);
            scale[j] =
                f.freeze[j] ? 0 : band[j] * ramp((adj / std::max(1.e-16, power[j]) - .002) / .025);
        }
    }
    void gains(double r, double* out) const {
        const double* p = pad + 14;
        double gram[33], rhs[M], q[M + 32]{}, next[M];
        double* a = q + 16;
        gram[16] = 1.;
        for (int k = 1; k <= 16; k++)
            gram[16 + k] = gram[16 - k] = std::exp(-sq(r * k / 1.2));
        for (int j = 0; j < n; ++j) {
            double x = r * (j + 1) - 1, d = std::clamp(x, 0., double(n - 1)) - j;
            double change;
            if (j > 0 && j + 1 < n && std::abs(d) < 1) {
                double lo = v[j - 1] - v[j], hi = v[j + 1] - v[j];
                change = .5 * d * (hi - lo + d * (hi + lo));
            } else
                change = linear(v, n, x) - v[j];
            a[j] = p[j] * std::exp(2 * band[j] * clip(change, 6 * db));
            // exp(-(u-k)^2/w^2) = G(u) G(k) exp(2u/w^2)^k.
            // The small fractional shift is shared by all neighboring orders.
            constexpr double G[] = {1.0,
                                    0.49935178859927615,
                                    0.06217652402211629,
                                    0.0019304541362277093,
                                    1.4945338524781425e-05,
                                    2.885129057248758e-08,
                                    1.3887943864964021e-11,
                                    1.666955013885207e-15,
                                    4.989109392794983e-20,
                                    3.7233631217505106e-25,
                                    6.928847118330096e-31,
                                    3.215139229593738e-37,
                                    3.720075976020836e-44,
                                    1.0732899293590596e-51,
                                    7.721390531917498e-60};
            int base = int(x + .5);
            double u = x - base;
            double pos = std::exp(2 * u / 1.44), neg = 1 / pos, right = 0, left = 0;
            const double* pt = p + std::min(base, n - 1);
            if (base >= n) {
                double c = 0;
                for (int k = std::max(0, base - 14); k < n; k++)
                    c += p[k] * std::exp(-sq((x - k) / 1.2));
                rhs[j] = c + 1.e-18;
            } else {
                for (int k = 14; k >= 1; k--) {
                    left = left * neg + G[k] * pt[-k];
                    right = right * pos + G[k] * pt[k];
                }
                rhs[j] = (pt[0] + left * neg + right * pos) * std::exp(-sq(u / 1.2)) + 1.e-18;
            }
        }
        for (int pass = 0; pass < 4; ++pass) {
            vDSP_convD(q, 1, gram + 32, -1, next, 1, n, 33);
            for (int j = 0; j < n; j++)
                a[j] *= rhs[j] / (next[j] + 1.e-18);
        }
        for (int j = 0; j < n; j++)
            next[j] = (a[j] + 1.e-18) / (p[j] + 1.e-18);
        vvlog(a, next, &n);
        for (int j = 0; j < n; j++)
            next[j] = scale[j] * clip(.5 * a[j], 6 * db);
        vvexpm1(out, next, &n);
    }
};
struct Upper {
    int n, lo = 0, hi = 0;
    Gaussian narrow{.85}, wide{1.65}, envelope;
    double total, amount, balance;
    double band[U], strength[U], mass[U], amp[U], before[U], broad[U];
    C pairs[U], moment;
    bool active = false, sparse = false;
    explicit Upper(double freq) : envelope(std::max(.8, 165. / freq)) {}
    void init(const Frame& f, Transfer& state, const double* p, int count, double freq, bool changing) {
        n = count;
        double sum = std::accumulate(p, p + n, 0.);
        double local[U], coverage[U], profile[U], old[U];
        double width = std::max(1., 350. / freq);
        Gaussian smooth(width);
        smooth.smooth(p, local, n);
        for (int j = 0; j < n; j++) {
            double peak = *std::max_element(p + std::max(0, j - 6), p + std::min(j + 7, n));
            coverage[j] = ramp((p[j] / (peak + 1.e-6 * sum + 1.e-20) - .0001) / .0024);
            profile[j] = p[j] / (sum + 1.e-18);
        }
        bool borrow = f.live && !f.restart && state.previousN;
        for (int j = 0; j < n; j++) {
            double hz = (j + 1) * freq;
            double b = ramp((hz - 3150) / 400) * ramp((11000 - hz) / 1000);
            double adj = std::max(j ? p[j - 1] : 0., j + 1 < n ? p[j + 1] : 0.);
            double pow = local[j] * std::sqrt(TAU) * width;
            double level = 10 * std::log10((pow + 1.e-25) / (sum + 1.e-18));
            double count11 =
                std::accumulate(coverage + std::max(0, j - 5), coverage + std::min(j + 6, n), 0.);
            band[j] = b * ramp((adj / std::max(p[j], 1.e-16) - .002) / .025) * ramp((level + 60) / 18) *
                      ramp((count11 - 3) / 3);
            strength[j] = f.freeze[j] ? 0 : ramp((level + 52) / 10);
            active |= band[j] * strength[j] != 0;
            if (borrow)
                old[j] = hz > state.previousN * state.previousF
                             ? 0
                             : linear(state.previous, state.previousN, hz / state.previousF - 1);
        }
        // Retain only this block's raw normalized power on the physical axis.
        std::copy_n(profile, n, state.previous);
        state.previousF = freq;
        state.previousN = n;
        if (!changing || !active) {
            active = false;
            return;
        }
        // Outside the exact nonzero support all gains and pair gradients
        // vanish. Keep the full grid for interpolation and for .15/n.
        hi = n;
        while (lo < hi && band[lo] == 0)
            ++lo;
        while (hi > lo && band[hi - 1] == 0)
            --hi;
        double variance = 0;
        total = 0;
        double norm2 = 0;
        C means[U]{}, correlation[U]{};
        double acc = 0;
        for (int i = 0; i < H; i++) {
            double angle = -acc * TAU / SR;
            C a = cis(angle), w = cis(angle * (lo + 1));
            acc += f.hz[i];
            for (int j = lo; j < hi; j++) {
                means[j] += f.dest[i][j] * w;
                if (j > lo) correlation[j] += f.dest[i][j] * std::conj(f.dest[i][j - 1]) * a;
                w *= a;
            }
        }
        for (int j = 0; j < n; j++) {
            variance += band[j] * (p[j] - std::norm(means[j] / double(H)));
            mass[j] = p[j] * band[j];
            total += mass[j];
            norm2 += sq(mass[j]);
        }
        balance = ramp((sq(total) / (norm2 + 1.e-30) - 2) / 6);
        total += 1.e-20;
        amount = ramp((variance / total - .003) / .045);
        state.fluctuation = amount;
        if (amount > 0) {
            moment = 0;
            pairs[0] = 0;
            for (int j = 1; j < n; j++) {
                pairs[j] = correlation[j] * (std::sqrt(band[j] * band[j - 1]) / total / H);
                moment += pairs[j];
            }
            if (borrow) {
                double agree = 0, prior[U];
                for (int j = 0; j < n; j++)
                    agree += std::sqrt(profile[j] * old[j]);
                agree = ramp((agree - .60) / .25);
                smooth.smooth(profile, local, n);
                smooth.smooth(old, prior, n);
                for (int j = 0; j < n; j++) {
                    double diff = 10. * std::log10((local[j] + 1.e-18) / (prior[j] + 1.e-18));
                    profile[j] +=
                        .75 * amount * agree * ramp((12 - std::abs(diff)) / 8) * (old[j] - profile[j]);
                }
            }
        }
        int indices[U], used = 0;
        for (int j = 0; j < n; j++) {
            if (coverage[j] > .5) indices[used++] = j;
            local[j] = std::sqrt(profile[j] * (sum + 1.e-18)) * (j + 1);
        }
        if (used < 4) {
            sparse = true;
            return;
        }
        int hi = 0;
        for (int j = 0; j < n; j++) {
            while (hi < used - 1 && indices[hi] < j)
                hi++;
            int a = indices[std::max(0, hi - 1)], b = indices[hi];
            double estimate = a == b || j > b
                                  ? local[b]
                                  : local[a] + (local[b] - local[a]) * ((j - a) / double(b - a));
            amp[j] = coverage[j] * local[j] + (1 - coverage[j]) * estimate;
        }
        envelope.smooth(amp, before, n);
        for (int j = 0; j < n; j++) {
            local[j] = std::log(std::max(amp[j], .05 * (before[j] + 1.e-15)) + 1.e-15);
            before[j] = std::log(before[j] + 1.e-15);
        }
        double curv[U];
        for (int j = 0; j < n; j++)
            curv[j] = sq(local[std::max(0, j - 1)] - 2 * local[j] + local[std::min(n - 1, j + 1)]);
        Gaussian(std::max(2., 550. / freq)).smooth(curv, broad, n);
        for (int j = 0; j < n; j++)
            broad[j] = ramp((std::sqrt(broad[j]) / db - 4) / 8);
    }
    void preserve(double* g) const {
        double gain[U], frac[U], cost[U], power = 0;
        C jac[U], m{};
        int size = hi - lo;
        vvexp(gain + lo, g + lo, &size);
        for (int j = lo; j < hi; j++) {
            frac[j] = (mass[j] / total) * sq(gain[j]);
            power += frac[j];
            jac[j] = 0;
        }
        power += 1.e-17;
        for (int j = lo + 1; j < hi; j++) {
            C z = pairs[j] * (gain[j] * gain[j - 1] / power);
            jac[j] += z;
            jac[j - 1] += z;
            m += z;
        }
        double a = .04, b = 0, d = .04;
        for (int j = lo; j < hi; j++) {
            double x = frac[j] / power;
            jac[j] -= 2 * x * m;
            cost[j] = sq(band[j]) / (x + .15 / n);
            a += cost[j] * sq(jac[j].real());
            b += cost[j] * jac[j].real() * jac[j].imag();
            d += cost[j] * sq(jac[j].imag());
        }
        C e = moment - m;
        double det = a * d - b * b, u = (d * e.real() - b * e.imag()) / det,
               v = (a * e.imag() - b * e.real()) / det;
        power = 0;
        for (int j = lo; j < hi; j++) {
            double step = (u * jac[j].real() + v * jac[j].imag()) * cost[j];
            gain[j] = clip(g[j] + clip(step, 4 * db), band[j] * limit);
            frac[j] = 2 * gain[j];
        }
        vvexp(cost + lo, frac + lo, &size);
        for (int j = lo; j < hi; j++)
            power += mass[j] * cost[j];
        double offset = .5 * std::log(total / (power + 1.e-20));
        for (int j = lo; j < hi; ++j)
            g[j] += amount * (clip(gain[j] + band[j] * offset, band[j] * limit) - g[j]);
    }
    void gains(double ratio, double* out) const {
        // The finite smoothing kernels give an exact halo: the correction
        // reads +/- wide.radius errors, each error reads +/- envelope.radius
        // amplitudes. All further amplitudes are irrelevant to these gains.
        int size = hi - lo;
        int start = std::max(0, lo - wide.radius), stop = std::min(n, hi + wide.radius),
            len = stop - start;
        int left = std::max(0, start - envelope.radius), right = std::min(n, stop + envelope.radius);
        double wanted[U], error[U], request[U]{}, step[U], extra[U], g[U];
        // _resolve returns zero for sparse observations, but the angular
        // regularizer can still move gains near the 1e-20 power floor.
        if (sparse) {
            std::fill(g + lo, g + hi, 0.);
            if (amount > 0) preserve(g);
            for (int j = lo; j < hi; j++)
                out[j] = std::expm1(g[j] * strength[j]);
            return;
        }
        for (int j = start; j < stop; ++j) {
            wanted[j] = linear(before, n, (j + 1) * ratio - 1);
            error[j] = wanted[j] - before[j];
        }
        for (int it = 0; it < 3; ++it) {
            narrow.smooth(error + start, step + start, len);
            wide.smooth(error + start, extra + start, len);
            double power = 0;
            for (int j = lo; j < hi; j++) {
                request[j] += step[j] + broad[j] * (extra[j] - step[j]);
                g[j] = 2 * band[j] * clip(request[j], limit);
            }
            vvexp(step + lo, g + lo, &size);
            for (int j = lo; j < hi; j++)
                power += mass[j] * step[j];
            double offset = balance * .5 * std::log(total / (power + 1.e-20));
            for (int j = lo; j < hi; j++)
                g[j] = band[j] * clip(request[j] + offset, limit);
            if (it < 2) {
                vvexp(step + lo, g + lo, &size);
                std::copy(amp + left, amp + lo, step + left);
                std::copy(amp + hi, amp + right, step + hi);
                for (int j = lo; j < hi; j++)
                    step[j] *= amp[j];
                envelope.smooth(step + left, extra + left, right - left);
                for (int j = start; j < stop; j++)
                    extra[j] += 1.e-15;
                vvlog(error + start, extra + start, &len);
                for (int j = start; j < stop; j++)
                    error[j] = wanted[j] - error[j];
            }
        }
        if (amount > 0) preserve(g);
        for (int j = lo; j < hi; ++j)
            g[j] *= strength[j];
        vvexpm1(out + lo, g + lo, &size);
    }
};
} // namespace
void Transfer::bind(int a, int b) noexcept {
    remap(mid, a, b);
    remap(upper, a, b);
}
void Transfer::apply(Frame& f) noexcept {
    double freq = mean(f.hz);
    int m = 0, n = 0;
    while (m < f.n && (m + 1) * freq < 4200)
        m++;
    while (n < f.n && (n + 1) * freq < 13800)
        n++;
    if (!f.live) {
        std::fill_n(mid, K, 0.);
        std::fill_n(upper, K, 0.);
    }
    bool changing = std::any_of(f.ratio, f.ratio + H, [](double r) { return r != 1; });
    double power[U]{};
    for (int i = 0; i < H; i++)
        for (int j = 0; j < n; j++)
            power[j] += std::norm(f.dest[i][j]);
    for (int j = 0; j < n; j++)
        power[j] /= H;
    double ready = ramp((f.active * freq / SR - 2.75) / 1.25);
    Mid low;
    Upper high(freq);
    fluctuation = 0;
    bool color = f.frequency[0] != 0 && changing && ready > 0;
    if (f.frequency[0]) {
        if (color) low.init(f, power, m, freq);
        high.init(f, *this, power, n, freq, color);
    } else
        previousN = 0;
    double fast[U], slow[U], a = std::exp(-.1), b = std::exp(-1.);
    std::copy_n(upper, n, fast);
    std::copy_n(upper, n, slow);
    double prior = f.live ? lastControl : f.ratio[0], travel = 0;
    double v[U]{}, w[M]{};
    for (int i = 0; i < H; i++) {
        double r = f.ratio[i];
        if (!i || r != f.ratio[i - 1]) {
            if (color && r != 1)
                low.gains(r, w);
            else
                std::fill_n(w, m, 0.);
            if (high.active && r != 1) high.gains(r, v);
        }
        for (int j = 0; j < m; j++) {
            mid[j] = (1 - a) * (ready * w[j]) + a * mid[j];
            f.dest[i][j] *= 1 + mid[j];
        }
        travel = std::max(travel, std::abs(r - prior));
        for (int j = 0; j < n; j++) {
            double target = r == 1 ? 0 : ready * v[j];
            slow[j] = (1 - a) * target + a * slow[j];
            fast[j] = (1 - b) * target + b * fast[j];
            upper[j] = slow[j] + ramp(2 * travel * (j + 1)) * (fast[j] - slow[j]);
            f.dest[i][j] *= 1 + upper[j];
        }
    }
    lastControl = f.ratio[H - 1];
    std::fill(mid + m, mid + K, 0.);
    std::fill(upper + n, upper + K, 0.);
}
} // namespace convturn
