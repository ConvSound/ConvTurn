// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "pressure.hpp"
#include "pressure_kernels.hpp"
#include "pressure_coeff.hpp"
#include "dsp_math.hpp"

#include <cstring>

namespace convturn {
namespace {
using namespace pressure_taps;
constexpr int D = projection::turn, A = projection::anchors, Q = 24;
constexpr int MaxExtra = projection::maxExtra;
constexpr int Padded = N + MaxExtra + 32;
inline int rounded(double x) noexcept {
    return int(std::nearbyint(x));
}
inline double sq(double v) noexcept {
    return v * v;
}
inline double norm2(C c) noexcept {
    return sq(c.real()) + sq(c.imag());
}
// Avoid complex-finite fallback branches on the inner loops of the pressure model.
using dsp::prod;
inline void powers(C* row, int n, C step) noexcept {
    // Four interleaved recurrences keep the phase evaluation sample-local.
    C a = step, b = prod(a, step), c = prod(b, step), d = prod(b, b), stride = d;
    int k = 0;
    for (; k + 3 < n; k += 4) {
        row[k] = a;
        row[k + 1] = b;
        row[k + 2] = c;
        row[k + 3] = d;
        a = prod(a, stride);
        b = prod(b, stride);
        c = prod(c, stride);
        d = prod(d, stride);
    }
    for (; k < n; ++k) {
        row[k] = a;
        a = prod(a, step);
    }
}
inline double totalPower(const double* x, int n) noexcept {
    double v = 0;
    for (int i = 0; i < n; ++i)
        v += x[i] * x[i];
    return v;
}
inline double absmax(const double* x, int n) noexcept {
    double m = 0;
    for (int i = 0; i < n; ++i)
        m = std::max(m, std::abs(x[i]));
    return m;
}
inline double lerpAt(const double* x, double t, int m) noexcept {
    int j = std::clamp(int(t), 0, m - 2);
    return x[j] + std::clamp(t - j, 0., 1.) * (x[j + 1] - x[j]);
}
// A cursor handles both descending phase samples and ascending lag queries.
inline double findAt(double t, const double* grid, int m, int& j) noexcept {
    if (t <= grid[0]) return 0.;
    if (t >= grid[m - 1]) return m - 1.;
    while (j > 0 && grid[j] > t)
        --j;
    while (j < m - 2 && grid[j + 1] < t)
        ++j;
    return j + (t - grid[j]) / (grid[j + 1] - grid[j]);
}
inline void phaseOf(const double* hz, int m, double* phase) noexcept {
    double sum = 0.;
    for (int i = 0; i < m; ++i) {
        phase[i] = sum / SR;
        sum += hz[i];
    }
}
inline void phaseAfterSum(const double* hz, int m, double* phase) noexcept {
    double sum = 0.;
    for (int i = 0; i < m; ++i) {
        sum += hz[i];
        phase[i] = (sum - hz[i]) / SR;
    }
}

// ndimage.map_coordinates with order=5, mirror, or order=3, nearest.
// Prefilter once per signal by causal and anti-causal pole recursions.
// For nearest, SciPy extends both ends by twelve samples before filtering.
struct Spline {
    double b[Padded];
    int n;
    static constexpr double z5a = -0.430575347099973791851434783493520110;
    static constexpr double z5b = -0.043096288203264653822712376822550182;
    static constexpr double z3 = -0.267949192431122706472553658494127633;
    void pole(double z, bool edge) noexcept {
        double zn = std::pow(z, n - (edge ? 0 : 1));
        if (edge) {
            double lead = b[0], acc = b[0] + zn * b[n - 1], p = z;
            for (int i = 1; i < n && i < 64; ++i) {
                acc += p * (b[i] + zn * b[n - 1 - i]);
                p *= z;
            }
            b[0] = acc * z / (1. - zn * zn) + lead;
        } else {
            double acc = b[0] + zn * b[n - 1], p = z;
            for (int i = 1; i < n - 1 && i < 64; ++i) {
                acc += p * (b[i] + zn * b[n - 1 - i]);
                p *= z;
            }
            b[0] = acc / (1. - zn * zn);
        }
        for (int i = 1; i < n; ++i)
            b[i] += z * b[i - 1];
        b[n - 1] = edge ? b[n - 1] * z / (z - 1.) : (z * b[n - 2] + b[n - 1]) * z / (z * z - 1.);
        for (int i = n - 2; i >= 0; --i)
            b[i] = z * (b[i + 1] - b[i]);
    }
    void quintic(const double* x, int m) noexcept {
        n = m;
        double gain = (1. - z5a) * (1. - 1. / z5a) * (1. - z5b) * (1. - 1. / z5b);
        for (int i = 0; i < n; ++i)
            b[i] = x[i] * gain;
        pole(z5a, false);
        pole(z5b, false);
    }
    void cubic(const double* x, int m) noexcept {
        n = m + 24;
        double gain = (1. - z3) * (1. - 1. / z3);
        for (int i = 0; i < n; ++i)
            b[i] = gain * x[std::clamp(i - 12, 0, m - 1)];
        pole(z3, true);
    }
    double sample3(double q) const noexcept {
        int j = int(q) + 12;
        double t = q - int(q), v = 1. - t;
        double a = v * v * v / 6., d = t * t * t / 6., x = (4. + t * t * (3. * t - 6.)) / 6.;
        return a * b[j - 1] + x * b[j] + (1. - a - x - d) * b[j + 1] + d * b[j + 2];
    }
    double sample(double q) const noexcept {
        int j = int(q);
        double t = q - j, v = 1. - t;
        auto outer = [](double x) { return (x * x) * (x * x) * x / 120.; };
        auto middle = [](double x) {
            return (1. + x * (5. + x * (10. + x * (10. + x * (5. - 5. * x))))) / 120.;
        };
        auto inner = [](double x) { return (66. + x * x * (-60. + x * x * (30. - 10. * x))) / 120.; };
        double a = outer(v), c = inner(t), e = middle(t);
        double y = middle(v), d = inner(v), f = outer(t);
        if (j >= 2 && j + 3 < n)
            return a * b[j - 2] + y * b[j - 1] + c * b[j] + d * b[j + 1] + e * b[j + 2] + f * b[j + 3];
        auto at = [this](int i) { return b[i < 0 ? -i : i < n ? i : 2 * (n - 1) - i]; };
        return a * at(j - 2) + y * at(j - 1) + c * at(j) + d * at(j + 1) + e * at(j + 2) + f * at(j + 3);
    }
};

using Transforms = dsp::Transforms<D, 1024>;

template <int L>
void filter(const double* x, const double (&kernel)[L], double* out, int size) noexcept {
    dsp::convolve(x, kernel, L, out, size);
}
template <int L>
void centered(const double* x, int n, const double (&taps)[L], double* out, double* tmp) noexcept {
    constexpr int s = L / 2;
    for (int i = 0; i < s; ++i) {
        tmp[i] = x[s - i];
        tmp[n + s + i] = x[n - 2 - i];
    }
    std::copy_n(x, n, tmp + s);
    filter(tmp, taps, out, n);
}
template <class T> void box(const T* x, T* out, int n, int width) noexcept {
    int half = width / 2;
    T sum{};
    for (int i = 0; i < half; ++i)
        sum += x[i];
    for (int i = 0; i < n; ++i) {
        if (i + half < n) sum += x[i + half];
        if (i > half) sum -= x[i - half - 1];
        out[i] = sum * (1. / width);
    }
}
template <class T> void triangle(T* x, int n, int width) noexcept {
    T tmp[2 * H];
    box(x, tmp, n, width);
    box(tmp, x, n, width);
}

struct Sensors {
    alignas(64) double v[N], p[N], tmp[N + 192];
    void band(const double* x, int m) noexcept {
        int n = m - int(std::size(mid)) + 1;
        filter(x, mid, v, n);
        for (int i = 0; i < n; ++i)
            v[i] *= v[i];
    }
    double growth(const double* x, int m) noexcept {
        int n = m - int(std::size(mid)) + 1;
        if (n < 5 * H) return 0.;
        band(x, m);
        double old = mean(v + n - 5 * H, 3 * H), now = mean(v + n - 2 * H, 2 * H);
        return ramp(((now + 1.e-13) / (old + 1.e-13) - 2.) / 4.);
    }
    // Return the first confirmed event. -1 means no birth.
    int hits(int n, int period, double floor, double factor) noexcept {
        int imax = -1;
        for (int i = n - H; i < n; ++i) {
            int right = i - 104, left = right + 1 - period;
            if (imax < left) {
                imax = left;
                for (int j = left + 1; j <= right; ++j)
                    if (p[j] >= p[imax]) imax = j;
            } else if (p[right] >= p[imax])
                imax = right;
            if (p[i] > std::max(factor * p[imax], floor)) return i - (n - H);
        }
        return -1;
    }
    template <int L>
    int edge(int m, const double (&win)[L], int delay, int period, double floor,
             int start = 0) noexcept {
        int n = m - L + 1;
        for (int i = 0; i < m; ++i)
            v[i] *= v[i];
        filter(v, win, p, n);
        int i = hits(n, period, floor, 10.);
        if (i < start) return -1;
        int j = n - H + i;
        for (int a = j - 1; a >= j - 104; --a)
            if (p[a] < .1 * p[j]) {
                i += a + 1 - j;
                break;
            }
        return std::max(0, i - delay - 24);
    }
    int birth(const double* x, int m, int period) noexcept {
        int base = period + 104 + H;
        if (m < base) return -1;
        double level = totalPower(x + m - period, period) / period;
        int old = -1;
        if (m >= base + 224) {
            band(x, m);
            filter(v, energy, p, m - 224);
            int hit = hits(m - 224, period, .003 * level + 1.e-12, 32.);
            if (hit >= 0) old = std::max(0, hit - 112);
        }
        double floor = .01 * level + 1.e-12;
        if (m >= base + 208) {
            filter(x, ear, v, m - 160);
            int hit = edge(m - 160, longWin, longDelay, period, floor);
            if (hit >= 0) return hit;
        }
        if (old >= 0 || m < base + H + 25) return old;
        for (int s = 0; s < 2; ++s) {
            const double* c = sos + 6 * s;
            double u = 0., t = 0.;
            for (int i = 0; i < m; ++i) {
                double a = s ? v[i] : x[i], y = c[0] * a + u;
                u = c[1] * a - c[4] * y + t;
                t = c[2] * a - c[5] * y;
                v[i] = y;
            }
        }
        return edge(m, shortWin, shortDelay, period, floor, H - (longDelay - shortDelay));
    }
};

// Only signal-independent tables are shared. Their initialization is forced
// by the Projector constructor before the stream accepts any audio.
struct ProjectionTables {
    using Fold = projection::FoldTable;
    static constexpr int carriers = 8;
    projection::VisitWeights visits;
    Fold fold;
    double win[2 * D];
    C captured[Fold::components][carriers];

