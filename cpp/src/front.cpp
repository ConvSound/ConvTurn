// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "front.hpp"
#include "dsp_math.hpp"

#include <cstring>
#include <numeric>
#include <limits>
#include <stdexcept>

namespace convturn {
namespace {
constexpr int FFT = 4 * N;
constexpr double Top = 18000.;
using std::abs;
using std::clamp;
using std::max;
using std::min;
inline double sq(double a) noexcept {
    return a * a;
}
inline double energy(C a) noexcept {
    return sq(a.real()) + sq(a.imag());
}
inline C mul(C x, C y) noexcept {
    return {x.real() * y.real() - x.imag() * y.imag(), x.real() * y.imag() + x.imag() * y.real()};
}
inline C conjmul(C x, C y) noexcept {
    return {x.real() * y.real() + x.imag() * y.imag(), x.real() * y.imag() - x.imag() * y.real()};
}
inline int rintEven(double a) noexcept {
    return static_cast<int>(std::nearbyint(a));
}
inline double dot(const double* x, const double* y, int n) noexcept {
    double a = 0, b = 0, c = 0, d = 0;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        a += x[i] * y[i];
        b += x[i + 1] * y[i + 1];
        c += x[i + 2] * y[i + 2];
        d += x[i + 3] * y[i + 3];
    }
    for (; i < n; i++)
        a += x[i] * y[i];
    return (a + b) + (c + d);
}
inline double maxabs(const double* x, int n) noexcept {
    double v = 0;
    for (int j = 0; j < n; j++)
        v = max(v, abs(x[j]));
    return v;
}
inline double cubic(const double* x, int n, double pos) noexcept {
    const int i = clamp(int(pos), 1, n - 3);
    const double u = pos - i, a = x[i - 1], b = x[i], c = x[i + 1], d = x[i + 2];
    return b + u * ((-2 * a - 3 * b + 6 * c - d) / 6 +
                    u * ((a - 2 * b + c) / 2 + u * (-a + 3 * b - 3 * c + d) / 6));
}
inline double where(const double* t, int n, double target, int& j) noexcept {
    while (j < n - 2 && t[j + 1] <= target)
        ++j;
    return j + clamp((target - t[j]) / (t[j + 1] - t[j]), 0., 1.);
}
inline double median(double* x, int n) noexcept {
    if (n < 32)
        std::sort(x, x + n);
    else
        std::nth_element(x, x + n / 2, x + n);
    if (n % 2) return x[n / 2];
    return .5 * (x[n / 2] + *std::max_element(x, x + n / 2));
}

// Solve a tiny SPD normal system, overwriting b. Only the lower triangle is used.
template <int D> bool solve(double (&a)[D][D], double (&b)[D]) noexcept {
    for (int i = 0; i < D; i++) {
        for (int j = 0; j <= i; j++) {
            double v = a[i][j];
            for (int k = 0; k < j; k++)
                v -= a[i][k] * a[j][k];
            if (i == j) {
                if (!(v > 0)) return false;
                a[i][i] = 1. / std::sqrt(v);
            } else
                a[i][j] = v * a[j][j];
        }
        for (int j = 0; j < i; j++)
            b[i] -= a[i][j] * b[j];
        b[i] *= a[i][i];
    }
    for (int i = D - 1; i >= 0; i--) {
        for (int j = i + 1; j < D; j++)
            b[i] -= a[j][i] * b[j];
        b[i] *= a[i][i];
    }
    return true;
}

template <int D> struct Normal {
    double a[D][D]{}, b[D]{};
    void add(const double (&v)[D], double e) noexcept {
        for (int j = 0; j < D; j++) {
            b[j] += v[j] * e;
            for (int k = 0; k <= j; k++)
                a[j][k] += v[j] * v[k];
        }
    }
    bool calculate() noexcept { return solve(a, b); }
};

// Left half and center tap of firwin(65,16600,fs=48000,window=("kaiser",6.5)).
constexpr double LP[] = {
    3.806432144513118e-05,  -0.00016749392427157603, 0.00019418662534088476, 7.506884250104267e-05,
    -0.00053751545582627,   0.0006912142536374297,   -5.684383572017236e-05, -0.0011287409611809263,
    0.0017396890597920296,  -0.0006575061338456298,  -0.0018191135721955987, 0.0035563610417447948,
    -0.0021790246284395074, -0.002271814833310344,   0.006262604103473662,   -0.005209539735872827,
    -0.0018674727891509586, 0.009802492233238978,    -0.010472359349885269,  0.0003836575072096386,
    0.013896095671656962,   -0.018971597060298686,   0.006111841582434697,   0.0180546093763323,
    -0.03274046257964108,   0.018777228587300535,    0.021664964225169003,   -0.05865362934837282,
    0.05081114048970377,    0.02412644943403824,     -0.1468610050414735,    0.26156816764309365,
    0.6916805685027448};
void shortEdge(const double* raw, int n, double* out) noexcept {
    const int m = min(n, 512) - 32;
    const auto d = raw + n - m - 32;
    // Consecutive sliding dot products differ by the entering and leaving sample.
    double gram[32][32], rhs[32];
    for (int lag = 0; lag <= 32; lag++) {
        double v = dot(d, d + lag, m);
        for (int j = 0; j <= 32 - lag; j++) {
            const int i = j + lag;
            if (i == 32) {
                if (j < 32) rhs[j] = v;
                break;
            }
            gram[i][j] = v;
            v += d[i + m] * d[j + m] - d[i] * d[j];
        }
    }
    double trace = 0;
    for (int i = 0; i < 32; i++)
        trace += gram[i][i];
    for (int i = 0; i < 32; i++)
        gram[i][i] += .0002 * trace / 32 + 1.e-15;
    if (!solve(gram, rhs)) std::fill_n(rhs, 32, 0.);
    double data[H + 64];
    for (int i = 0; i < H + 32; i++)
        data[i] = raw[abs(n - H - 32 + i)];
    const double limit = 1.6 * maxabs(raw + n - 96, 96);
    for (int j = 0; j < 32; j++) {
        const double v = dot(data + H + j, rhs, 32);
        if (!std::isfinite(v) || abs(v) > limit) {
            std::fill(data + H + 32 + j, data + H + 64, data[H + 31 + j]);
            break;
        }
        data[H + 32 + j] = v;
    }
    for (int i = 0; i < H; i++)
        out[i] = LP[32] * data[i + 32];
    for (int k = 0; k < 32; k++)
        for (int i = 0; i < H; i++)
            out[i] += LP[k] * (data[i + k] + data[i + 64 - k]);
}
int span(const double* raw, int m) noexcept {
    double p = maxabs(raw, m);
    if (p < 1.e-10) return 0;
    for (int j = m - 1, quiet = 0; j >= 0; j--) {
        quiet = abs(raw[j]) < .018 * p ? quiet + 1 : 0;
        if (quiet == 64) return m - j - 64;
    }
    return m;
}

// Fixed-size real FFT. Bit-reversed packed even/odd inputs, then radix-two
// complex butterflies. No runtime plan creation or external library workspace.
struct Spectrum {
    static constexpr int M = FFT / 2;
    dsp::Radix2<M> fft;
    C z[M];
    double mag[M + 1]{};
    int run(const double* x, int n) noexcept {
        const double scale = TAU / (n - 1);
        for (int j = 0; j < M; j++) {
            int i = fft.reverse[j] * 2;
            double a = i < n ? x[i] * (.5 - .5 * std::cos(scale * i)) : 0.;
            double b = i + 1 < n ? x[i + 1] * (.5 - .5 * std::cos(scale * (i + 1))) : 0.;
            z[j] = {a, b};
        }
        fft.forward(z, M);
        mag[0] = abs(z[0].real() + z[0].imag());
        mag[M] = abs(z[0].real() - z[0].imag());
        for (int i = 1; i < M; i++) {
            const C y = fft.realBinTwice(z, M, i);
            mag[i] = .5 * std::sqrt(energy(y));
        }
        return int(std::max_element(mag, mag + M + 1) - mag);
    }
};

struct Proposal {
    double f = 0, q = 0;
    int gcd = 1;
};
Proposal candidates(const double* mag, int n) noexcept {
    constexpr int L = int(2200. * FFT / SR);
    const double peak = *std::max_element(mag, mag + L);
    if (peak < 1.e-5 * n) return {};
    double hz[L / 2], power[L / 2], total = 0;
    int m = 0;
    for (int i = 1; i < L - 1; i++) {
        if (!(mag[i] > mag[i - 1] && mag[i] >= mag[i + 1] && mag[i] > .06 * peak && i * SR / FFT > 55.))
            continue;
        const double a = std::log(max(1e-15, mag[i - 1])), b = std::log(max(1e-15, mag[i])),
                     c = std::log(max(1e-15, mag[i + 1]));
        hz[m] = (i + .5 * (c - a) / max(2 * b - a - c, 1e-9)) * SR / FFT;
        power[m] = std::pow(mag[i], 1.4);
        total += power[m++];
    }
    if (m < 2) return {};
    double best = 0, chosen = 0;
    for (int i = 0; i < m; i++)
        for (int div = 1; div <= 9; div++) {
            double f = hz[i] / div;
            if (f < 63 || f > 515) continue;
            double sum = 0;
            for (int j = 0; j < m; j++) {
                double k = max(std::nearbyint(hz[j] / f), 1.);
                double d = (hz[j] - k * f) / max(.10 * f, .02 * hz[j]);
                sum += std::exp(-.5 * d * d) / (1. + .05 * k) * power[j];
            }
            if (sum > best) {
                chosen = f;
                best = sum;
            }
        }
    if (!chosen || best < .38 * total) return {};
    double a = 0, b = 0;
    int gcd = 0, last = 0, count = 0;
    for (int j = 0; j < m; j++) {
        int k = max(rintEven(hz[j] / chosen), 1);
        double d = (hz[j] - k * chosen) / max(.10 * chosen, .02 * hz[j]);
        if (abs(d) >= 1.8 || k > 12) continue;
        double w = std::exp(-.5 * d * d) * power[j];
        a += w * hz[j] / k;
        b += w;
        gcd = std::gcd(gcd, k);
        if (last != k) {
            count++;
            last = k;
        }
    }
    return count >= 2 ? Proposal{a / b, best / total, gcd} : Proposal{};
}

// Short acquisition windows can have any length. Test their original DFT
// grid, including bin 0. The triangle inequality often proves support early.
bool hasLow(const double* x, int n) noexcept {
    double v[1280], bound = 0, low = 0, high = 0;
    for (int j = 0; j < n; j++) {
        v[j] = x[j] * (.5 - .5 * std::cos((TAU / (n - 1)) * j));
        bound += abs(v[j]);
    }
    const int cutoff = max(1, int(2200 * n / SR));
    for (int k = 0; k <= n / 2; k++) {
        C w = cis((-TAU / n) * k), phase = 1., sum = 0.;
        for (int j = 0; j < n; j++) {
            sum += v[j] * phase;
            phase = mul(phase, w);
        }
        if (k < cutoff) {
            low = max(low, energy(sum));
            if (low >= sq(.04 * bound)) return true;
        } else {
            high = max(high, energy(sum));
            if (low < sq(.04) * high) return false;
        }
    }
    return true;
}

Proposal quick(const double* x, int n) noexcept {
    if (n < 160 || dot(x, x, n) < 1.e-9) return {};
    const int a = rintEven(SR / 785.), b = min({int(SR / 63.), int(.75 * n), n - 64});
    if (b <= a) return {};
    double d[1280], s[1281]{}, sim[768], avg = mean(x, n);
    for (int i = 0; i < n; i++) {
        d[i] = x[i] - avg;
        s[i + 1] = s[i] + sq(d[i]);
    }
    for (int j = a - 1; j <= b + 1; j++)
        sim[j] = 2 * dot(d, d + j, n - j) / max(1e-12, s[n - j] + s[n] - s[j]);
    double best = 0;
    for (int j = a; j <= b; j++)
        if (sim[j] >= sim[j - 1] && sim[j] > sim[j + 1]) best = max(best, sim[j]);
    if (best < .84) return {};
    int first = a;
    while (first <= b && !(sim[first] >= sim[first - 1] && sim[first] > sim[first + 1] &&
                           sim[first] >= max(.84, best - .045)))
        first++;
    double lag = first;
    for (int it = 0; it < 3; it++) {
        double num = 0, den = 0;
        for (int i = first + 3; i < n; i++) {
            double p = i - lag, dx = cubic(d, n, p + .5) - cubic(d, n, p - .5);
            num += (d[i] - cubic(d, n, p)) * dx;
            den += dx * dx;
        }
        lag -= clamp(num / max(den, 1e-12), -.7, .7);
    }
    double err = 0, power = 0;
    for (int i = first + 3; i < n; i++) {
        double ref = cubic(d, n, i - lag);
        err += sq(d[i] - ref);
        power += sq(d[i]) + sq(ref);
    }
    const double q = 1. - err / max(power, 1e-12);
    return q >= .84 ? Proposal{SR / lag, q, 1} : Proposal{};
}

struct Analysis {
    Spectrum spectrum;
    Proposal candidate{};
    int peak = 0;
    double low[N], grad[N], t[N], basis[N][3], integral[N][3], law[N];
    C tone[N], demod[24][16];

