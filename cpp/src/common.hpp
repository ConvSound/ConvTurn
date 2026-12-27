// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "convturn/Engine.hpp"
#include <cmath>
#include <complex>
#include <algorithm>
#include <array>
#include <utility>
#include <numbers>
namespace convturn {
constexpr int H = 256, N = 2048, K = 331;
constexpr double SR = 48000., TAU = 2. * std::numbers::pi;
using C = std::complex<double>;
using Matrix = C[H][K];
inline double ramp(double v) noexcept {
    if (v <= 0) return 0;
    if (v >= 1) return 1;
    double s = std::sin(.25 * TAU * v);
    return s * s;
}
inline C cis(double x) noexcept {
    return {std::cos(x), std::sin(x)};
}
// Pairwise order matters at an exact grid boundary (np.interp right=0).
inline double pairSum(const double* p, int n) noexcept {
    if (n < 8) {
        double v = 0;
        for (int i = 0; i < n; i++)
            v += p[i];
        return v;
    }
    if (n > 128) {
        int a = (n / 2) & ~7;
        return pairSum(p, a) + pairSum(p + a, n - a);
    }
    double v[8];
    std::copy_n(p, 8, v);
    int i = 8;
    for (; i + 7 < n; i += 8)
        for (int j = 0; j < 8; j++)
            v[j] += p[i + j];
    double z = ((v[0] + v[1]) + (v[2] + v[3])) + ((v[4] + v[5]) + (v[6] + v[7]));
    for (; i < n; i++)
        z += p[i];
    return z;
}
inline double mean(const double* p, int n = H) noexcept {
    return pairSum(p, n) / n;
}
inline std::pair<int, int> aliases(double old, double now) noexcept {
    double r = now / old, err = 1.;
    std::pair<int, int> best{0, 0};
    if (std::abs(r - 1) < .15) return best;
    for (auto p : {std::pair{1, 2}, {2, 1}, {1, 3}, {3, 1}, {1, 4}, {4, 1}, {2, 3}, {3, 2}}) {
        double d = std::abs((double(p.first) / p.second) / r - 1.);
        if (d < err) {
            best = p;
            err = d;
        }
    }
    return err <= .04 ? best : std::pair{0, 0};
}
template <class T> inline void remap(T (&v)[K], int a, int b) noexcept {
    T tmp[K]{};
    for (int i = 1; i <= K / std::max(a, b); i++)
        tmp[b * i - 1] = v[a * i - 1];
    std::copy_n(tmp, K, v);
}
// History and fit start at index 0. Exactly m samples in raw, history, signal.
// path[0:oldLen] before prepare, then path[0:m]. Columns [0,n) valid, stride K.
struct Frame {
    int m = 0, active = 0, fitLen = 0, oldLen = 0, n = 0, gcd = 1;
    bool live = false, voiced = false, retained = false, changed = false, restart = false;
    double quality = 0, repeat = 0, note = 0, target = 0;
    double raw[N]{}, history[N]{}, fit[N]{}, path[N]{}, signal[N]{};
    double frequency[H]{}, hz[H]{}, ratio[H]{}, theta[H]{}, keep[H]{};
    int freeze[K]{}, birth = -1;
    int revisionLen = 0;
    double revision[N]{};
    Matrix z{}, fallback{}, dest{}, w{};
};
} // namespace convturn