    ProjectionTables() noexcept {
        for (int i = 0; i < 2 * D; ++i)
            win[i] = .5 - .5 * std::cos(TAU * i / (2 * D - 1));
        for (int j = 0; j < Fold::components; ++j) {
            const double nu = j / Fold::offsets - Fold::bins / 2 + Fold::offset(j % Fold::offsets);
            for (int i = 0; i < carriers; ++i) {
                const double d = nu - (i + 1);
                captured[j][i] = cis(-Fold::alpha * d) * Fold::aperture(d);
            }
        }
    }

    static const ProjectionTables& shared() noexcept {
        static const ProjectionTables tables;
        return tables;
    }
};

struct Modulation {
    using Fold = projection::FoldTable;
    static constexpr int R = ProjectionTables::carriers;
    projection::FoldSolver solver;
    C coef[3][Fold::radius + 1], components[Fold::components];
    alignas(64) double turns[3][D], difference[2 * D];

    void read(const ProjectionTables& table, const double* phase, int m, const Spline& interp,
              Transforms& fft, C (&c)[A][K], double f) noexcept {
        const double end = phase[m - 1], span = end - phase[0];
        if (span <= 3.) return;
        int cursor = m - 2;
        for (int r = 0; r < 3; ++r) {
            for (int j = 0; j < D; ++j) {
                const double pos = end - double(r * D + j) / D;
                turns[r][j] = interp.sample(findAt(pos, phase, m, cursor));
            }
            fft.invert(turns[r]);
            for (int j = 0; j <= Fold::radius; ++j)
                coef[r][j] = fft.at(j);
        }
        for (int r = 0; r < 2; ++r)
            for (int j = 0; j < D; ++j)
                difference[r * D + j] = (turns[r + 1][j] - turns[r][j]) * table.win[r * D + j];
        fft.invert(difference, 2 * D);
        double power[Fold::centers], peak = 0.;
        for (int i = 0; i < Fold::centers; ++i) {
            const double pos = norm2(fft.at(2 * i, 2 * D));
            const double neg = norm2(fft.at(-2 * i, 2 * D));
            peak = std::max(peak, std::max(pos, neg));
            power[i] = .5 * (pos + neg);
        }
        for (auto& v : power)
            v = .025 + v / (peak + 1.e-16);

        // A failed factorization leaves the original closed-turn estimate intact.
        if (!solver.recover(table.fold, coef, power, components)) return;
        C carrier[R], reset[R];
        for (int i = 0; i < R; ++i) {
            carrier[i] = coef[0][i + 1];
            reset[i] = 2. * cis(-TAU * end * (i + 1));
        }
        for (int j = 0; j < Fold::components; ++j)
            for (int i = 0; i < R; ++i)
                carrier[i] -= prod(components[j], table.captured[j][i]);

        for (int h = 0; h < A; ++h) {
            const double a = end - phase[m - H + 16 * h + 15];
            const double available = ramp((span - 3.) / .25) * ramp((2.7 - a) / .6);
            if (!available) continue;
            C e[Fold::offsets];
            for (int j = 0; j < Fold::offsets; ++j)
                e[j] = cis(-TAU * a * Fold::offset(j));
            for (int i = 0; i < R; ++i) {
                const double blend = available * ramp((1180. - f * (i + 1)) / 550.);
                const int row = (Fold::centers + i) * Fold::offsets;
                C z = carrier[i];
                for (int j = 0; j < Fold::offsets; ++j)
                    z += prod(e[j], components[row + j]);
                c[h][i] += blend * (prod(reset[i], z) - c[h][i]);
            }
        }
    }
};

// Predictor of the lag residual, order 24. Only used by the interpolation
// dictionary. No predicted samples are copied to the output.
struct Continuation {
    double input[640], past[640 + MaxExtra], out[Q + MaxExtra], gram[Q][Q], rhs[Q];
    bool predict(const double* x, int size, int n) noexcept {
        int m = std::min(640, size);
        x += size - m;
        int len = m - Q;
        // Adjacent columns have the same dot products, apart from two ends.
        double trace = 0.;
        for (int j = 0; j <= Q; ++j) {
            double value = 0.;
            for (int k = 0; k < len; ++k)
                value += x[k] * x[k + j];
            for (int i = 0; i + j <= Q; ++i) {
                if (i) value += x[len + i - 1] * x[len + i - 1 + j] - x[i - 1] * x[i - 1 + j];
                if (i + j == Q) {
                    if (i < Q) rhs[i] = value;
                } else {
                    gram[i + j][i] = value;
                    if (!j) trace += value;
                }
            }
        }
        double reg = .0002 * trace / Q + 1.e-14;
        for (int i = 0; i < Q; ++i) {
            for (int j = 0; j <= i; ++j) {
                double v = gram[i][j];
                for (int k = 0; k < j; ++k)
                    v -= gram[i][k] * gram[j][k];
                gram[i][j] = j == i ? std::sqrt(v + reg) : v / gram[j][j];
            }
            for (int j = 0; j < i; ++j)
                rhs[i] -= gram[i][j] * rhs[j];
            rhs[i] /= gram[i][i];
        }
        for (int i = Q - 1; i >= 0; --i) {
            for (int j = i + 1; j < Q; ++j)
                rhs[i] -= gram[j][i] * rhs[j];
            rhs[i] /= gram[i][i];
        }
        int span = std::min(128, m);
        double cap = 1.5 * absmax(x + m - span, span) + 1.e-12;
        std::copy_n(x + m - Q, Q, out);
        for (int i = 0; i < n; ++i) {
            double v = 0.;
            for (int j = 0; j < Q; ++j)
                v += rhs[j] * out[i + j];
            if (!(std::abs(v) <= cap)) return false;
            out[i + Q] = v;
        }
        return true;
    }
    bool run(const double* x, const double* phase, int m, int n, double hz, const Spline& s) noexcept {
        int start = std::max(0, m - 640);
        while (start < m && phase[start] - 1. < phase[0])
            ++start;
        if (m - start < 72) return predict(x, m, n);
        int cursor = 0;
        for (int j = start; j < m + n; ++j) {
            double t = j < m ? phase[j] : phase[m - 1] + hz * (j - m + 1) / SR;
            past[j - start] = s.sample(findAt(t - 1., phase, m, cursor));
            if (j < m) input[j - start] = x[j] - past[j - start];
        }
        if (!predict(input, m - start, n)) return false;
        const double* p = past + (m - start);
        double limit = 2. * std::max(absmax(p, n), absmax(x + m - 128, 128)) + 1.e-12;
        for (int j = 0; j < n; ++j)
            if (!(std::abs(out[j + Q] += p[j]) <= limit)) return false;
        return true;
    }
};

struct Projector {
    Spline source, extended;
    Continuation continuation;
    Modulation mod;
    Transforms fft;
    const ProjectionTables& tables = ProjectionTables::shared();
    projection::QuinticGrid grid;
    alignas(64) double phase[Padded], wave[Padded], mix[D];
    C coef[A][K], seen[3][K];