    // Two-turn recurrence, quadratic frequency and six bounded Gauss-Newton
    // updates. The convolution is written as taps over the contiguous output.
    double trajectory(const double* x, int n, double seed, double* out) noexcept {
        constexpr int half = 96;
        int m = n - 2 * half;
        double kernel[half + 1], fc = min(6 * seed, 1550.) * 2. / SR;
        kernel[0] = fc;
        double scale = fc;
        for (int i = 1; i <= half; i++) {
            kernel[i] = std::sin(std::numbers::pi * fc * i) / (std::numbers::pi * i) *
                        (.54 + .46 * std::cos(std::numbers::pi * i / half));
            scale += 2. * kernel[i];
        }
        for (double& v : kernel)
            v /= scale;
        for (int j = 0; j < m; j++)
            low[j] = x[j + half] * kernel[0];
        for (int i = 1; i <= half; i++)
            for (int j = 0; j < m; j++)
                low[j] += kernel[i] * (x[j + half - i] + x[j + half + i]);
        grad[0] = low[1] - low[0];
        for (int j = 1; j < m - 1; j++)
            grad[j] = .5 * (low[j + 1] - low[j - 1]);
        grad[m - 1] = low[m - 1] - low[m - 2];
        double sum[3]{};
        for (int j = 0; j < n; j++) {
            double u = (j - (n - 1) * .5) * (2. / N);
            basis[j][0] = 1.;
            basis[j][1] = u;
            basis[j][2] = u * u;
            for (int k = 0; k < 3; k++)
                integral[j][k] = (sum[k] += basis[j][k]);
        }
        double c[3] = {seed, 0, 0}, quality = 0;
        auto get = [&](const double* b) { return c[0] * b[0] + c[1] * b[1] + c[2] * b[2]; };
        for (int it = 0; it < 6; it++) {
            for (int i = 0; i < m; i++)
                t[i] = get(integral[i + half]);
            int start = 0;
            while (start < m && t[start] - t[0] < SR)
                start++;
            if (m - start < max(128., .55 * SR / seed)) return 0.;
            Normal<3> normal;
            double err = 0, power = 0;
            int j = 0;
            for (int i = start; i < m; i++) {
                while (j < m - 2 && t[j + 1] <= t[i] - SR)
                    ++j;
                double gap = t[j + 1] - t[j], a = (t[i] - SR - t[j]) / gap;
                double past = low[j] + a * (low[j + 1] - low[j]), e = low[i] - past;
                double delta = (grad[j] + a * (grad[j + 1] - grad[j])) / gap;
                double jac[3];
                for (int k = 0; k < 3; k++)
                    jac[k] = delta * (integral[i + half][k] - integral[j + half][k] -
                                      a * (integral[j + half + 1][k] - integral[j + half][k]));
                normal.add(jac, e);
                err += e * e;
                power += sq(past) + sq(low[i]);
            }
            quality = 1. - err / max(power, 1e-14);
            const double reg = max(1., sq(sq(2 * SR / seed / m)));
            const double prior[] = {1e-6, .002 * reg, .008 * reg};
            const double weight = normal.a[0][0];
            for (int k = 0; k < 3; k++) {
                double p = weight * prior[k];
                normal.a[k][k] += p + 1e-14;
                normal.b[k] -= p * (c[k] - (k ? 0 : seed));
            }
            if (!normal.calculate()) return 0.;
            for (int k = 0; k < 3; k++)
                c[k] += clamp(normal.b[k], -.07 * seed, .07 * seed);
            if (maxabs(normal.b, 3) < 1e-6) break;
            for (int i = 0; i < n; i++)
                if (abs(get(basis[i]) / seed - 1.) > .22) return 0.;
        }
        for (int i = 0; i < n; i++)
            out[i] = clamp(get(basis[i]), 55., 540.);
        return quality;
    }

