// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "common.hpp"

namespace convturn::projection {

constexpr int turn = 768, anchors = 16;
constexpr int maxExtra = 128; // covers ceil(0.12 * SR / 55) + 5
constexpr double seam = .12;

// Expand a mirrored quintic B-spline into powers of the fractional sample
// position. A single interval can be visited dozens of times per block.
struct QuinticGrid {
    double poly[N + maxExtra][6];
    const double* phase;
    int count;

    // The phase path, mirror prefilter and prediction can all change on
    // the next block. Rebuild from the earliest query, with one guard interval.
    void prepare(const double* t, const double* coeff, int n, double first) noexcept {
        phase = t;
        count = n;
        const int start = int(std::upper_bound(t, t + n, first) - t);
        auto mirror = [&](int j) { return coeff[j < 0 ? -j : j >= n ? 2 * (n - 1) - j : j]; };
        for (int i = std::max(0, start - 2); i < n; ++i) {
            const double a = mirror(i - 2), b = mirror(i - 1), c = coeff[i];
            const double d = mirror(i + 1), e = mirror(i + 2), f = mirror(i + 3);
            const double s = a + e, r = b + d;
            double* v = poly[i];
            v[0] = (s + 26. * r + 66. * c) / 120.;
            v[1] = ((e - a) + 10. * (d - b)) / 24.;
            v[2] = (s + 2. * r - 6. * c) / 12.;
            v[3] = ((e - a) + 2. * (b - d)) / 12.;
            v[4] = (s - 4. * r + 6. * c) / 24.;
            v[5] = ((f - a) + 5. * (b - e) + 10. * (d - c)) / 120.;
        }
    }

    // The caller maintains a separate descending cursor for each turn.
    double read(int& i, double pos) const noexcept {
        if (pos <= phase[0]) return poly[0][0];
        if (pos >= phase[count - 1]) return poly[count - 1][0];
        while (i && pos < phase[i])
            --i;
        const double x = (pos - phase[i]) / (phase[i + 1] - phase[i]);
        const double* v = poly[i];
        return v[0] + x * (v[1] + x * (v[2] + x * (v[3] + x * (v[4] + x * v[5]))));
    }
};

struct VisitWeights {
    struct Blend {
        double u, b, c;
    };
    double offset[turn], join[turn];
    Blend closed[turn], open[turn];

    static Blend radial(double u) noexcept {
        const double scale = 1. / std::sqrt(1. - 3. * u * (1. - u));
        const double c = (1. - scale) / 3.;
        return {u, scale * u + c, c};
    }

    VisitWeights() noexcept {
        for (int j = 0; j < turn; ++j) {
            const double d = offset[j] = double(j) / turn;
            join[j] = ramp((d - 1. + seam) / seam);
            closed[j] = radial(d);
            open[j] = radial(d * join[j]);
        }
    }

    // Only the saturated ends of the blend are independent of phase.
    Blend at(int j, double tail) const noexcept {
        if (tail <= -seam) return closed[j];
        if (tail >= 0.) return open[j];
        const double avail = ramp(-tail / seam);
        return radial(offset[j] * (avail + (1. - avail) * join[j]));
    }
};

// Two successive turn differences give 2 x 25 complex observations. For a
// real waveform and a symmetric prior, the positive and negative components
// are conjugates. Removing each column's common phase and taking even/odd
// combinations splits the normal equations into two real 25 x 25 systems.
struct FoldTable {
    static constexpr int bins = 33, offsets = 19, size = 25;
    static constexpr int radius = size / 2, centers = bins / 2 + 1;
    static constexpr int components = bins * offsets, half = components / 2;
    static constexpr int triangle = size * (size + 1) / 2;
    static constexpr double pi = std::numbers::pi;
    static constexpr double alpha = pi * (1. - 1. / turn);
    static constexpr double invRoot = 1. / std::numbers::sqrt2;

    double gram[2][centers][triangle]{};
    double cov[2][half][size];
    C factor[half], twist[radius + 1];

    static double offset(int i) noexcept { return .04 * (i - offsets / 2); }

    static double aperture(double z) noexcept {
        return z == 0. ? 1. : std::sin(pi * z) / (turn * std::sin(pi * z / turn));
    }