    void bridge(const double* x, const double* path, int m, int n) noexcept {
        phaseOf(path, m, phase);
        const double centre = phase[m - H];
        for (int i = 0; i < m; ++i)
            phase[i] -= centre;
        const double end = phase[m - 1], lastHz = path[m - 1];
        const int extra = std::clamp(int(std::ceil(projection::seam * SR / lastHz)) + 5, 1, MaxExtra);
        source.quintic(x, m);
        const bool predicted = continuation.run(x, phase, m, extra, lastHz, source);
        const int total = predicted ? m + extra : m;
        double delta = 0.;
        if (predicted) {
            std::copy_n(x, m, wave);
            std::copy_n(continuation.out + Q, extra, wave + m);
            for (int j = 0; j < extra; ++j)
                phase[m + j] = end + (j + 1) * lastHz / SR;
            extended.quintic(wave, total);
        } else {
            int idx = m - 2;
            delta = x[m - 1] - source.sample(findAt(end - 1., phase, m, idx));
        }

        const auto& weights = tables.visits;
        const double first = phase[m - H + 15] - weights.offset[D - 1] - 1.;
        grid.prepare(phase, predicted ? extended.b : source.b, total, first);
        for (int h = 0; h < A; ++h) {
            const double a = phase[m - H + 16 * h + 15];
            int current = std::min(m - 1, total - 2), next = total - 2, prev = m - 2;
            for (int j = 0; j < D; ++j) {
                const double pos = a - weights.offset[j], tail = pos + 1. - end;
                const double now = grid.read(current, pos);
                const auto w = weights.at(j, tail);
                if (!w.u) {
                    mix[j] = now;
                    continue;
                }
                const double more = !predicted && tail > 0. ? now + delta : grid.read(next, pos + 1.);
                const double full = ramp((pos - 1. - phase[0]) / .16);
                if (!full) {
                    mix[j] = now + w.u * (more - now);
                    continue;
                }
                const double old = grid.read(prev, pos - 1.);
                mix[j] =
                    now + (w.b * full + w.u * (1. - full)) * (more - now) + w.c * full * (old - now);
            }
            // Reuse this row immediately, without storing all 16 turn grids.
            fft.invert(mix);
            const C step = cis(-TAU * a);
            C z = step;
            for (int i = 0; i < n; ++i) {
                coef[h][i] = 2. * prod(fft.at(i + 1), z);
                z = prod(z, step);
            }
        }
        // The modulation observations must use the unextended real waveform.
        mod.read(tables, phase, m, source, fft, coef, mean(path + m - H));
    }
    void survivors(const double* x, const double* path, int m, int n, int birth, double f,
                   bool* mask) noexcept {
        std::fill_n(mask, n, false);
        int edge = m - H + birth;
        if (edge < 112) return;
        phaseAfterSum(path, m, phase);
        double end = std::min(phase[edge] - .15, phase[edge - 112]);
        int count = std::min(3, int(end));
        if (count < 2) return;
        source.cubic(x, m);
        double power = 0.;
        for (int r = 0; r < count; ++r) {
            int cursor = m - 2;
            for (int j = 0; j < D; ++j) {
                double pos = findAt(end - double(j) / D - r, phase, m, cursor);
                mix[j] = source.sample3(pos);
            }
            power += totalPower(mix, D);
            fft.invert(mix);
            for (int i = 0; i < n; ++i)
                seen[r][i] = 2. * fft.at(i + 1);
        }
        double shift[3]{};
        for (int r = 1; r < count; ++r) {
            double denom = 1.e-18, delta = 0.;
            for (int i = 0; i < std::min(6, n) && f * (i + 1) < 1050.; ++i) {
                C diff = prod(seen[r][i], std::conj(seen[r - 1][i]));
                double mass = std::abs(diff) * (i + 1);
                delta += mass * std::arg(diff);
                denom += mass * (i + 1);
            }
            shift[r] = shift[r - 1] + std::clamp(delta / denom, -.12, .12);
        }
        double minimum = std::max(.0002 * power / (count * D), 1.e-16);
        for (int i = 0; i < n; ++i) {
            if (f * (i + 1) <= 1100. || f * (i + 1) >= 3150.) continue;
            bool ok = true;
            C average{};
            for (int r = 0; r < count; ++r) {
                C z = prod(seen[r][i], cis(-shift[r] * (i + 1)));
                if (norm2(z) <= minimum) {
                    ok = false;
                    break;
                }
                average += z / std::max(std::abs(z), 1.e-15);
            }
            mask[i] = ok && norm2(average) > .99 * count * count;
        }
    }
};

// RevisitedPressure's one-block re-read changes projection coordinates only.
struct Revisit {
    double phase[N], scores[N], a[N], b[N], d[N], raw[N], high[N], local[N];
    static double match(const double* x, const double* y, int n) noexcept {
        double dot = 0., xx = 0., yy = 0.;
        for (int i = 0; i < n; ++i) {
            dot += x[i] * y[i];
            xx += sq(x[i]);
            yy += sq(y[i]);
        }
        return dot / std::sqrt(xx * yy + 1.e-24);
    }
    double lag(const double* x, int m, double period) noexcept {
        int lo = std::max(1, int(.84 * period));
        int hi = std::min(m - 64, int(std::ceil(1.19 * period)));
        int n = std::min(rounded(period), m - hi);
        if (n < 64 || hi - lo < 2) return period;
        const double* now = x + m - n;
        double energy = totalPower(now, n);
        int idx = lo;
        for (int j = lo; j <= hi; ++j) {
            double power = 0., dot = 0.;
            const double* past = now - j;
            for (int i = 0; i < n; ++i) {
                power += sq(past[i]);
                dot += past[i] * now[i];
            }
            scores[j] = dot / std::sqrt(power * energy + 1.e-22);
            if (scores[j] > scores[idx]) idx = j;
        }
        double delta = 0.;
        if (idx > lo && idx < hi) {
            double left = scores[idx - 1], mid = scores[idx], right = scores[idx + 1];
            delta = .5 * (right - left) / std::max(2. * mid - left - right, 1.e-15);
        }
        return idx + delta;
    }
    void agreement(const double* x, const double* tilted, const double* path, int m, double period,
                   double& prior, double& now, double& bright) noexcept {
        int span = std::min(rounded(period), m - 1);
        phaseOf(path, m, phase);
        int size = 0, cursor = 0;
        for (int j = m - span; j < m; ++j) {
            if (phase[j] < 1. || j < period) continue;
            a[size] = lerpAt(x, findAt(phase[j] - 1., phase, m, cursor), m);
            b[size] = lerpAt(x, j - period, m);
            d[size] = lerpAt(tilted, j - period, m);
            raw[size] = x[j];
            high[size] = tilted[j];
            ++size;
        }
        if (size < std::max(64., .65 * span)) {
            prior = now = bright = 0.;
            return;
        }
        prior = match(a, raw, size);
        now = match(b, raw, size);
        bright = match(d, high, size);
    }
    double focus(const double* x, int m, double period) noexcept {
        int n = std::min(rounded(period), m - int(std::ceil(period)));
        if (n < 32) return 1.;
        C moment{}, w{1., 0.}, rot = cis(TAU / period);
        double sum = 0.;
        for (int j = m - n; j < m; ++j) {
            double weight = std::abs(x[j] * lerpAt(x, j - period, m));
            moment += w * weight;
            sum += weight;
            w = prod(w, rot);
        }
        return std::abs(moment) / (sum + 1.e-18);
    }
    const double* select(const Frame& f, const double* tilted, const double* path, double age, bool live,
                         int hold, double& need) noexcept {
        double previous = live ? need : 0.;
        need = 0.;
        if (age >= 6. || f.m <= H || f.changed || hold) return path;
        double period = lag(f.signal, f.m, SR / mean(f.hz));
        double prior, now, bright;
        agreement(f.signal, tilted, path, f.m, period, prior, now, bright);
        need = ramp((.92 - prior) / .075);
        double mix = std::max(need, previous) * ramp((6. - age) / 2.);
        double hz = SR / period;
        if (!mix || now <= prior || hz < 55. || hz > 540.) return path;
        double dist = std::sqrt(std::max(0., 2. - 2. * now));
        double highDist = std::sqrt(std::max(0., 2. - 2. * bright));
        mix *= ramp((now - .60) / .24) * ramp((now - prior - .005) / .045) * ramp((.75 - dist) / .25) *
               ramp((.85 - highDist) / .22);
        if (!mix) return path;
        mix *= 1. - ramp((focus(f.signal, f.m, period) - .5) / .3);
        for (int i = 0; i < f.m; ++i)
            local[i] = path[i] + mix * (hz - path[i]);
        return local;
    }
};

struct Joining {
    int fresh[K]{}, count = 0, samples = 0;
    double turns = 0., origin = 0., power[3]{};
    void expire() noexcept {
        count = samples = 0;
        turns = origin = 0.;
        std::fill_n(power, 3, 0.);
    }
    double elapsed = 0.;
    void rotate(Frame& f, const bool* mask, int first, int stop) noexcept {
        if (!first) elapsed = 0.;
        for (int t = first; t < stop; ++t) {
            powers(f.w[t], f.n, cis(f.theta[t]));
        }
        if (!first && f.birth >= 0) {
            expire();
            double f0 = mean(f.frequency);
            for (int i = 0; i < f.n; ++i)
                if ((i + 1) * f0 > 1100. && (i + 1) * f0 < 3150. && !mask[i]) fresh[count++] = i;
            origin = f.theta[f.birth];
        }
        if (!count) return;
        C angle[K];
        int len = 0;
        while (len < count && fresh[len] < f.n) {
            angle[len] = cis(-(fresh[len] + 1) * origin);
            ++len;
        }
        int begin = std::max(0, f.birth);
        const double pole = std::exp(-1. / 32.);
        for (int j = std::max(begin, first); j < stop; ++j) {
            C launch{}, shared{};
            for (int k = 0; k < len; ++k) {
                int i = fresh[k];
                C z = prod(f.dest[j][i], f.w[j][i]);
                launch += prod(z, angle[k]);
                shared += z;
            }
            double at = turns + elapsed / SR;
            double entering = ramp((samples + j - begin) / 24.);
            double t = ramp((at - .35) / (1.6 - .35)), early = entering * (1. - t);
            C mixed = shared + early * (launch - shared);
            power[0] = pole * power[0] + (1. - pole) * norm2(launch);
            power[1] = pole * power[1] + (1. - pole) * norm2(shared);
            power[2] = pole * power[2] + (1. - pole) * norm2(mixed);
            double desired = power[0] + t * (power[1] - power[0]);
            double ratio = std::sqrt((desired + 1.e-14) / (power[2] + 1.e-14));
            double amount = entering * ramp((1.6 - at) / .3);
            double scale = 1. + amount * (std::clamp(ratio, .5, 1.65) - 1.);
            double a = scale * early, b = scale * (1. - early);
            for (int k = 0; k < len; ++k) {
                C& z = f.w[j][fresh[k]];
                z = prod(z, a * angle[k] + b);
            }
            elapsed += f.hz[j];
        }
        if (stop != H) return;
        samples += H - begin;
        turns += elapsed / SR;
        if (turns >= 1.6) expire();
    }
};

struct Coupling {
    int size = 0, previousN = 0;
    double groups[2][N];
    Matrix previous;
    double tail = 1.;
    double phase[N], u[2 * H], old[2 * H], now[2 * H], past[2 * H], expected[2 * H], mass[N],
        prior[2 * H], ratio[H], loss[H], projected[H], goal[H];
    // Rolling sums of angular-bin power for both constant-padded box filters.
    // Width <= 255, transform <= 1024. Stride follows this block's FFT length.
    alignas(64) double rawRing[(H - 1) * 1024], firstRing[(H - 1) * 1024];
    alignas(64) double firstSum[1024], secondSum[1024];
    void append(const Matrix& d, int n) noexcept {
        if (!previousN) size = 0;
        if (size > N - H) {
            for (auto& g : groups)
                std::memmove(g, g + H, (N - H) * sizeof(double));
            size -= H;
        }
        for (int i = 0; i < H; ++i) {
            double a = 0., b = 0.;
            for (int k = 0; k < 4; ++k)
                a += norm2(d[i][k]);
            for (int k = 4; k < n; ++k)
                b += norm2(d[i][k]);
            groups[0][size + i] = std::sqrt(a);
            groups[1][size + i] = std::sqrt(b);
        }
        size += H;
    }
    // Resume the two box filters at the next unconsumed padded input row.
    // The release scan is separate and resumes at the next output row.
    int nextRow = 0, onset = 0, lastAngle = 0;
    int scanned = 0, releaseCount = 0, releaseWidth = 0;
    double releaseTiny = 0., releaseWeight = 0.;
    bool needAngles = false;
    void angular(const Frame& f, const Matrix& d, int width, Transforms& fft,
                 int copied, int stop) noexcept {
        int n = std::min(previousN, f.n);
        // Linear autocorrelation by zero-padding to >= 2*n-1. Averaging its
        // spectral power before inversion commutes with the two time-domain
        // box filters. Only bins needed by a nonzero release are inverted.
        const int len = int(std::bit_ceil(unsigned(2 * n - 1)));
        const int first = onset;
        const int half = width / 2, begin = H + first - 2 * half;
        if (stop <= first) return;
        const int end = H + std::min(lastAngle, stop - 1) + 2 * half;
        if (nextRow == begin) {
            std::fill_n(firstSum, len, 0.);
            std::fill_n(secondSum, len, 0.);
        }
        for (; nextRow <= end; ++nextRow) {
            const int r = nextRow;
            // Raw power enters at r, first box at r-half, second at r-2*half.
            double* raw = rawRing + ((r - begin) % width) * len;
            if (r >= begin + width)
                for (int i = 0; i < len; ++i)
                    firstSum[i] -= raw[i];
            if (r < 2 * H) {
                // Before onset we may have saved current, uncoloured rows
                // [0,copied) over the old ones. Old indices used here start at
                // H+onset-2*half >= onset+2. Once started, the first slice
                // consumes every old row; subsequent r always exceed H.
                const C* row = r < H ? previous[r] :
                               r - H < copied ? previous[r - H] : d[r - H];
                fft.forward(row, n, len);
                for (int i = 0; i < len; ++i) {
                    raw[i] = norm2(fft.bin(i));
                    firstSum[i] += raw[i];
                }
            } else
                std::fill_n(raw, len, 0.);
            int offset = r - begin - 2 * half;
            if (offset < 0) continue;
            double* avg = firstRing + (offset % width) * len;
            if (offset >= width)
                for (int i = 0; i < len; ++i)
                    secondSum[i] -= avg[i];
            if (r - half < 2 * H) {
                for (int i = 0; i < len; ++i) {
                    avg[i] = firstSum[i];
                    secondSum[i] += avg[i];
                }
            } else
                std::fill_n(avg, len, 0.);
            int j = r - 2 * half - H;
            if (j < first || ratio[j] >= .65) continue;
            projected[j] = std::max(0., fft.angularPower(secondSum, len, n, f.theta[j], width));
        }
    }
    void startRelease(const Frame& f, double weight) noexcept {
        int m = f.m;
        phaseAfterSum(f.path, m, phase);
        int count = std::min(size, m);
        const double* t = phase + m - count;
        if (count <= H || phase[m - H] - t[0] < 1.) return;
        int cursor = 0;
        for (int i = 0; i < 2 * H; ++i) {
            int p = m - 2 * H + i;
            u[i] = phase[p] - 1.;
            old[i] = lerpAt(f.signal, findAt(u[i], phase, m, cursor), m);
            now[i] = sq(f.signal[p]);
            past[i] = sq(old[i]);
        }
        int width = std::min(H - 1, std::max(15, rounded(.39 * SR / mean(f.path + m - H))) | 1);
        triangle(now, 2 * H, width);
        triangle(past, 2 * H, width);
        double peak = 0.;
        for (int i = H; i < 2 * H; ++i)
            peak = std::max({peak, now[i], past[i]});
        double tiny = 1.e-13 + 1.e-6 * peak;
        bool needsAngular = false;
        for (int j = 0; j < H; ++j) {
            ratio[j] = (now[H + j] + tiny) / (past[H + j] + tiny);
            needsAngular |= ratio[j] < .65;
            loss[j] = 0.;
        }
        const double *low = groups[0] + size - count, *high = groups[1] + size - count;
        if (count >= 2 * H && phase[m - 2 * H] - t[0] >= 1.) {
            for (int i = 0; i < count; ++i)
                mass[i] = sq(low[i]) + sq(high[i]);
            double floor = 1.e-14;
            cursor = 0;
            for (int i = 0; i < 2 * H; ++i) {
                prior[i] = lerpAt(mass, findAt(u[i], t, count, cursor), count);
                floor = std::max(floor, 1.e-6 * prior[i]);
            }
            for (int i = 0; i < 2 * H; ++i)
                expected[i] =
                    sq(old[i]) * std::min(4., (mass[count - 2 * H + i] + floor) / (prior[i] + floor));
            triangle(expected, 2 * H, width);
            for (int j = 0; j < H; ++j) {
                double r = (now[H + j] + tiny) / (expected[H + j] + tiny);
                loss[j] = ramp((.9 - ratio[j]) / .4) * std::max(0., 1. - std::sqrt(r));
            }
        }
        releaseCount = count;
        releaseWidth = width;
        releaseTiny = tiny;
        releaseWeight = weight;
        scanned = 0;
        needAngles = needsAngular;
        if (needAngles) {
            onset = 0;
            lastAngle = H - 1;
            while (onset < H && ratio[onset] >= .65) ++onset;
            while (lastAngle > onset && ratio[lastAngle] >= .65) --lastAngle;
            nextRow = H + onset - 2 * (width / 2);
        }
    }
    void releaseRows(const Frame& f, const Matrix& d, Transforms& fft,
                     int first, int stop) noexcept {
        const int count = releaseCount;
        const double weight = releaseWeight, tiny = releaseTiny;
        const double* t = phase + f.m - count;
        const double *low = groups[0] + size - count, *high = groups[1] + size - count;
        int& cursor = scanned;
        if (needAngles) angular(f, d, releaseWidth, fft, first, stop);
        for (int j = first; j < stop; ++j) {
            double q = findAt(u[H + j], t, count, cursor);
            double a = lerpAt(low, q, count), b = lerpAt(high, q, count);
            double c = low[count - H + j], e = high[count - H + j];
            double floor = 1.e-12 + 1.e-4 * std::sqrt(a * a + b * b);
            double scale = (a * c + b * e) / (a * a + b * b + floor * floor);
            double drift =
                std::sqrt(sq(c - a * scale) + sq(e - b * scale)) / (std::sqrt(c * c + e * e) + floor);
            double change = ramp(drift / .12);
            double value = -(1. - change) * loss[j];
            if (ratio[j] < .65) {
                double level = .045 * (a + b) + 1.e-14;
                double both = ramp(std::min((a - c) / (a + level), (b - e) / (b + level)) / .18);
                double gain =
                    std::min(1., std::sqrt((1.35 * now[H + j] + tiny) / (projected[j] + tiny)));
                double mod = ramp((.65 - ratio[j]) / .47) * (gain - 1.);
                double base = -loss[j] + change * (mod + loss[j]);
                double over = (now[H + j] + tiny) / (projected[j] + tiny);
                double extra = ramp((.65 - ratio[j]) / .26) * ramp((.72 - over) / .37) *
                               std::max(0., 1. - std::sqrt(over));
                value = base - both * ramp(loss[j] / .16) * std::max(0., extra + base);
            }
            goal[j] += weight * value;
        }
    }
    void support(Frame& f, const Matrix& uncolored, double weight, Transforms& fft,
                 int first, int stop) noexcept {
        if (!first) {
            append(uncolored, f.n);
            std::fill_n(goal, H, 1.);
            double sum = 0.;
            for (int i = 0; i < f.m - 2 * H; ++i) sum += f.path[i];
            releaseCount = 0;
            if (weight && previousN && sum >= SR) startRelease(f, weight);
        }
        if (releaseCount) releaseRows(f, uncolored, fft, first, stop);
        double decay = std::exp(-1. / 22.);
        for (int t = first; t < stop; ++t) {
            std::copy_n(uncolored[t], f.n, previous[t]);
            f.keep[t] = tail = decay * tail + (1. - decay) * goal[t];
        }
        if (stop == H) previousN = f.n;
    }
};

struct History {
    bool ended = false;
    int hold = 0, elapsed = 24, samples = 0;
    double age = 3., cycles = 0., mix = 0., rising = 0., gate = 1., need = 0., returning = 0.;
    C end[K]{}, last[K]{}, state[2][K]{};
    Joining joining;
};
} // anonymous namespace

struct Pressure::Data {
    History h;
    Sensors sensors;
    Projector projector;
    Revisit revisit;
    Coupling coupling;
    Matrix current;
    bool mask[K];
    double since[H], tilted[N], phase[N];
    double delta[H], energyDelta[H], model[H], window[H];
    C base[K], low[K], target[K], previous[K];
    double weight[K], gaussian[2 * K], now[K], then[K], instant[K], average[K], gain[K];