    void phase(const double* path, int n) noexcept {
        double s = 0;
        for (int i = 0; i < n; i++) {
            t[i] = s / SR;
            s += path[i];
        }
    }
    double agreement(const double* x, int n, int lo, int turns, double floor) noexcept {
        int j = 0;
        double dotp = 0, power = 0;
        for (int i = lo; i < n; i++) {
            double z = cubic(x, n, where(t, n, t[i] - turns, j));
            dotp += z * x[i];
            power += sq(z) + sq(x[i]);
        }
        return 2. * dotp / (floor > 0 ? max(power, floor) : power - floor);
    }
    double confirm(const double* x, int n, const double* path) noexcept {
        phase(path, n);
        int i = 0;
        while (i < n && t[i] < 1.)
            i++;
        return n - i >= 64 ? agreement(x, n, i, 1, 1e-14) : 0.;
    }
    Proposal lone(const double* x, int n) noexcept {
        if (n < 192 || maxabs(x, n) < 1e-6) return {};
        double f = peak * SR / FFT, power = dot(x, x, n), q = 0;
        if (f < 60 || f > 1005 || n * f / SR < 1.3) return {};
        for (int i = 0; i < n; i++)
            t[i] = (i - .5 * n) * (TAU / SR);
        for (int pass = 0; pass < 3; pass++) {
            Normal<2> m;
            for (int i = 0; i < n; i++) {
                const C w = tone[i] = cis(f * t[i]);
                m.add({w.real(), -w.imag()}, x[i]);
            }
            if (!m.calculate()) return {};
            C coeff{m.b[0], m.b[1]};
            Normal<3> slope;
            double error = 0;
            for (int i = 0; i < n; i++) {
                C w = tone[i], fit = mul(w, coeff);
                double e = x[i] - fit.real();
                error += e * e;
                slope.add({w.real(), -w.imag(), -t[i] * fit.imag()}, e);
            }
            q = 1. - error / power;
            if (q < .80 || !slope.calculate()) return {};
            f += slope.b[2];
        }
        return f >= 63 && f <= 1000 && q >= .955 ? Proposal{f, q, 1} : Proposal{};
    }