    static void column(double nu, double* a, double* b) noexcept {
        const double s = std::sin(pi * nu), c = std::cos(pi * nu);
        const double u = 2. * std::numbers::sqrt2 * s * c;
        const double v = 2. * std::numbers::sqrt2 * s * s;
        a[0] = u * aperture(nu);
        b[radius] = v * aperture(nu);
        for (int i = 1; i <= radius; ++i) {
            const double pos = aperture(nu - i), neg = aperture(nu + i);
            const double even = (pos + neg) * invRoot, odd = (pos - neg) * invRoot;
            a[i] = u * even;
            a[radius + i] = v * odd;
            b[i - 1] = u * odd;
            b[radius + i] = v * even;
        }
    }

    FoldTable() noexcept {
        double prior[offsets], norm = 0., weighted = 0.;
        for (int i = 0; i < offsets; ++i) {
            const double delta = offset(i);
            const double s = std::sin(pi * delta);
            prior[i] = 1. / (delta * delta + .065 * .065);
            norm += s * s;
            weighted += prior[i] * (s * s);
        }
        for (double& p : prior)
            p *= norm / (offsets * weighted);
        for (int j = 0; j <= radius; ++j)
            twist[j] = cis(-alpha * j);
        for (int j = 0; j < half; ++j) {
            const int index = half + 1 + j;
            const int c = index / offsets - bins / 2, i = index % offsets;
            const double nu = c + offset(i);
            factor[j] = C(0., 1.) * cis((TAU + alpha) * nu);
            double col[2][size];
            column(nu, col[0], col[1]);
            // The two members of a reflected pair contribute equally to
            // each diagonal block and cancel in the off-diagonal blocks.
            for (int group = 0; group < 2; ++group) {
                int at = 0;
                for (int row = 0; row < size; ++row) {
                    const double value = col[group][row] * prior[i];
                    cov[group][j][row] = value;
                    for (int k = 0; k <= row; ++k)
                        gram[group][c][at++] += 2. * value * col[group][k];
                }
            }
        }
    }
};

struct FoldSolver {
    using T = FoldTable;
    double sum[T::triangle], lower[T::size][T::size], inv[T::size];

    // Cholesky factorization and triangular solves for (M V M* + .015 I).
    bool solve(const double (*gram)[T::triangle], const double* power, double* y) noexcept {
        std::fill_n(sum, T::triangle, 0.);
        for (int c = 0; c < T::centers; ++c)
            for (int p = 0; p < T::triangle; ++p)
                sum[p] += gram[c][p] * power[c];

        int index = 0;
        for (int i = 0; i < T::size; ++i) {
            double* row = lower[i];
            for (int j = 0; j <= i; ++j) {
                double value = sum[index++];
                for (int k = 0; k < j; ++k)
                    value -= row[k] * lower[j][k];
                if (j < i)
                    row[j] = value * inv[j];
                else {
                    value += .015;
                    if (!(value > 0.)) return false;
                    inv[i] = 1. / std::sqrt(value);
                }
            }
            double v = y[i];
            for (int k = 0; k < i; ++k)
                v -= row[k] * y[k];
            y[i] = v * inv[i];
        }
        for (int i = T::size - 1; i >= 0; --i) {
            double v = y[i];
            for (int k = i + 1; k < T::size; ++k)
                v -= lower[k][i] * y[k];
            y[i] = v * inv[i];
        }
        return true;
    }

    // Inputs are the nonnegative bins of three consecutive turns of real
    // audio, plus the symmetric power of the windowed turn differences.
    bool recover(const T& table, const C (&coef)[3][T::radius + 1], const double (&power)[T::centers],
                 C (&out)[T::components]) noexcept {
        double a[T::size], b[T::size];
        for (int j = 0; j <= T::radius; ++j) {
            const C u = table.twist[j] * (coef[1][j] - coef[0][j]);
            const C v = table.twist[j] * (coef[2][j] - coef[1][j]);
            const double scale = j ? 1. : T::invRoot;
            a[j] = scale * (u + v).real();
            b[T::radius + j] = -scale * (u - v).real();
            if (j) {
                a[T::radius + j] = (u - v).imag();
                b[j - 1] = (u + v).imag();
            }
        }
        if (!solve(table.gram[0], power, a) || !solve(table.gram[1], power, b)) return false;
        out[T::half] = 0.;
        for (int j = 0; j < T::half; ++j) {
            double re = 0., im = 0.;
            for (int k = 0; k < T::size; ++k) {
                re += table.cov[0][j][k] * a[k];
                im += table.cov[1][j][k] * b[k];
            }
            const int hi = T::half + 1 + j, lo = T::half - 1 - j;
            out[hi] = power[hi / T::offsets - T::bins / 2] * (table.factor[j] * C(re, im));
            out[lo] = std::conj(out[hi]);
        }
        return true;
    }
};

} // namespace convturn::projection