    void prepare(Frame& f, double returning) noexcept {
        h.returning = returning;
        f.restart = false;
        if (f.oldLen && f.voiced) {
            double a = f.path[f.oldLen - 1], b = f.hz[0];
            f.restart = std::max(a / b, b / a) > 1.2 && !aliases(a, b).first;
        }
        if (f.restart) {
            h.joining.expire();
            coupling.previousN = 0;
            const double* info = f.fitLen ? f.fit : f.hz;
            int n = f.fitLen ? f.fitLen : H;
            std::fill_n(f.revision, f.m - n, info[0]);
            std::copy_n(info, n, f.revision + f.m - n);
            f.revisionLen = f.m;
        } else if (!f.oldLen)
            f.revisionLen = 0;
        else if (f.revisionLen) {
            if (f.revisionLen == N) {
                std::memmove(f.revision, f.revision + H, sizeof(double) * (N - H));
                f.revisionLen -= H;
            }
            std::copy_n(f.hz, H, f.revision + f.revisionLen);
            f.revisionLen += H;
            if (std::equal(f.revision, f.revision + f.revisionLen - H,
                           f.path + (H + f.oldLen - f.revisionLen)))
                f.revisionLen = 0;
        }

        f.birth = -1;
        if (!f.live) {
            h.age = 3.;
            h.elapsed = 24;
            h.joining.expire();
        }
        if (f.voiced && f.live && h.age >= 2.5)
            f.birth = sensors.birth(f.raw, f.m, rounded(SR / mean(f.hz)));
        if (f.birth >= 0) h.elapsed = -f.birth;
        double sum = 0., at = 0., origin = 0.;
        for (int j = 0; j <= H; ++j) {
            if (j == f.birth) origin = sum / SR;
            at = f.birth >= 0 && j >= f.birth ? sum / SR - origin : h.age + sum / SR;
            if (j < H) {
                int elapsed = h.elapsed + j;
                since[j] =
                    elapsed >= 0 && elapsed < 24 ? at + 1.7 * (1. - elapsed / 24.) : .9 + .8 * (at - 2.);
                sum += f.hz[j];
            }
        }
        h.age = std::min(3., at);
        h.elapsed = std::min(24, h.elapsed + H);
    }