    bool vote(const double* x, int n, double* prior) noexcept {
        double avg = mean(prior, n);
        if (avg * n / SR < 3.7) return false;
        const int h = min(15, int(3100. / avg));
        double s[3]{};
        for (int i = 0; i < n; i++) {
            double u = -1. + i * (2. / (n - 1));
            basis[i][0] = 1.;
            basis[i][1] = u;
            basis[i][2] = u * u - 1. / 3.;
            for (int k = 0; k < 3; k++) {
                s[k] += basis[i][k];
                integral[i][k] = (s[k] - basis[i][k]) * (TAU / SR);
            }
            law[i] = prior[i];
        }
        double spread = 0;
        for (int pass = 0; pass < 2; pass++) {
            double acc = 0;
            for (int i = 0; i < n; i++) {
                acc += law[i];
                t[i] = (acc - law[i]) / SR;
            }
            int count = min(24, int(4. * t[n - 1]));
            double spacing = (t[n - 1] - 2.) / (count - 1);
            double moments[24][3]{}, levels[24][15]{}, maxLevel = 0, orderLevel[15]{};
            // A truncated centered Hann is 1 + cos(pi*(t-c)). For a center c
            // and order k, evaluate prefix differences at orders k, k-1/2
            // and k+1/2. The support still spans exactly [c-1, c+1].
            double weightSum[24]{};
            C totals[32]{}, angular[4]{};
            double constant[4]{};
            int left = 0, right = 0;
            auto capture = [&](int j, double sign) {
                const C z = cis(-std::numbers::pi * (1. + j * spacing));
                for (int k = 0; k < 4; k++) {
                    double v = sign * (constant[k] + conjmul(z, angular[k]).real());
                    if (k < 3)
                        moments[j][k] += v;
                    else
                        weightSum[j] += v;
                }
                for (int k = 0; k < h; k++) {
                    int m = 2 * k + 2;
                    demod[j][k] +=
                        sign * (totals[m] + .5 * (mul(z, totals[m - 1]) + conjmul(z, totals[m + 1])));
                }
            };
            for (int j = 0; j < count; j++)
                std::fill_n(demod[j], h, C{});
            for (int i = 0; i < n; i++) {
                while (left < count && left * spacing <= t[i])
                    capture(left++, -1.);
                while (right < count && 2. + right * spacing <= t[i])
                    capture(right++, 1.);
                C w = cis(-std::numbers::pi * t[i]), w2 = mul(w, w), w4 = mul(w2, w2);
                C z[4]{1., w, w2, mul(w2, w)};
                double v = x[i] * law[i];
                for (int k = 0; k <= 2 * h + 1; k += 4) {
                    for (int l = 0; l < 4; l++) {
                        totals[k + l] += v * z[l];
                        z[l] = mul(z[l], w4);
                    }
                }
                for (int k = 0; k < 4; k++) {
                    double v = law[i] * (k == 3 ? 1. : integral[i][k]);
                    constant[k] += v;
                    angular[k] += v * w;
                }
            }
            while (right < count)
                capture(right++, 1.);
            for (int j = 0; j < count; j++) {
                if (weightSum[j] <= 0) return false;
                for (double& u : moments[j])
                    u /= weightSum[j];
                for (int k = 0; k < h; k++) {
                    double v = levels[j][k] = std::sqrt(energy(demod[j][k])) / weightSum[j];
                    maxLevel = max(maxLevel, v);
                    orderLevel[k] = max(orderLevel[k], v);
                }
            }
            Normal<3> normal;
            int good = 0;
            double scatter[24];
            for (int j = 1; j < count; j++) {
                int used = 0;
                double delta[15];
                for (int k = 0; k < h; k++) {
                    double a = min(levels[j][k], levels[j - 1][k]);
                    if (a > .038 * maxLevel && a > .25 * orderLevel[k])
                        delta[used++] = std::arg(conjmul(demod[j - 1][k], demod[j][k])) / (k + 1);
                }
                if (used < 4) continue;
                double step = median(delta, used), design[3];
                for (int k = 0; k < 3; k++)
                    design[k] = moments[j][k] - moments[j - 1][k];
                normal.add(design, step);
                for (int k = 0; k < used; k++)
                    delta[k] = abs(delta[k] - step);
                scatter[good++] = median(delta, used) / (TAU * spacing);
            }
            if (good < 5) return false;
            double base = normal.a[0][0];
            normal.a[0][0] += .0001 * base;
            normal.a[1][1] += .001 * base;
            normal.a[2][2] += .003 * base;
            if (!normal.calculate()) return false;
            double step = 0.;
            for (int i = 0; i < n; i++) {
                double v = dot(basis[i], normal.b, 3);
                if (abs(v) / law[i] > .065) return false;
                law[i] += v;
                step = max(step, abs(v));
            }
            spread = median(scatter, good) * 1.4826 * 1200. / std::log(2.);
            if (step < 1.e-5) break;
        }
        for (int i = 0; i < n; i++)
            if (law[i] < 55. || law[i] > 540.) return false;
        const double trust = 1. / (1. + sq(spread / 20.));
        for (int i = 0; i < n; i++)
            prior[i] += trust * (law[i] - prior[i]);
        return true;
    }

    int retain(const Frame& f, const double* x, int n) noexcept {
        if (n < 4 * H || f.oldLen < 3 * H) return false;
        double first = f.fit[n - H], last = f.path[f.oldLen - 1];
        if (first < 1.15 * last) return false;
        int m = min(f.oldLen, n - H);
        for (int i = 0; i < m; i++)
            law[i] = f.fit[n - m - H + i] / f.path[f.oldLen - m + i];
        auto [multiple, denom] = aliases(1., median(law, m));
        if (denom != 1 || abs(first / last / multiple - 1.) >= .15) return false;
        for (int i = n - H; i < n; i++)
            if (f.fit[i] < 55. * multiple) return false;
        phase(f.fit, n);
        if (t[n - H] < multiple) return false;
        double coarse = agreement(x, n, n - H, 1, -1.e-16),
               fine = agreement(x, n, n - H, multiple, -1.e-16);
        if (coarse >= .70 || fine <= .55 || fine <= coarse + .15) return false;
        return multiple;
    }
    Proposal detect(Frame& f, const double* x, int n, bool recent) noexcept {
        f.fitLen = 0;
        f.repeat = 0;
        f.retained = false;
        peak = 0;
        candidate = {};
        if (n < 1280) {
            Proposal p = quick(x, n);
            if (p.f && p.q >= (n * p.f / SR < 2. ? .98 : .93)) {
                f.repeat = p.q;
                if (n >= 3 * H) peak = spectrum.run(x, n);
                return hasLow(x, n) ? p : Proposal{};
            }
        }
        if (n < 192) return {};
        peak = spectrum.run(x, n);
        if (n >= 3 * H) candidate = candidates(spectrum.mag, n);
        if (candidate.f) {
            double periodic = trajectory(x, n, candidate.f, f.fit);
            if (periodic >= .3) {
                f.repeat = confirm(x, n, f.fit);
                if (f.repeat >= (f.live ? .32 : .55)) {
                    f.fitLen = n;
                    if (n < 1280 && !hasLow(x, n)) return {};
                    vote(x, n, f.fit);
                    const int multiple = (f.live && !recent) ? retain(f, x, n) : 0;
                    if (multiple) {
                        f.retained = true;
                        for (int i = 0; i < n; i++)
                            f.fit[i] /= multiple;
                    }
                    return {f.fit[n - H], min(periodic, candidate.q), candidate.gcd};
                }
            }
        }
        auto p = lone(x, n);
        if (p.f) f.repeat = p.q;
        return p;
    }
};

struct NoteReader {
    bool active = false;
    double last = 0, position = 0, velocity = 0, uncertain = 0;
    double read(const Frame& f) noexcept {
        double hz = mean(f.frequency), now = hz * f.gcd, half = now, revised = 0;
        if (f.fitLen) {
            int span = min(rintEven(.5 * SR / hz), f.fitLen - H);
            half = mean(f.fit + f.fitLen - span - H) * f.gcd;
            if (f.fitLen >= 2 * H) revised = mean(f.fit + f.fitLen - 2 * H) * f.gcd;
        }
        double x = 1200. * std::log2(now), y = 1200. * std::log2(half);
        if (!active || abs(last - x) > 150.) {
            position = x;
            velocity = uncertain = 0;
        } else {
            double e = revised ? abs(1200. * std::log2(revised) - last) : 0.;
            uncertain = max(.8 * uncertain, e);
            double q = clamp((uncertain - 5.) / 15., 0., 1.);
            double prediction = position + velocity, mismatch = y - prediction;
            position = (1. - q) * x + q * (prediction + .42 * mismatch);
            velocity = .55 * velocity + .1 * mismatch;
        }
        active = true;
        last = x;
        return std::exp2(position / 1200.);
    }
};

double range(const double* x, int n) noexcept {
    auto [a, b] = std::minmax_element(x, x + n);
    return *b - *a;
}
double deviation(const double* x, int n) noexcept {
    double avg = mean(x, n), v = 0;
    for (int i = 0; i < n; i++)
        v += sq(x[i] - avg);
    return std::sqrt(v / n);
}
struct Cycle {
    double center = 0, amp = 0, noise = 0;
};
Cycle cycle(const double* x, int n) noexcept {
    if (n < 23 || range(x, n) > 240.) return {};
    constexpr double tick = H / SR;
    double avg = mean(x, n), power = 0;
    for (int j = 0; j < n; j++)
        power += sq(x[j] - avg);
    power /= n;
    if (power < 49) return {};
    double best = std::numeric_limits<double>::infinity(), coeff[4]{};
    for (double hz = 3.5; hz < 9.26; hz += .25) {
        double span = hz * (n - 1) * tick;
        if (span < .94) continue;
        Normal<4> normal;
        for (int j = 0; j < n; j++) {
            double u = -.5 + j * (1. / (n - 1));
            C w = cis(TAU * hz * ((n - 1) * tick * u));
            normal.add({1., w.real(), w.imag(), u}, x[j] - avg);
        }
        const auto old = normal;
        if (!normal.calculate()) continue;
        double mse = max(0., power - dot(old.b, normal.b, 4) / n);
        if (mse < best) {
            best = mse;
            std::copy_n(normal.b, 4, coeff);
        }
    }
    double amp = std::hypot(coeff[1], coeff[2]);
    if (!(8. < amp && amp < 106.) || best > .18 * power || abs(coeff[3]) > max(.48 * amp, 13.))
        return {};
    return {avg + coeff[0], amp, std::sqrt(best)};
}
bool landed(const double* x, int n) noexcept {
    const auto p = x + n;
    if (deviation(p - 10, 10) > 4. || range(p - 10, 10) > 14.) return false;
    Cycle c = cycle(x, n - 10);
    if (c.amp && abs(mean(p - 10, 10) - c.center) > 1.2 * c.amp + max(8., 3. * c.noise)) return true;
    if (deviation(p - 16, 16) > 4. || range(p - 16, 16) > 15.) return false;
    return !cycle(x, n).amp || deviation(p - 16, 16) < 3. || deviation(p - min(21, n), min(21, n)) < 4.;
}

// All targets are immutable. A key or scale change selects a different row,
// even if automation visits a new key on every hop.
struct NoteSet {
    int notes[128]{};
    int count = 0;
    bool contains[12]{};

