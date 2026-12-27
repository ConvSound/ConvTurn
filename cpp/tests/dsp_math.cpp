// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "dsp_math.hpp"
#include <cstdio>
#include <cstdlib>

using namespace convturn;
namespace {
void check(C result, C expected, const char* operation, int n, int k) {
    const double error = std::abs(result - expected);
    if (!(error <= 1.e-11)) {
        std::fprintf(stderr, "%s length %d, index %d: error %.17g\n", operation, n, k, error);
        std::exit(1);
    }
}

// Keep the argument to sin/cos small even at the last bin.
template <class T> C direct(const T* x, int count, int n, int k) {
    C sum{};
    for (int i = 0; i < count; ++i)
        sum += x[i] * cis(TAU * ((i * k) % n) / n);
    return sum;
}

void transforms() {
    dsp::Transforms<768, 1024> fft;
    double x[1536];
    C z[1024];
    for (int i = 0; i < 1536; ++i)
        x[i] = std::sin(.07 * i) + .25 * std::cos(.0003 * i * i);
    for (int i = 0; i < 1024; ++i)
        z[i] = {x[i], x[i + 3]};
    for (int n : {768, 1536}) {
        fft.invert(x, n);
        for (int k = -n / 2; k < n / 2; ++k)
            check(fft.at(k, n), direct(x, n, n, k) / double(n), "inverse DFT", n, k);
    }
    for (int n = 1; n <= 1024; n *= 2) {
        const int count = std::min((n + 1) / 2, K);
        fft.forward(z, count, n);
        for (int k = 0; k < n; ++k)
            check(fft.bin(k), direct(z, count, n, -k), "zero-padded complex DFT", n, k);
        double power[1024];
        for (int i = 0; i < n; ++i)
            power[i] = std::norm(fft.bin(i));
        // A single unaveraged row reduces to half the squared magnitude
        // of its rotated sum. Exercise DC weight, conjugation and scaling.
        for (double angle : {-.36, .2, 1.47}) {
            C total{};
            for (int i = 0; i < count; ++i)
                total += z[i] * cis(angle * i);
            for (int width : {1, 15, 255})
                check(fft.angularPower(power, n, count, angle, width),
                      .5 * std::norm(total) / (width * width), "angular power", n, count);
        }
        fft.forward(x, n, n);
        for (int k = 0; k < n; ++k)
            check(fft.bin(k), direct(x, n, n, -k), "real DFT", n, k);
    }
}

void vectorMath() {
    const double x[]{-3., -.001, -1.e-14, 0., 1.e-14, .2, 2.};
    constexpr int n = int(std::size(x));
    double y[n], logY[n], delta[n];
    dsp::exp(y, x, n);
    dsp::log(logY, y, n);
    dsp::expm1(delta, x, n);
    for (int i = 0; i < n; ++i) {
        check(y[i], std::exp(x[i]), "exp", n, i);
        check(logY[i], x[i], "log", n, i);
        check(delta[i], std::expm1(x[i]), "expm1", n, i);
    }
}

void convolution() {
    // Asymmetric taps distinguish convolution from correlation.
    const double kernel[]{.1, .2, -.4, 1., .3};
    double x[51], y[47];
    for (int i = 0; i < 51; ++i)
        x[i] = std::cos(.13 * i);
    for (int n = 1; n <= 47; ++n) {
        dsp::convolve(x, kernel, 5, y, n);
        for (int i = 0; i < n; ++i) {
            double expected = 0.;
            for (int j = 0; j < 5; ++j)
                expected += x[i + 4 - j] * kernel[j];
            check(y[i], expected, "convolution", n, i);
        }
    }
}
} // namespace

int main() {
    transforms();
    convolution();
    vectorMath();
}