    void project(Frame& f) noexcept {
        int n = f.n, m = f.m;
        bool live = f.live && !f.restart;
        const double* path = f.revisionLen ? f.revision : f.path;
        if (f.birth >= 0) projector.survivors(f.signal, path, m, n, f.birth, mean(f.hz), mask);
        double state = f.signal[0] / (1. - .55);
        for (int j = 0; j < m; ++j) {
            tilted[j] = f.signal[j] + (.55 - .94) * state;
            state = f.signal[j] + .55 * state;
        }
        path = revisit.select(f, tilted, path, live ? h.cycles : 0., live, h.hold, h.need);
        const double* hz = path + m - H;
        if (!live && h.returning < 1.) {
            for (int i = 0; i < n; ++i) {
                C fresh = f.fallback[0][i] / (cis((TAU / SR) * hz[0] * (i + 1)) - .55);
                for (auto& band : h.state)
                    band[i] = fresh + h.returning * (band[i] - fresh);
            }
        }
        std::copy_n(h.state[0], n, previous);
        if (f.changed) h.hold = N / H;
        if (h.hold) {
            --h.hold;
            h.ended = false;
            for (int t = 0; t < H; ++t) {
                for (int i = 0; i < n; ++i) {
                    previous[i] = f.fallback[t][i] + .55 * previous[i];
                    f.dest[t][i] = current[t][i] = f.fallback[t][i];
                }
            }
            for (auto& band : h.state)
                std::copy_n(previous, n, band);
            return;
        }

        projector.bridge(tilted, path, m, n);
        auto& c = projector.coef;
        auto& t = projector.phase;
        double f0 = mean(hz);
        for (int a = 0; a < A; ++a)
            for (int i = 0; i < n; ++i)
                c[a][i] *= ramp((18000. - hz[16 * a + 15] * (i + 1)) / 2160.);
        const C* start = !h.ended || !live ? c[0] : h.end;
        std::copy_n(live ? h.last : start, n, low);
        const double decay = std::exp(-1. / (.0045 * SR));
        const double width = std::max(1.25 * f0, 260.);
        int count = 0, first = n, last = 0;
        for (int i = 0; i < n; ++i) {
            double hz_i = f0 * (i + 1);
            if (hz_i < 4600.) ++count;
            gaussian[K - i] = gaussian[K + i] = std::exp(-.5 * sq(i * f0 / width));
            weight[i] = ramp((hz_i - 480.) / 520.) * ramp((3600. - hz_i) / 600.);
            if (weight[i]) {
                first = std::min(first, i);
                last = i + 1;
            }
        }
        for (int j = 0; j < H; ++j) {
            double u = ((j & 15) + 1) / 16.;
            int a = j / 16;
            const C* left = a ? c[a - 1] : start;
            double blend = ramp((since[j] - .9) / .8);
            for (int i = 0; i < n; ++i) {
                base[i] = (1. - u) * left[i] + u * c[a][i];
                low[i] = (1. - decay) * base[i] + decay * low[i];
                target[i] = base[i];
            }
            if (blend) {
                // Gaussian order-distance matrix is Toeplitz. Evaluate the
                // exact finite products as two short valid convolutions.
                for (int k = 0; k < count; ++k) {
                    instant[k] = norm2(base[k]);
                    average[k] = norm2(low[k]);
                }
                if (first < last) {
                    const double* g = gaussian + K - count + 1 + first;
                    dsp::convolve(g, instant, count, now + first, last - first);
                    dsp::convolve(g, average, count, then + first, last - first);
                }
                for (int i = first; i < last; ++i) {
                    double scale = std::min(2., std::sqrt(now[i] / (then[i] + 1.e-18)));
                    C settled = base[i] + (low[i] * scale - base[i]) * weight[i];
                    target[i] = base[i] + (settled - base[i]) * blend;
                }
            }
            double ready = ramp((t[m - H + j] - t[0] - 1.) / .2);
            C step = cis(TAU * t[m - H + j]), w = step;
            // The phase path is increasing. After full support is reached, no
            // further sample in this block can need the fallback's shelf.
            for (int i = 0; i < n; ++i) {
                C y = prod(w, target[i]), v = prod(w, base[i]);
                if (ready != 1.) {
                    C d = f.fallback[j][i] + (.55 - .94) * previous[i];
                    previous[i] = f.fallback[j][i] + .55 * previous[i];
                    y = d + ready * (y - d);
                    v = d + ready * (v - d);
                }
                f.dest[j][i] = y + (.94 - .55) * h.state[0][i];
                current[j][i] = v + (.94 - .55) * h.state[1][i];
                h.state[0][i] = y + .94 * h.state[0][i];
                h.state[1][i] = v + .94 * h.state[1][i];
                w = prod(w, step);
            }
        }
        h.ended = true;
        for (int i = 0; i < n; ++i) {
            C advance = cis(TAU * (t[m - 1] + hz[H - 1] / SR) * (i + 1));
            h.end[i] = prod(c[A - 1][i], advance);
            h.last[i] = prod(target[i], advance);
        }
        for (int i = n; i < K; ++i)
            h.end[i] = h.last[i] = h.state[0][i] = h.state[1][i] = C{};
    }