    constexpr NoteSet() = default;
    constexpr NoteSet(Scale scale, int tonic) {
        bool enabled[12]{};
        if (scale == Scale::Major) {
            for (int degree : {0, 2, 4, 5, 7, 9, 11})
                enabled[degree] = true;
        } else if (scale == Scale::Minor) {
            for (int degree : {0, 2, 3, 5, 7, 8, 10})
                enabled[degree] = true;
        }
        for (int i = 0; i < 12; ++i)
            contains[i] = scale == Scale::Chromatic || enabled[(i + 12 - tonic) % 12];
        for (int note = 0; note < 128; ++note)
            if (contains[note % 12]) notes[count++] = note;
    }
    int nearest(double midi) const noexcept {
        const int* above = std::lower_bound(notes, notes + count, midi);
        if (above == notes) return *above;
        // At an exact midpoint, select the lower note just as the ascending
        // note search does in the Python controller.
        if (above == notes + count || midi - above[-1] <= *above - midi) return above[-1];
        return *above;
    }
};

constexpr NoteSet chromatic(Scale::Chromatic, 0);
constexpr auto scales = [] {
    // Chromatic is independent of the key. The remaining rows are in C..B order.
    std::array<NoteSet, 24> rows{};
    for (int key = 0; key < 12; ++key) {
        rows[key] = NoteSet(Scale::Major, key);
        rows[key + 12] = NoteSet(Scale::Minor, key);
    }
    return rows;
}();

struct Tuning {
    const NoteSet* notes = &chromatic;
    double strength = 1.;
    double singingMs = -1., speechMs = -1., singingAlpha = 0., speechAlpha = 0.;

