// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "front.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <stdexcept>

namespace {
using namespace convturn;
using Block = std::array<double, blockSize>;

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "Auto test failed: %s\n", message);
        std::exit(1);
    }
}

void invalid(AutoSettings settings) {
    try {
        Engine invalidEngine(settings);
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, "accepted invalid settings");
}

// Exercise the selector independently of analysis and waveform synthesis.
void note(Front& front, Frame& f, double midi, Mode mode) {
    f.voiced = true;
    std::fill_n(f.frequency, H, 440. * std::exp2((midi - 69.) / 12.));
    front.controls(f, mode);
}

void selection() {
    auto f = std::make_unique<Frame>();
    for (int tonic = 0; tonic < 12; ++tonic) {
        for (Scale scale : {Scale::Major, Scale::Minor}) {
            Front front({.tonic = tonic, .scale = scale, .retuneMs = 0.});
            // A pitch just below the major third is closer to the minor
            // third than the fourth in a natural minor scale.
            note(front, *f, 48. + tonic + 3.7, Mode::Speech);
            require(f->target == 48 + tonic + (scale == Scale::Major ? 4 : 3), "tonic and third");
            note(front, *f, 48. + tonic + 10.6, Mode::Speech);
            require(f->target == 48 + tonic + (scale == Scale::Major ? 11 : 10), "seventh");
        }
    }

    Front minor({.scale = Scale::Minor, .retuneMs = 0.});
    note(minor, *f, 68.8, Mode::Speech);
    require(f->target == 68, "initial A flat");
    note(minor, *f, 69.05, Mode::Speech);
    require(f->target == 68, "ten-cent hold beyond midpoint");
    note(minor, *f, 69.3, Mode::Speech);
    require(f->target == 70, "new B flat");
    f->voiced = false;
    minor.controls(*f, Mode::Speech);
    require(f->ratio[0] == 1., "unvoiced resets ratio");
    note(minor, *f, 68.95, Mode::Speech);
    require(f->target == 68, "unvoiced resets hysteresis");
}

void smoothing() {
    auto f = std::make_unique<Frame>();
    for (auto time : {std::optional<double>{}, std::optional{0.}, std::optional{35.}}) {
        Front front({.tonic = 10, .scale = Scale::Minor, .strength = .7, .retuneMs = time});
        for (auto mode : {Mode::Speech, Mode::Singing, Mode::Speech}) {
            note(front, *f, 61.8, mode);
            require(f->target == 61, "B flat minor selects D flat");
            const double ms = time.value_or(mode == Mode::Singing ? 14. : 80.);
            const double alpha = ms == 0. ? 1. : -std::expm1(-1000. * (H / SR) / ms);
            const double trust = mode == Mode::Singing ? .18 : 1.;
            const double cents = -80. * .7 * alpha * trust;
            for (double ratio : f->ratio)
                require(std::abs(1200. * std::log2(ratio) - cents) < 1e-9,
                        "smoothing time, strength and mode change");
        }
    }
}

void glide() {
    Front full, half({.strength = .5});
    auto f = std::make_unique<Frame>();
    double previous = 0.;
    bool crossed = false;
    for (int i = 0; i < 72; ++i) {
        const double midi = 68.35 + .40 * std::clamp(i - 16, 0, 39) / 39.;
        note(full, *f, midi, Mode::Singing);
        const double cents = 1200. * std::log2(f->ratio[0]);
        note(half, *f, midi, Mode::Singing);
        const double softened = 1200. * std::log2(f->ratio[0]);
        require(std::abs(softened - .5 * cents) < 1e-9, "strength also scales the handoff limit");
        if (!crossed && f->target == 69) {
            require(std::abs(cents - previous - 4.) < 1e-9, "reversal limited to four cents");
            crossed = true;
        }
        previous = cents;
    }
    require(crossed, "slow rise crossed the neighboring key");
}

Block signal(int block) {
    Block x;
    for (int i = 0; i < H; ++i) {
        const double phase = TAU * 187.5 * (block * H + i) / SR;
        x[i] = .2 * std::cos(phase) + .08 * std::sin(2 * phase) + .06 * std::sin(3 * phase);
    }
    return x;
}

void playback() {
    const AutoSettings settings{.tonic = 2, .scale = Scale::Major, .strength = .5, .retuneMs = 25.};
    Engine a(settings), b(settings), zero(AutoSettings{.strength = 0.});
    Block y, reference;
    bool heardShift = false;
    for (int i = 0; i < 24; ++i) {
        const auto x = signal(i);
        require(a.process(x.data(), y.data(), 1.05), "manual accepts configured stream");
        require(zero.process(x.data(), reference.data(), 1.05), "manual ignores strength");
        require(y == reference, "manual matches regardless of configuration");
        heardShift |= y != x;
    }
    require(heardShift, "manual shifted the test signal");
    a.reset();
    heardShift = false;
    for (int i = 0; i < 32; ++i) {
        const auto x = signal(i);
        const bool bypass = i < 16;
        require(a.process(x.data(), y.data(), nullptr, Mode::Singing, bypass), "configured Auto");
        require(b.process(x.data(), reference.data(), 1., Mode::Singing), "fresh Auto");
        require(y == (bypass ? x : reference), "reset and warm bypass");
        heardShift |= y != x;
        require(zero.process(x.data(), y.data(), 1., Mode::Speech), "zero strength after manual");
        require(y == x, "zero strength returns the unmodified block");
    }
    require(heardShift, "configured Auto shifted the test signal");
}
} // namespace

int main() {
    invalid({.tonic = -1});
    invalid({.tonic = 12});
    invalid({.scale = static_cast<Scale>(99)});
    invalid({.strength = 1.01});
    for (double bad :
         {-0.01, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        invalid({.strength = bad});
        invalid({.retuneMs = bad});
    }
    selection();
    smoothing();
    glide();
    playback();
}