    void blend(Frame& f, double f0) noexcept {
        if (!f.live) {
            h.rising = sensors.growth(f.raw, f.m);
            h.samples = 0;
            h.cycles = h.mix = 0.;
        }
        bool any = false;
        double elapsed = 0., cycles = h.cycles;
        int age = h.samples;
        for (int j = 0; j < H; ++j) {
            if (j == f.birth) {
                age = 0;
                cycles = elapsed = 0.;
                h.rising = 1.;
            }
            double v = ramp((6. - (cycles + elapsed / SR)) / 2.) * ramp((.040 * SR - age) / (.015 * SR));
            window[j] = v * h.rising;
            any |= window[j] != 0.;
            ++age;
            elapsed += f.hz[j];
        }
        h.samples = std::min(int(SR), age);
        h.cycles = std::min(16., cycles + elapsed / SR);
        if (!any && !h.mix) return;
        if (any) {
            for (int i = 0; i < f.n; ++i) {
                double freq = f0 * (i + 1);
                weight[i] = ramp((freq - 480.) / 520.) * ramp((3600. - freq) / 600.);
            }
            for (int t = 0; t < H; ++t) {
                double d = 0., e = 0., p = 0.;
                for (int i = 0; i < f.n; ++i) {
                    C slow = f.dest[t][i], fast = current[t][i];
                    d += fast.real() - slow.real();
                    e += f.z[t][i].real() - slow.real();
                    p += weight[i] * (norm2(slow) + norm2(fast));
                }
                delta[t] = d * e;
                energyDelta[t] = d * d;
                model[t] = p * .25;
            }
            int width = std::min(H - 1, rounded(.43 * SR / f0) | 1);
            triangle(delta, H, width);
            triangle(energyDelta, H, width);
            triangle(model, H, width);
            for (int j = 0; j < H; ++j) {
                double step = std::clamp(delta[j] / (energyDelta[j] + 1.e-14), 0., 1.);
                double saved = step * (2. * delta[j] - step * energyDelta[j]);
                window[j] *= step * ramp((saved / (model[j] + 1.e-14) - .018) / .14);
            }
        }
        double mix = 0.;
        for (int j = 0; j < H; ++j) {
            mix = h.mix + ramp(j / 48.) * (window[j] - h.mix);
            if (mix)
                for (int i = 0; i < f.n; ++i)
                    f.dest[j][i] += (current[j][i] - f.dest[j][i]) * mix;
        }
        h.mix = mix;
    }