    bool set(const AutoSettings& settings) noexcept {
        auto valid = [](std::optional<double> ms) { return !ms || (std::isfinite(*ms) && *ms >= 0.); };
        if (settings.tonic < 0 || settings.tonic > 11 ||
            !(settings.strength >= 0. && settings.strength <= 1.) || !valid(settings.retuneMs) ||
            !valid(settings.singingRetuneMs) || !valid(settings.speechRetuneMs))
            return false;
        switch (settings.scale) {
        case Scale::Chromatic:
            notes = &chromatic;
            break;
        case Scale::Major:
            notes = &scales[settings.tonic];
            break;
        case Scale::Minor:
            notes = &scales[12 + settings.tonic];
            break;
        default:
            return false;
        }
        strength = settings.strength;
        auto update = [](double ms, double& previous, double& alpha) {
            if (ms == previous) return;
            previous = ms;
            alpha = ms == 0. ? 1. : -std::expm1(-1000. * (H / SR) / ms);
        };
        update(settings.singingRetuneMs.value_or(settings.retuneMs.value_or(14.)), singingMs,
               singingAlpha);
        update(settings.speechRetuneMs.value_or(settings.retuneMs.value_or(80.)), speechMs, speechAlpha);
        return true;
    }
};

struct Selector {
    int target = -1;
    double cents = 0;
    double select(double hz, const Tuning& tuning) noexcept {
        double midi = 69 + 12 * std::log2(hz / 440.);
        int nearest = tuning.notes->nearest(midi);
        // Keep the current note until ten cents beyond the midpoint.
        if (target < 0 || abs(midi - nearest) + .20 < abs(midi - target)) target = nearest;
        return 100. * (target - midi);
    }
    double smooth(double error, double alpha, const Tuning& tuning) noexcept {
        cents += alpha * (error * tuning.strength - cents);
        return cents;
    }
};

// WINDOW=round(.36/tick), SHORT=round(.235/tick), HOLD=round(.10/tick).
struct Corrector {
    static constexpr int Window = 68, Short = 44, Hold = 19;
    NoteReader reader;
    Selector inner;
    int n = 0, age = 0, ttl = 0, handoff = 0;
    double anchor = 0, limit = 0, glide = 0, heldStrength = 0, history[Window]{};
    struct Observation {
        double center = 0, trust = 0;
        bool jump = false;
    };
    void retain(int count) noexcept {
        std::memmove(history, history + n - count, count * sizeof(double));
        n = count;
    }
    Observation observe(double v) noexcept {
        if (n == Window) retain(Window - 1);
        history[n++] = v;
        const auto p = history + n;
        if (n == 1) return {v, .18};
        if (n >= 4 && abs(p[-3] - p[-4]) > 29. && range(p - 3, 3) < 14.) {
            retain(3);
            ttl = 0;
            return {mean(history, n), 1., true};
        }
        if (n >= 16 && range(history, n) > 35. && landed(history, n)) {
            retain(10);
            ttl = 0;
            return {mean(history, n), 1.};
        }
        Cycle c = cycle(history, n);
        if (!c.amp && n > Short) c = cycle(p - Short, Short);
        if (c.amp) {
            anchor = c.center;
            limit = 1.2 * c.amp + 10.;
            ttl = Hold;
            return {anchor, 1.};
        }
        if (ttl && abs(v - anchor) < limit) {
            --ttl;
            return {};
        }
        ttl = 0;
        int m = min(n, 6);
        double width = range(p - m, m);
        if (width < 19.) {
            double trust = min(1., m / 4.) / (1. + sq(sq(width / 10.)));
            double center = mean(p - m, m);
            if (n > 6 && abs(center - p[-7]) < 24.)
                trust /= 1. + sq(deviation(p - min(n, 15), min(n, 15)) / 12.);
            return {center, trust};
        }
        m = min(n, 26);
        if (n >= 12 && range(p - m, m) < 87. && abs(mean(p - m, 4) - mean(p - 4, 4)) < 31.)
            return {mean(p - m, m), .27};
        return {};
    }
    double update(double hz, Mode mode, const Tuning& tuning) noexcept {
        if (mode == Mode::Speech)
            return inner.smooth(inner.select(hz, tuning), tuning.speechAlpha, tuning);
        const double alpha = tuning.singingAlpha;
        const int last = inner.target;
        auto obs = observe(1200. * std::log2(hz / 440.));
        const double error =
            obs.trust > 0 ? inner.select(440. * std::exp2(obs.center / 1200.), tuning) : 0.;
        if (obs.jump || last != inner.target) {
            bool crossing = last >= 0 && abs(last - inner.target) == 1 && !obs.jump &&
                            glide * (inner.target - last) < 0.;
            handoff = crossing ? Hold : 0;
        }
        // Only a handoff rate-limits an already weighted offset. Its old
        // offsets and the new limit must use the same strength on a drop.
        // Elsewhere leave retuning symmetric. Track its effective strength
        // so a drop just BEFORE a crossing cannot strand a large offset.
        if (handoff && tuning.strength < heldStrength) {
            const double scale = tuning.strength / heldStrength;
            inner.cents *= scale;
            glide *= scale;
        }
        if (handoff || last < 0 || tuning.strength == 0.)
            heldStrength = tuning.strength;
        else
            heldStrength += obs.trust * alpha * (tuning.strength - heldStrength);
        const double old = glide;
        if (obs.trust > 0) {
            age = 0;
            const double start = inner.cents;
            double desired = inner.smooth(error, alpha, tuning);
            inner.cents = start + obs.trust * (desired - start);
        } else {
            age = min(Hold + 1, age + 1);
            if (age > Hold) inner.cents *= 1. - min(.055, alpha);
        }
        glide = inner.cents;
        if (handoff) {
            double lim = tuning.strength * max(4., alpha * 12.6);
            if (abs(glide - old) > lim) glide = old + std::copysign(lim, glide - old);
            handoff = max(int(glide != inner.cents), handoff - 1);
        }
        return glide;
    }
};

// A candidate nuisance tone must explain the *difference* after one warped
// turn, including interpolation of both its waveform and frequency derivative.
struct Cleaner {
    int j[N];
    double u[N], phase[N], diff[N], slope[N], alternate[N];
    C waves[N], mat[N];

    bool tracks(const double* x, const double* path, int order) noexcept {
        Normal<2> fit;
        double sum = 0;
        for (int i = 0; i < N; i++) {
            sum += path[i];
            C w = cis((TAU * order / SR) * (sum - path[i]));
            fit.add({w.real(), w.imag()}, x[i]);
        }
        const auto old = fit;
        return fit.calculate() && dot(fit.b, old.b, 2) > .995 * (dot(x, x, N) + 1e-24);
    }

