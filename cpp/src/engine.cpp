// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "engine_impl.hpp"
#include <cstring>
#include <new>
#ifdef CT_PROFILE
#define CT_MARK(i) ts[i] = std::chrono::steady_clock::now()
#else
#define CT_MARK(i) ((void)0)
#endif
namespace convturn {
namespace {
// Both windows include the current sample. The last 12 observations are
// latched only if all 13 observed samples confirm a quiet suffix.
bool sustain(const Frame& f, double* out) {
    double peak = 0;
    for (int i = 0; i < f.m; i++)
        peak = std::max(peak, std::abs(f.raw[i]));
    if (peak < 1.e-12) {
        std::fill_n(out, H, 0.);
        return false;
    }
    double recent[H + 78], maxima[H + 39];
    for (int i = 0; i < H + 78; i++)
        recent[i] = std::abs(f.raw[std::clamp(f.m - H - 39 + i, 0, f.m - 1)]);
    // Sliding maximum via two scans of fixed-width groups.
    double prefix[H + 78], suffix[H + 78];
    for (int i = 0; i < H + 78; i++)
        prefix[i] = i % 40 ? std::max(prefix[i - 1], recent[i]) : recent[i];
    for (int i = H + 77; i >= 0; i--)
        suffix[i] = i % 40 == 39 || i == H + 77 ? recent[i] : std::max(suffix[i + 1], recent[i]);
    for (int i = 0; i < H + 39; i++)
        maxima[i] = std::max(suffix[i], prefix[i + 39]);
    bool closed = maxima[H - 13 + 39] <= .002 * peak;
    bool any = false;
    for (int i = 0; i < H; i++) {
        double pre = maxima[i], post = i < H - 12 ? maxima[i + 39] : closed ? maxima[H - 13 + 39] : pre;
        out[i] = ramp((std::min(pre, post) / peak - .002) / .010);
        any |= out[i] != 0.;
    }
    return any;
}
} // namespace
void Engine::Impl::reset() noexcept {
    // Frame and all numerical scratch are trivially destructible. Start
    // directly in reserved storage to avoid a multi-megabyte stack temporary.
    ::new (static_cast<void*>(&f)) Frame{};
    front.reset();
    pressure.reset();
    transfer = {};
    clock = {};
    carrier = {};
    link = {};
    shifted = rendered = false;
    lastAutoDry.reset();
    distance = 0;
    bindA = bindB = 0;
}
void Engine::Impl::retire() noexcept {
    f.live = false;
    front.resetVoice(f);
    f.oldLen = 0;
    clock = {};
    pressure.resetVoice();
    link = {};
}
void Engine::Impl::bind(int a, int b) noexcept {
    bindA = a;
    bindB = b;
    link.bind(a, b);
    front.rebind(f, a, b);
    clock.bind(a, b);
    for (int i = 0; i < f.oldLen; i++)
        f.path[i] *= double(a) / b;
    pressure.rebind(f, a, b);
    carrier.bind(a, b);
    transfer.bind(a, b);
}
void Engine::Impl::render(const double* x, double* y) noexcept {
    rendered = true;
    bool wasShifted = shifted;
    if (!f.live) distance = 0;
    double weight = f.live && shifted ? ramp((distance - 1.) / 2.) : 0.;
    bool bridge = distance < 10;
    double residual[H]{};
    for (int i = 0; i < H; i++) {
        std::copy_n(f.dest[i], f.n, uncolored[i]);
        if (bridge)
            for (int j = 0; j < f.n; j++)
                residual[i] += (f.z[i][j] - f.dest[i][j]).real();
        shifted |= f.ratio[i] != 1.;
    }
    CT_MARK(5);
    transfer.apply(f);
    CT_MARK(6);
    if (link.order > 0 && link.order <= f.n)
        for (int i = 0; i < H; i++)
            f.dest[i][link.order - 1] *= link.phase;
    clock.tick(f);
    if (shifted) pressure.rotate(f);
    CT_MARK(7);
    pressure.support(f, uncolored, weight);
    CT_MARK(8);
    if (!shifted) {
        std::copy_n(x, H, y);
        return;
    }
    double omega = 0, release = 0, peak = distance;
    if (bridge) {
        double sum = 0, diff = 0;
        for (int i = 0; i < H; i++) {
            sum += residual[i] * residual[i];
            if (i) diff += (residual[i] - residual[i - 1]) * (residual[i] - residual[i - 1]);
        }
        omega = std::sqrt(diff / std::max(sum, 1.e-24)) * (SR / TAU);
    }
    bool active = wasShifted;
    for (int i = 0; i < H; i++) {
        active |= f.ratio[i] != 1.;
        double wet = 0, delta = 0;
        for (int j = 0; j < f.n; j++) {
            double shiftedPressure = (f.dest[i][j] * f.w[i][j]).real();
            wet += shiftedPressure;
            delta += shiftedPressure - f.z[i][j].real();
        }
        y[i] = active ? x[i] + delta : x[i];
        if (bridge) {
            double d = std::abs(std::remainder(f.theta[i], TAU)) * std::max(1., omega / f.hz[i]);
            if (!i && d > distance) release = d - distance;
            if (i < 24) d -= release * ramp(1. - i / 24.);
            peak = std::max(peak, d);
            if (active) y[i] += std::exp(-.5 * peak * peak) * residual[i];
        }
        y[i] += (f.keep[i] - 1.) * wet;
    }
    distance = std::min(10., peak);
}
void Engine::Impl::produce(const double* x, double* y) noexcept {
    // Decide how the new harmonic grid connects to the preceding block
    // before rendering. Apply any handoff to the finished waveform.
    bool join = false, advance = false, start = false;
    double release = 0, old = f.oldLen ? f.path[f.oldLen - 1] : 0., phase = clock.phase;
    auto [a, b] = f.live && f.voiced ? aliases(old, f.frequency[0]) : std::pair{0, 0};
    if (f.live && f.voiced && shifted) {
        if (a)
            join = carrier.age >= 2 * H;
        else if (!carrier.active() && std::max(old / f.frequency[0], f.frequency[0] / old) > 1.2) {
            join = true;
            link.handoff(f, front.peakHz(), phase);
        }
    }
    if (carrier.active()) {
        if (!f.voiced || (!carrier.age && !carrier.returns(x, f.frequency[0]))) {
            release = carrier.extra;
            carrier = {};
        } else
            advance = true;
    } else if (f.live && !f.voiced && shifted)
        start = carrier.supported(f, front, old);
    if (!f.live && !f.voiced) {
        f.n = 0;
        carrier = {};
        std::copy_n(x, H, y);
    } else {
        if (f.voiced)
            std::copy_n(f.frequency, H, f.hz);
        else
            std::fill_n(f.hz, H, old);
        if (a) bind(a, b);
        pressure.prepare(f, !f.live && carrier.age == 0 ? carrier.amount : 0.);
        if (f.oldLen < f.m - H)
            std::fill_n(f.path, f.m - H, f.hz[0]);
        else if (f.oldLen > f.m - H)
            std::memmove(f.path, f.path + f.oldLen - (f.m - H), sizeof(double) * (f.m - H));
        std::copy_n(f.hz, H, f.path + f.m - H);
        f.oldLen = f.m;
        CT_MARK(2);
        front.source(f);
        CT_MARK(3);
        pressure.estimate(f);
        CT_MARK(4);
        render(x, y);
        if (!f.live)
            for (int i = 0; i < H; i++)
                y[i] = x[i] + ramp(i / 20.) * (y[i] - x[i]);
        if (!f.voiced) {
            for (int i = 0; i < H; i++)
                y[i] = x[i] + (1. - ramp(i / 96.)) * (y[i] - x[i]);
            retire();
        }
        f.live = f.voiced;
    }
    if (advance)
        carrier.advance(f, x, y, shifted);
    else if (start)
        carrier.start(f, x, y, phase, old);
    else if (release)
        for (int i = 0; i < 24; i++)
            y[i] += release * (1. - ramp(i / 24.));
    if (join) link.meet(x, y);
    if (f.live) {
        for (int i = 0; i < 25; i++)
            link.tail[i] = y[H - 25 + i] - x[H - 25 + i];
        if (link.travel < 1) {
            double travel = 0;
            for (double r : f.ratio)
                travel += std::abs(r - 1.);
            link.travel = std::min(1., link.travel + travel);
        }
    }
}
void Engine::Impl::process(const double* x, double* y, Mode mode) noexcept {
    rendered = false;
    bindA = bindB = 0;
    CT_MARK(0);
    front.observe(f, x);
    CT_MARK(1);
    double support[H];
    bool available = sustain(f, support);
    f.voiced = available && f.frequency[0] > 0;
    front.controls(f, mode);
    if (available) {
        produce(x, y);
        for (int i = 0; i < H; i++)
            y[i] = x[i] + support[i] * (y[i] - x[i]);
    } else
        std::copy_n(x, H, y);
    if (*std::max_element(support + H - 40, support + H) == 0.) {
        retire();
        carrier = {};
        f.n = 0;
    }
    if (!f.live) shifted = false;
    CT_MARK(9);
#ifdef CT_PROFILE
    if (!rendered)
        for (int i = 2; i < 9; i++)
            ts[i] = ts[1];
#endif
}
Engine::Engine() : Engine(AutoSettings{}) {}
Engine::Engine(AutoSettings settings) : p(std::make_unique<Impl>(settings)) {}
Engine::~Engine() = default;
bool Engine::setAutoSettings(const AutoSettings& settings) noexcept {
    return p->front.setAutoSettings(settings);
}
void Engine::reset() noexcept {
    p->reset();
}
bool Engine::process(const double* x, double* y, double r, Mode m, bool bypass) noexcept {
    double ratios[H];
    std::fill_n(ratios, H, r);
    return process(x, y, ratios, m, bypass);
}
bool Engine::process(const double* x, double* y, const double* r, Mode m, bool bypass) noexcept {
    if (!y) return false;
    auto fail = [&] {
        std::fill_n(y, H, 0.);
        return false;
    };
    if (!x || (m == Mode::Manual && !r) ||
        (m != Mode::Manual && m != Mode::Singing && m != Mode::Speech))
        return fail();
    for (int i = 0; i < H; i++) {
        if (!(std::abs(x[i]) <= 1.e12)) return fail();
        if (m == Mode::Manual && !(r[i] >= .8 && r[i] <= 1.2)) return fail();
    }
    double tmp[H];
    if (m == Mode::Manual) std::copy_n(r, H, p->f.ratio);
    p->process(x, tmp, m);
    for (double z : tmp)
        if (!std::isfinite(z)) {
            reset();
            return fail();
        }
    // Returning the ratio to unity leaves an accumulated phase difference.
    // Blend the two time-aligned signals only when Auto changes dry/wet route.
    // Keep tracking under bypass, which always takes the exact dry path.
    const bool autoDry = m != Mode::Manual && p->front.dryAuto();
    const double* output = bypass || autoDry ? x : tmp;
    int i = 0;
    if (!bypass && p->lastAutoDry && *p->lastAutoDry != autoDry) {
        static_assert(autoTransitionSamples > 1 && autoTransitionSamples <= H);
        const double* from = autoDry ? tmp : x;
        for (; i < autoTransitionSamples - 1; ++i) {
            const double t = double(i) / (autoTransitionSamples - 1);
            y[i] = std::lerp(from[i], output[i], t * t * (3. - 2. * t));
        }
    }
    if (output != y) std::copy_n(output + i, H - i, y + i);
    p->lastAutoDry = autoDry;
    return true;
}
} // namespace convturn

#include "staged.inc"