    void evidence(Frame& f, double f0) noexcept {
        int m = f.m;
        centered(f.signal, m, kernel, sensors.v, sensors.tmp);
        for (int j = 0; j < m; ++j)
            sensors.v[j] = sq(sensors.v[j]);
        centered(sensors.v, m, power, sensors.p, sensors.tmp);
        phaseOf(f.path, m, phase);
        int begin = 0, end = 0, count = 0;
        for (int i = 0; i < f.n; ++i) {
            double freq = f0 * (i + 1);
            if (freq <= 1050.) begin = i + 1;
            if (freq < 3430.) end = i + 1;
            if (freq < 3720.) count = i + 1;
            gain[i] = ramp((freq - 720.) / 430.) * ramp((3720. - freq) / 650.);
        }
        double gate = 1.;
        int cursor = 0;
        for (int j = 0; j < H; ++j) {
            double query = phase[m - H + j] - 1.;
            double prev = query < 0. ? 0. : lerpAt(sensors.p, findAt(query, phase, m, cursor), m);
            double pred = 0.;
            for (int i = begin; i < end; ++i)
                pred += norm2(f.dest[j][i]);
            double ratio = (sensors.p[m - H + j] + 1.e-16) / (std::max(prev, .04 * pred) + 1.e-16);
            gate = ramp((ratio - .001) / .04);
            if (f.live) {
                double edge = ramp(j / 24.);
                gate = gate * edge + (1. - edge) * h.gate;
            }
            if (gate != 1.)
                for (int i = 0; i < count; ++i)
                    f.dest[j][i] *= 1. + (gate - 1.) * gain[i];
        }
        h.gate = gate;
    }
};

Pressure::Pressure() : p(std::make_unique<Data>()) {
    std::fill_n(p->since, H, 3.);
}
Pressure::~Pressure() = default;
void Pressure::reset() noexcept {
    p->h = History{};
    std::fill_n(p->since, H, 3.);
    p->coupling.previousN = p->coupling.size = 0;
    p->coupling.tail = 1.;
}
void Pressure::resetVoice() noexcept {
    p->h.joining.expire();
    p->coupling.previousN = 0;
    p->coupling.tail = 1.;
}
void Pressure::rebind(Frame& f, int a, int b) noexcept {
    auto& h = p->h;
    if (h.ended) remap(h.end, a, b);
    remap(h.last, a, b);
    for (auto& s : h.state)
        remap(s, a, b);
    for (int i = 0; i < f.revisionLen; ++i)
        f.revision[i] *= double(a) / b;
    p->coupling.previousN = 0;
    h.need = 0.;
    h.joining.expire();
}
void Pressure::prepare(Frame& f, double returning) noexcept {
    p->prepare(f, returning);
}

bool Pressure::needsOnlyLastFallback(const Frame& f) const noexcept {
    // Revisit::select returns the input path at age >= 6. No revision,
    // startup, forced hold or negative frequency: the centre-relative
    // phase is increasing. This exactly reproduces row zero's readiness.
    if (!f.live || f.restart || f.revisionLen || p->h.hold || !(p->h.cycles >= 6.)) return false;
    double sum = 0.;
    for (int j = 0; j < f.m - H; ++j) sum += f.path[j];
    for (int j = f.m - H; j < f.m; ++j)
        if (!(f.path[j] >= 0.)) return false;
    return ramp((sum / SR - 1.) / .2) == 1.;
}
void Pressure::estimate(Frame& f) noexcept {
    p->project(f);
    double f0 = mean(f.hz);
    p->blend(f, f0);
    p->evidence(f, f0);
}
void Pressure::rotate(Frame& f, int first, int stop) noexcept {
    p->h.joining.rotate(f, p->mask, first, stop);
}
void Pressure::support(Frame& f, const Matrix& uncolored, double weight, int first, int stop) noexcept {
    p->coupling.support(f, uncolored, weight, p->projector.fft, first, stop);
}
} // namespace convturn