    void clean(const double* x, const double* path, const double* revision, double* y,
               Spectrum& spectrum) noexcept {
        std::copy_n(x, N, y);
        double sum = 0;
        int start = 0;
        for (int i = 0; i < N; i++) {
            phase[i] = sum / SR;
            if (phase[i] < 1.) start = i + 1;
            sum += path[i];
        }
        const int m = N - start;
        if (m < H) return;
        int index = 0;
        auto difference = [&](const auto* s, int i) {
            return s[start + i] - ((1. - u[i]) * s[j[i]] + u[i] * s[j[i] + 1]);
        };
        for (int i = 0; i < m; i++) {
            double p = where(phase, N, phase[start + i] - 1., index);
            j[i] = min(int(p), N - 2);
            u[i] = p - j[i];
            diff[i] = difference(x, i);
        }
        double power = dot(diff, diff, m);
        if (power < 1e-4 * dot(x, x, N) + 1e-16) return;
        spectrum.run(diff, m);
        double* mag = spectrum.mag;
        double f = (std::max_element(mag + 1, mag + FFT / 2 + 1) - mag) * (SR / FFT);
        if (f < 65. || f > 4000.) return;
        double order = f / mean(path, N);
        if (abs(order - std::nearbyint(order)) < .12) return;
        for (int pass = 0; pass < 4; pass++) {
            Normal<2> fit;
            for (int i = 0; i < N; i++)
                waves[i] = cis(f * ((i - N / 2) * (TAU / SR)));
            for (int i = 0; i < m; i++) {
                C w = mat[i] = difference(waves, i);
                fit.add({w.real(), -w.imag()}, diff[i]);
            }
            if (!fit.calculate()) return;
            C amp{fit.b[0], fit.b[1]};
            double residual = 0;
            for (int i = 0; i < m; i++)
                residual += sq(diff[i] - mul(amp, mat[i]).real());
            if (residual > (pass == 0 ? .40 : .18) * power) return;
            if (pass == 3) {
                if (revision) {
                    double value = f / mean(path + N - H);
                    int k = rintEven(value);
                    if (k > 0 && abs(value - k) < .12) {
                        clean(x, revision, nullptr, alternate, spectrum);
                        if (tracks(alternate, revision, k)) {
                            std::copy_n(alternate, N, y);
                            return;
                        }
                    }
                }
                for (int i = 0; i < N; i++)
                    y[i] = x[i] - mul(amp, waves[i]).real();
                return;
            }
            for (int i = 0; i < N; i++)
                slope[i] = -mul(amp, waves[i]).imag() * ((i - N / 2) * (TAU / SR));
            Normal<3> change;
            for (int i = 0; i < m; i++) {
                C w = mat[i];
                change.add({w.real(), -w.imag(), difference(slope, i)}, diff[i] - mul(amp, w).real());
            }
            if (!change.calculate()) return;
            f += clamp(change.b[2], -SR / FFT, SR / FFT);
        }
    }
};

struct Coefficients {
    C a[K]{}, target[K]{};
    double trusted = 0;
};

// A real harmonic fit can be solved exactly as a Hermitian Toeplitz fit on
// [-h,h]. The unknowns are (conj(c_h)/2,...,0,c_1/2,...,c_h/2). The DC slot
// is constrained to zero by simultaneously solving for its inverse column.
// This keeps both initialization and workspace bounded, without materializing
// or factoring the dense 2h by 2h real normal matrix on voice acquisition.
struct Primer {
    static constexpr int D = 2 * K + 1;
    C r[D], rhs[D], answer[D], dc[D], border[D], tmp[D];
    bool solveCoefficients(int h) noexcept {
        int size = 2 * h + 1;
        double delta = r[0].real();
        answer[0] = rhs[0] / delta;
        dc[0] = 0;
        for (int m = 1; m < size; m++) {
            C beta = r[m];
            for (int j = 0; j < m - 1; j++)
                beta -= mul(r[j + 1], border[j]);
            beta /= delta;
            tmp[0] = beta;
            for (int j = 1; j < m; j++)
                tmp[j] = border[j - 1] - mul(beta, std::conj(border[m - j - 1]));
            std::copy_n(tmp, m, border);
            delta *= 1. - energy(beta);
            if (!(delta > 0.)) return false;
            C x = rhs[m], z = (m == h ? 1. : 0.);
            for (int j = 0; j < m; j++) {
                x -= conjmul(r[m - j], answer[j]);
                z -= conjmul(r[m - j], dc[j]);
            }
            x /= delta;
            z /= delta;
            for (int j = 0; j < m; j++) {
                answer[j] -= mul(x, border[j]);
                dc[j] -= mul(z, border[j]);
            }
            answer[m] = x;
            dc[m] = z;
        }
        if (!(dc[h].real() > 0.)) return false;
        C bias = answer[h] / dc[h];
        for (int j = h + 1; j < size; j++)
            answer[j] -= mul(bias, dc[j]);
        return true;
    }

    void prime(const Frame& f, double avg, Coefficients& bank) noexcept {
        int m = min(f.active, max(H, rintEven(1.6 * SR / avg)));
        if (m < H || m * avg < SR) return;
        const double* input = f.history + f.m - m;
        const int h = min(K, int(Top / avg));
        std::fill_n(r, 2 * h + 1, C{});
        std::fill_n(rhs, 2 * h + 1, C{});
        double Phi = 0, offset = 0;
        for (int i = 0; i < m; i++) {
            if (i == m - H) offset = Phi;
            C w = cis(Phi * (TAU / SR)), w2 = mul(w, w), w4 = mul(w2, w2);
            C z[4]{w, w2, mul(w2, w), w4};
            int k = 1;
            for (; k + 3 <= h; k += 4) {
                for (int l = 0; l < 4; l++) {
                    r[k + l] += z[l];
                    rhs[k + l + h] += std::conj(z[l]) * input[i];
                    z[l] = mul(z[l], w4);
                }
            }
            for (int l = 0; k + l <= h; l++)
                rhs[k + l + h] += std::conj(z[l]) * input[i];
            for (; k + 3 <= 2 * h; k += 4) {
                for (int l = 0; l < 4; l++) {
                    r[k + l] += z[l];
                    z[l] = mul(z[l], w4);
                }
            }
            for (int l = 0; k + l <= 2 * h; l++)
                r[k + l] += z[l];
            Phi += f.hz[max(0, i + H - m)];
        }
        r[0] = m + 2e-7 * m;
        for (int j = 0; j < h; j++)
            rhs[j] = std::conj(rhs[2 * h - j]);
        if (!solveCoefficients(h)) return;
        for (int k = 1; k <= h; k++)
            bank.a[k - 1] = bank.target[k - 1] = 2. * mul(answer[h + k], cis((offset * (TAU / SR)) * k));
    }
};

struct Change {
    int sample = H, k = 0;
    C value{};
};
struct Bank {
    Coefficients history;
    Primer primer;
    Cleaner cleaner;
    Matrix waves;
    Change event(double* residual, int n, double turns, double mass) noexcept {
        double power = dot(residual, residual, H);
        double trusted = history.trusted;
        if (power < .005 * mass && mass > 1.e-10) {
            history.trusted = min(3., trusted + H * turns);
            return {};
        }
        history.trusted = 0.;
        if (trusted < 1. || mass < 1e-10 || power < .01 * mass + 1e-14) return {};
        double best = 0;
        Change change;
        for (int k = 0; k < n; k++) {
            double aa = 0, ab = 0, bb = 0, ax = 0, bx = 0;
            for (int i = H - 1; i >= 0; i--) {
                C w = waves[i][k];
                double a = w.real(), b = -w.imag();
                aa += a * a;
                ab += a * b;
                bb += b * b;
                ax += a * residual[i];
                bx += b * residual[i];
                if (i > H - 48) continue;
                double det = aa * bb - ab * ab;
                if (det <= .02 * sq(aa + bb)) continue;
                double scale = 1. / max(det, 1.e-6);
                double re = (bb * ax - ab * bx) * scale, im = (aa * bx - ab * ax) * scale;
                double explained = ax * re + bx * im;
                if (explained > best || (explained == best && i < change.sample)) {
                    best = explained;
                    change = {i, k, {re, im}};
                }
            }
        }
        if (best < .92 * power || (H - change.sample) * (change.k + 1) * turns < 1.25) return {};
        return change;
    }
    void estimate(Frame& f, double avg, bool lastFallbackOnly) noexcept {
        int n = f.n = min(K, int(Top / avg) + 3);
        const double* input = f.signal + f.m - H;
        double gains[K], fade[K], norm = 0;
        C base[K], delta[K]{};
        for (int k = 0; k < n; k++) {
            gains[k] = ramp((Top - (k + 1) * avg) / (.12 * Top));
            fade[k] = ramp(((k + 1) * avg - 500.) / 700.);
            base[k] = history.a[k] * gains[k];
            norm += gains[k];
        }
        for (int k = 0; k < n; k++)
            gains[k] = .95 * gains[k] / norm;
        double phase = 0, residual[H], mass = 0;
        for (int i = 0; i < H; i++) {
            C w = cis(phase * (TAU / SR)), w2 = mul(w, w), w4 = mul(w2, w2);
            phase += f.hz[i];
            C z[4]{w, w2, mul(w2, w), w4};
            int k = 0;
            double p[4]{};
            for (; k + 3 < n; k += 4) {
                for (int l = 0; l < 4; l++) {
                    waves[i][k + l] = z[l];
                    p[l] += mul(base[k + l], z[l]).real();
                    z[l] = mul(z[l], w4);
                }
            }
            for (int l = 0; k + l < n; l++) {
                waves[i][k + l] = z[l];
                p[l] += mul(base[k + l], z[l]).real();
            }
            double prior = (p[0] + p[1]) + (p[2] + p[3]);
            mass += sq(input[i]) + sq(prior);
            residual[i] = input[i] - prior;
        }
        Change change = event(residual, min(n, int(4500. / avg)), avg / SR, mass);
        // A new event starts a hold in the pressure projector. Its complete
        // fallback is required even if this hop was eligible on entry.
        lastFallbackOnly = lastFallbackOnly && change.sample == H;
        const double decay = std::exp(-1000. / (4.5 * SR));
        // Forward substitution of the strictly lower triangular error kernel.
        // Its contribution at i depends only on the rank-n running correction.
        for (int i = 0; i < H; i++) {
            const C* w = waves[i];
            double prior = 0;
            for (int k = 0; k < n; k++)
                prior += mul(delta[k], w[k]).real() * gains[k];
            C step{};
            if (i >= change.sample) step = mul(change.value, w[change.k]);
            double err = residual[i] - step.real() - prior;
            for (int k = 0; k < n; k++) {
                delta[k] += std::conj(w[k]) * err;
                C z = mul(base[k] + delta[k] * gains[k], w[k]);
                C slow = (1. - decay) * conjmul(w[k], z) + decay * history.target[k];
                history.target[k] = slow;
                f.z[i][k] = z;
                // Never skip the coefficient recurrence or its final output.
                // The next hop seeds history.target from row H - 1.
                if (!lastFallbackOnly || i == H - 1)
                    f.fallback[i][k] = z + (mul(slow, w[k]) - z) * fade[k];
            }
            if (i >= change.sample) {
                f.z[i][change.k] += step;
                f.fallback[i][change.k] += step;
            }
        }
        for (int k = 0; k < n; k++) {
            C advance = cis((k + 1) * TAU * f.hz[H - 1] / SR);
            history.a[k] = mul(f.z[H - 1][k], advance);
            history.target[k] = mul(f.fallback[H - 1][k], advance);
        }
        std::fill(history.a + n, history.a + K, C{});
        std::fill(history.target + n, history.target + K, C{});
        for (int& v : f.freeze)
            v = max(0, v - 1);
        f.changed = change.sample < H;
        if (f.changed) f.freeze[change.k] = N / H;
    }
};
} // namespace

