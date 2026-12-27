// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "common.hpp"
#include <bit>
#if defined(CT_USE_ACCELERATE)
#include <Accelerate/Accelerate.h>
#include <new>
#endif

namespace convturn::dsp {

inline C prod(C x, C y) noexcept {
    return {x.real() * y.real() - x.imag() * y.imag(), x.real() * y.imag() + x.imag() * y.real()};
}

// Precompute before streaming. One table also serves shorter power-of-two
// transforms: bit-reverse the index after padding its low bits with zeros.
template <int Max> struct Radix2 {
    static_assert(std::has_single_bit(unsigned(Max)));
    int reverse[Max]{};
    C roots[Max];

    Radix2() noexcept {
        for (int i = 0; i < Max; ++i) {
            reverse[i] = reverse[i >> 1] / 2 + (i & 1) * (Max / 2);
            roots[i] = cis((-TAU / (2 * Max)) * i);
        }
    }

    // Recover twice a real-input bin from the half-size transform of
    // even + i * odd samples. DC and Nyquist are handled separately.
    C realBinTwice(const C* z, int half, int i) const noexcept {
        const C a = z[i], b = std::conj(z[half - i]);
        const C c = prod(roots[i * (Max / half)], a - b);
        return a + b + C(c.imag(), -c.real());
    }

    // Unscaled forward transform of bit-reversed input, in place.
    void forward(C* z, int n) const noexcept {
        for (int width = 1; width < n; width *= 2) {
            const int inc = Max / width;
            for (int base = 0; base < n; base += 2 * width)
                for (int i = 0; i < width; ++i) {
                    const C a = z[base + i], b = prod(roots[i * inc], z[base + i + width]);
                    z[base + i] = a + b;
                    z[base + i + width] = a - b;
                }
        }
    }
};

// Both backends use valid convolution and separate input/output buffers.
// Vector math takes the destination first, then the source and element count.
#if defined(CT_USE_ACCELERATE)
inline void convolve(const double* x, const double* kernel, int taps, double* out, int count) noexcept {
    vDSP_convD(x, 1, kernel + taps - 1, -1, out, 1, count, taps);
}
inline void exp(double* out, const double* x, int n) noexcept { vvexp(out, x, &n); }
inline void log(double* out, const double* x, int n) noexcept { vvlog(out, x, &n); }
inline void expm1(double* out, const double* x, int n) noexcept { vvexpm1(out, x, &n); }
#else
// Valid convolution. The input spans count + taps - 1 samples, and out
// must be separate. Adjacent outputs are independent, allowing SIMD without
// changing the order of accumulation within an output.
inline void convolve(const double* x, const double* kernel, int taps, double* out, int count) noexcept {
    constexpr int lanes = 16;
    if (count < lanes) {
        for (int i = 0; i < count; ++i) {
            double sum = 0.;
            for (int j = 0; j < taps; ++j)
                sum += x[i + j] * kernel[taps - 1 - j];
            out[i] = sum;
        }
        return;
    }
    // Overlap the last batch to avoid a scalar tail without reading past x.
    for (int i = 0; i < count; i += lanes) {
        const int base = std::min(i, count - lanes);
        double sum[lanes]{};
        for (int j = 0; j < taps; ++j) {
            const double c = kernel[taps - 1 - j];
            for (int k = 0; k < lanes; ++k) {
#if defined(FP_FAST_FMA)
                sum[k] = std::fma(x[base + j + k], c, sum[k]);
#else
                sum[k] += x[base + j + k] * c;
#endif
            }
        }
        std::copy_n(sum, lanes, out + base);
    }
}

inline void exp(double* out, const double* x, int n) noexcept {
    for (int i = 0; i < n; ++i)
        out[i] = std::exp(x[i]);
}
inline void log(double* out, const double* x, int n) noexcept {
    for (int i = 0; i < n; ++i)
        out[i] = std::log(x[i]);
}
inline void expm1(double* out, const double* x, int n) noexcept {
    for (int i = 0; i < n; ++i)
        out[i] = std::expm1(x[i]);
}
#endif

// Scratch is private to the stream. Projection uses 768/1536 real samples,
// angular autocorrelation a zero-padded complex spectrum of up to 1024.
template <int Turn, int Max> struct Transforms {
#if defined(CT_USE_ACCELERATE)
    static_assert(std::has_single_bit(unsigned(Max)) && Max <= 2 * Turn);
    struct Plan {
        vDSP_DFT_SetupD setup;
        explicit Plan(int n) : setup(vDSP_DFT_zop_CreateSetupD(nullptr, n, vDSP_DFT_INVERSE)) {
            if (!setup) throw std::bad_alloc();
        }
        Plan(const Plan&) = delete;
        Plan& operator=(const Plan&) = delete;
        ~Plan() { vDSP_DFT_DestroySetupD(setup); }
    } single{Turn}, twice{2 * Turn};
    FFTSetupD rad = vDSP_create_fftsetupD(std::countr_zero(unsigned(Max)), kFFTRadix2);
    alignas(64) double re[2 * Turn], im[2 * Turn], zero[2 * Turn]{};

    Transforms() {
        if (!rad) throw std::bad_alloc();
    }
    ~Transforms() { vDSP_destroy_fftsetupD(rad); }
    void invert(const double* x, int n = Turn) noexcept {
        vDSP_DFT_ExecuteD(n == Turn ? single.setup : twice.setup, x, zero, re, im);
    }
    C at(int k, int n = Turn) const noexcept {
        if (k < 0) k += n;
        return bin(k) / double(n);
    }
    C bin(int k) const noexcept { return {re[k], im[k]}; }

    template <class T> void forward(const T* x, int count, int n) noexcept {
        for (int i = 0; i < count; ++i) {
            const C sample = x[i];
            re[i] = sample.real();
            im[i] = sample.imag();
        }
        for (int i = count; i < n; ++i)
            re[i] = im[i] = 0.;
        if (n == 1) return;
        DSPDoubleSplitComplex buf{re, im};
        vDSP_fft_zipD(rad, &buf, 1, std::countr_zero(unsigned(n)), kFFTDirection_Forward);
    }

    // vDSP packs Nyquist into im[0] and doubles the real forward DFT.
    double realForward(const double* power, int half) noexcept {
        for (int i = 0; i < half; ++i) {
            re[i] = power[2 * i];
            im[i] = power[2 * i + 1];
        }
        DSPDoubleSplitComplex buf{re, im};
        vDSP_fft_zripD(rad, &buf, 1, std::countr_zero(unsigned(2 * half)), kFFTDirection_Forward);
        return .5 * re[0];
    }
    C realBinTwice(int, int i) const noexcept { return bin(i); }
#else
    static_assert(Turn % 3 == 0 && std::has_single_bit(unsigned(Turn / 3)));
    static_assert(Max >= 4 * Turn / 3);
    Radix2<Max> fft;
    C phase[2 * Turn / 3];
    alignas(64) C bins[Max];

    Transforms() noexcept {
        for (int j = 0; j < 2 * Turn / 3; ++j)
            phase[j] = cis((-TAU / (2 * Turn)) * j);
    }

    // Factor the real-input DFT of length 3m by output index modulo 3.
    // Residues 0 and 1 need one m-point transform each. Residue 2 follows
    // from Hermitian symmetry. at() conjugates and scales for the inverse.
    void invert(const double* x, int n = Turn) noexcept {
        const int m = n / 3, step = Max / m, stride = 2 * Turn / n;
        for (int j = 0; j < m; ++j) {
            const int k = fft.reverse[j * step];
            const double a = x[j], b = x[j + m], c = x[j + 2 * m];
            bins[k] = a + b + c;
            const C side{a - .5 * (b + c), .5 * std::numbers::sqrt3 * (c - b)};
            bins[m + k] = prod(side, phase[j * stride]);
        }
        fft.forward(bins, m);
        fft.forward(bins + m, m);
    }
    C at(int k, int n = Turn) const noexcept {
        if (k < 0) k += n;
        const int m = n / 3, p = k / 3;
        if (k % 3 == 2) return bins[2 * m - 1 - p] / double(n);
        return std::conj(bins[(k % 3) * m + p]) / double(n);
    }

    template <class T> void forward(const T* x, int count, int n) noexcept {
        const int step = Max / n;
        for (int i = 0; i < count; ++i)
            bins[fft.reverse[i * step]] = x[i];
        for (int i = count; i < n; ++i)
            bins[fft.reverse[i * step]] = 0.;
        fft.forward(bins, n);
    }

    C bin(int k) const noexcept { return bins[k]; }

    // Pack even and odd real samples into one half-size complex FFT.
    double realForward(const double* power, int half) noexcept {
        const int step = Max / half;
        for (int i = 0; i < half; ++i)
            bins[fft.reverse[i * step]] = C(power[2 * i], power[2 * i + 1]);
        fft.forward(bins, half);
        return bins[0].real() + bins[0].imag();
    }
    C realBinTwice(int half, int i) const noexcept { return fft.realBinTwice(bins, half, i); }
#endif

    // One-sided autocorrelation: zero lag has half weight, all other
    // required lags come from the conjugate of the real forward transform.
    // Normalize both box filters and the doubled DFT in a single step.
    double angularPower(const double* power, int len, int count, double angle, int width = 1) noexcept {
        const double gain = 1. / (2. * len * width * width);
        if (len == 1) return power[0] * gain;
        if (len == 2) return (power[0] + power[1]) * gain;
        double v = realForward(power, len / 2);
        const C z = cis(angle);
        C w = z;
        for (int i = 1; i < count; ++i) {
            const C y = realBinTwice(len / 2, i);
            v += w.real() * y.real() + w.imag() * y.imag();
            w = prod(w, z);
        }
        return v * gain;
    }
};
} // namespace convturn::dsp
