// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "pressure_kernels.hpp"
#include <cstdio>
#include <cstdlib>

using namespace convturn;
using namespace convturn::projection;

namespace {
void check(double error, double tolerance, const char* name) {
    if (!(error <= tolerance)) {
        std::fprintf(stderr, "%s error %.17g exceeds %.17g\n", name, error, tolerance);
        std::exit(1);
    }
}

// Evaluate the centered cardinal B-spline directly in the truncated power
// basis, independently of the local polynomial coefficients used by the DSP.
double direct(const double* coeff, int n, double q) {
    auto fifth = [](double x) { return x > 0. ? x * x * x * x * x : 0.; };
    q = std::clamp(q, 0., double(n - 1));
    double result = 0.;
    for (int j = int(q) - 2; j <= int(q) + 3; ++j) {
        const double v = 3. - std::abs(q - j);
        const double w = (fifth(v) - 6. * fifth(v - 1.) + 15. * fifth(v - 2.)) / 120.;
        result += w * coeff[j < 0 ? -j : j < n ? j : 2 * (n - 1) - j];
    }
    return result;
}

void checkVisits() {
    QuinticGrid grid;
    const VisitWeights table;
    double phase[N + maxExtra], coeff[N + maxExtra];
    for (int n : {H, N + maxExtra, N}) {
        for (int j = 0; j < n; ++j) {
            phase[j] = j * (.002 + j * .000001);
            coeff[j] = .7 * std::sin(j * n * .001) + .2 * std::cos(j * .3);
        }
        const int first = n > N ? n / 2 : 0;
        grid.prepare(phase, coeff, n, phase[first]);
        int cursor = n - 2;
        check(std::abs(grid.read(cursor, phase[n - 1] + 1.) - direct(coeff, n, n)), 1.e-12,
              "right edge");
        for (int i = n - 2; i >= first; --i) {
            for (double x : {.9375, .5, .03125, 0.}) {
                const double pos = phase[i] + x * (phase[i + 1] - phase[i]);
                const double expected = direct(coeff, n, i + x);
                check(std::abs(grid.read(cursor, pos) - expected), 1.e-12, "quintic interval");
            }
        }
        if (!first) check(std::abs(grid.read(cursor, -1.) - direct(coeff, n, -1.)), 1.e-12, "left edge");
    }
    for (int j = 0; j < turn; ++j) {
        for (double tail : {-.5, -.12, -.119, -.05, -.001, 0., .5}) {
            const double d = double(j) / turn;
            const double avail = ramp(-tail / .12);
            const double u = d * (avail + (1. - avail) * ramp((d - 1. + .12) / .12));
            const double scale = 1. / std::sqrt(1. - 3. * u * (1. - u));
            const double c = (1. - scale) / 3.;
            const auto w = table.at(j, tail);
            check(std::abs(w.u - u), 1.e-14, "weight");
            check(std::abs(w.b - (scale * u + c)), 1.e-14, "next weight");
            check(std::abs(w.c - c), 1.e-14, "previous weight");
        }
    }
}

void checkFold() {
    const FoldTable table;
    FoldSolver solver;
    C coef[3][13]{}, out[627], residual[2][25];
    double power[17], prior[19], sum = 0., weighted = 0.;
    for (int i = 0; i < 19; ++i) {
        const double offset = -.36 + i * .04;
        const double s = std::sin(std::numbers::pi * offset);
        prior[i] = 1. / (offset * offset + .065 * .065);
        sum += s * s;
        weighted += prior[i] * s * s;
    }
    for (double& p : prior)
        p *= sum / (19. * weighted);

    // Keep the full, complex two-turn difference operator M as an independent
    // oracle. The recovered h must satisfy h = V M* (y - M h) / .015.
    auto column = [](int index, C(&m)[2][25]) {
        const double nu = index / 19 - 16 + (-.36 + (index % 19) * .04);
        const C shift = cis(-TAU * nu);
        for (int k = -12; k <= 12; ++k) {
            const double z = std::numbers::pi * (nu - k);
            const C kernel =
                z == 0. ? C(1.)
                        : cis(-z * (1. - 1. / 768.)) * (std::sin(z) / (768. * std::sin(z / 768.)));
            m[0][k + 12] = (shift - 1.) * kernel;
            m[1][k + 12] = shift * m[0][k + 12];
        }
    };
    for (int test = 0; test < 3; ++test) {
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k <= 12; ++k)
                coef[r][k] = .1 * C(std::sin(r + .3 * k), k ? std::cos(r - .7 * k) : 0.);
        for (int i = 0; i <= 16; ++i)
            power[i] = test == 0 ? .025 + i / 16. : (test == 1 && i == 0 ? 1. : 0.);
        if (!solver.recover(table, coef, power, out)) std::exit(1);
        for (int r = 0; r < 2; ++r) {
            for (int k = -12; k <= 12; ++k) {
                const C d = coef[r + 1][std::abs(k)] - coef[r][std::abs(k)];
                residual[r][k + 12] = k < 0 ? std::conj(d) : d;
            }
        }
        C m[2][25];
        for (int j = 0; j < 627; ++j) {
            column(j, m);
            for (int r = 0; r < 2; ++r)
                for (int k = 0; k < 25; ++k)
                    residual[r][k] -= m[r][k] * out[j];
        }
        for (int j = 0; j < 627; ++j) {
            column(j, m);
            C h{};
            for (int r = 0; r < 2; ++r)
                for (int k = 0; k < 25; ++k)
                    h += std::conj(m[r][k]) * residual[r][k];
            h *= power[std::abs(j / 19 - 16)] * prior[j % 19] / .015;
            check(std::abs(h - out[j]), 1.e-10, "complex normal equations");
        }
    }
}
} // namespace

int main() {
    checkVisits();
    checkFold();
}