struct Front::State {
    explicit State(const AutoSettings& settings) {
        if (!tuning.set(settings)) throw std::invalid_argument("invalid Auto settings");
    }
    Tuning tuning;
    Analysis analysis{};
    Corrector correct;
    Mode mode = Mode::Manual;
    Bank bank{};
};

Front::Front(const AutoSettings& settings) : state(std::make_unique<State>(settings)) {}
Front::~Front() = default;
bool Front::setAutoSettings(const AutoSettings& settings) noexcept {
    return state->tuning.set(settings);
}
bool Front::dryAuto() const noexcept {
    return state->tuning.strength == 0.;
}
void Front::reset() noexcept {
    state->mode = Mode::Manual;
    state->correct = {};
    state->bank.history = {};
    state->analysis.peak = 0;
    state->analysis.candidate = {};
}
void Front::observe(Frame& f, const double* x) noexcept {
    if (f.m == N) {
        std::memmove(f.raw, f.raw + H, (N - H) * sizeof(double));
        std::memmove(f.history, f.history + H, (N - H) * sizeof(double));
    } else
        f.m += H;
    std::copy_n(x, H, f.raw + f.m - H);
    shortEdge(f.raw, f.m, f.history + f.m - H);
    f.active = span(f.raw, f.m);
    Proposal p = state->analysis.detect(f, f.raw + f.m - f.active, f.active, f.retained);
    f.quality = p.q;
    f.gcd = p.gcd;
    if (p.f && f.fitLen)
        std::copy_n(f.fit + f.fitLen - H, H, f.frequency);
    else
        std::fill_n(f.frequency, H, p.f);
}
double Front::peakHz() const noexcept {
    return state->analysis.peak * SR / FFT;
}
double Front::carrierProposal(const Frame& f, double old) noexcept {
    if (f.active < 5 * H || old * H < SR) return 0.;
    auto& a = state->analysis;
    const auto p = a.candidate;
    if (!p.f || max(p.f / old, old / p.f) > 1.07 || p.q < .70 || p.gcd != 1) return 0.;
    std::fill_n(a.law, f.active, p.f);
    return a.confirm(f.raw + f.m - f.active, f.active, a.law) >= .62 ? p.f : 0.;
}
void Front::controls(Frame& f, Mode mode) noexcept {
    if (mode != state->mode || !f.voiced) {
        state->correct = {};
        state->mode = mode;
    }
    f.note = f.target = 0.;
    if (mode == Mode::Manual) {
        if (f.voiced) f.note = mean(f.frequency) * f.gcd;
        return;
    }
    auto& c = state->correct;
    double cents = 0.;
    if (f.voiced) {
        f.note = c.reader.read(f);
        const auto& tuning = state->tuning;
        // A disallowed old target must not survive hysteresis or a singing
        // hold. Keep the pitch reader, observations and displacement intact.
        if (c.inner.target >= 0 && !tuning.notes->contains[c.inner.target % 12]) c.inner.target = -1;
        if (c.inner.target < 0 || tuning.strength == 0.) {
            c.inner.cents = c.glide = 0.;
            c.handoff = 0;
        }
        cents = c.update(f.note, mode, tuning);
        f.target = max(c.inner.target, 0);
    }
    std::fill_n(f.ratio, H, std::exp2(cents / 1200.));
}
void Front::resetVoice(Frame& f) noexcept {
    state->bank.history = {};
    std::fill_n(f.freeze, K, 0);
}
void Front::rebind(Frame& f, int a, int b) noexcept {
    auto& s = state->bank.history;
    remap(s.a, a, b);
    remap(s.target, a, b);
    remap(f.freeze, a, b);
    s.trusted = 0.;
}
void Front::source(Frame& f, bool lastFallbackOnly) noexcept {
    auto& bank = state->bank;
    double avg = mean(f.hz);
    if (!f.live && f.voiced) bank.primer.prime(f, avg, bank.history);
    if (f.m == N)
        bank.cleaner.clean(f.history, f.path, f.revisionLen ? f.revision : nullptr, f.signal,
                           state->analysis.spectrum);
    else
        std::copy_n(f.history, f.m, f.signal);
    bank.estimate(f, avg, lastFallbackOnly);
}
} // namespace convturn
