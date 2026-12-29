// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "engine_impl.hpp"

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
    Front full, half({.strength = .5}), live;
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
        if (crossed) require(live.setAutoSettings({.strength = 0.}), "zero during handoff");
        note(live, *f, midi, Mode::Singing);
        if (crossed) require(f->ratio[0] == 1., "zero immediately releases the handoff limit");
        if (!crossed && f->target == 69) {
            require(std::abs(cents - previous - 4.) < 1e-9, "reversal limited to four cents");
            crossed = true;
        }
        previous = cents;
    }
    require(crossed, "slow rise crossed the neighboring key");
}

void changingStrength() {
    auto f = std::make_unique<Frame>();
    auto cents = [&] { return 1200. * std::log2(f->ratio[0]); };
    for (double ms : {0., 14., 80., 200.}) {
        const double alpha = ms == 0. ? 1. : -std::expm1(-1000. * (H / SR) / ms);
        // On a steady note, alternating positive strengths must preserve the
        // ordinary one-pole response in both directions and in both modes.
        for (auto mode : {Mode::Speech, Mode::Singing}) {
            Front front({.retuneMs = ms});
            for (int i = 0; i < 96; ++i)
                note(front, *f, 69.25, mode);
            double expected = cents();
            for (int hold : {1, 10, 20, 48}) {
                for (int i = 0; i < 4 * hold; ++i) {
                    const double strength = (i / hold) % 2 ? 1. : .01;
                    require(front.setAutoSettings({.strength = strength, .retuneMs = ms}),
                            "periodic Strength");
                    note(front, *f, 69.25, mode);
                    expected += alpha * (-25. * strength - expected);
                    require(std::abs(cents() - expected) < 1.e-8, "asymmetric retune on a held note");
                }
            }
        }
        for (double low : {.01, .05, .10}) {
            for (int drop : {40, 44, 46, 47, 48, 49, 54}) {
                Front live({.retuneMs = ms}), fixed({.strength = low, .retuneMs = ms});
                for (int i = 0; i < 260; ++i) {
                    const double midi = 68.35 + .40 * std::clamp(i - 16, 0, 39) / 39.;
                    if (i == drop)
                        require(live.setAutoSettings({.strength = low, .retuneMs = ms}),
                                "positive Strength drop");
                    note(fixed, *f, midi, Mode::Singing);
                    const double reference = cents();
                    note(live, *f, midi, Mode::Singing);
                    if (drop == 48 && i >= drop)
                        require(std::abs(cents() - reference) < 1.e-8,
                                "handoff retained full-strength offset");
                    if (i == drop + 188)
                        require(std::abs(cents() - reference) < .1,
                                "glide still offset after one second");
                }
                f->voiced = false;
                live.controls(*f, Mode::Singing);
                require(f->ratio[0] == 1. && f->target == 0., "lost voice retained target");
                note(live, *f, 69.25, Mode::Singing);
                require(std::abs(cents() + 25. * low * alpha * .18) < 1.e-8,
                        "re-entry retained old Strength");
            }
        }
    }
}

void liveControls() {
    auto f = std::make_unique<Frame>();
    Front front;
    const auto cents = [&] { return 1200. * std::log2(f->ratio[0]); };
    AutoSettings s{.retuneMs = 35., .singingRetuneMs = 0., .speechRetuneMs = 200.};
    require(front.setAutoSettings(s), "independent times");
    note(front, *f, 61.2, Mode::Speech);
    require(std::abs(cents() - 20. * std::expm1(-1000. * (H / SR) / 200.)) < 1.e-9,
            "speech uses its own time");
    note(front, *f, 61.2, Mode::Singing);
    require(std::abs(cents() + 20. * .18) < 1.e-9, "zero ms preserves singing trust");
    for (int i = 0; i < 12; ++i) {
        s.speechRetuneMs = double(i);
        require(front.setAutoSettings(s), "inactive time");
        note(front, *f, 61.2, Mode::Singing);
    }
    require(std::abs(cents() + 20.) < 1.e-9, "edits do not restart the center tracker");
    s.scale = Scale::Major;
    require(front.setAutoSettings(s), "change to major");
    note(front, *f, 61.2, Mode::Singing);
    require(f->target == 62 && std::abs(cents() - 80.) < 1.e-9,
            "C sharp is not a C major target, keep singing history");
    s.tonic = 1;
    require(front.setAutoSettings(s), "change key");
    note(front, *f, 61.2, Mode::Singing);
    require(f->target == 61 && std::abs(cents() + 20.) < 1.e-9, "D is not a C sharp major target");
    // No new trusted center during this pitch jump. Drop the invalid target
    // immediately, without holding its old correction for another 100 ms.
    s.tonic = 0;
    require(front.setAutoSettings(s), "change during glide");
    note(front, *f, 62.4, Mode::Singing); // Exceeds the 87-cent group window.
    require(f->target == 0. && f->ratio[0] == 1., "no stale held target");

    s = {.speechRetuneMs = 0.};
    require(front.setAutoSettings(s), "zero speech time");
    note(front, *f, 68.4, Mode::Speech);
    require(f->target == 68 && std::abs(cents() + 40.) < 1.e-9, "zero speech retains selector");
    s.tonic = 11;
    s.strength = 0.;
    require(front.setAutoSettings(s), "dry with chromatic key change");
    note(front, *f, 68.55, Mode::Speech);
    require(f->target == 68 && f->ratio[0] == 1., "dry retains hysteresis, clears correction");
    s.strength = .5;
    require(front.setAutoSettings(s), "resume");
    note(front, *f, 68.55, Mode::Speech);
    require(f->target == 68 && std::abs(cents() + 27.5) < 1.e-9, "resume without reselection");
    // Edit the active time without clearing the previously smoothed offset.
    // The new note is closer to 69, but 68 remains valid within hysteresis.
    s.speechRetuneMs = 50.;
    s.strength = 1.;
    require(front.setAutoSettings(s), "change active time");
    note(front, *f, 68.55, Mode::Speech);
    const double alpha = -std::expm1(-1000. * (H / SR) / 50.);
    require(f->target == 68 && std::abs(cents() + 27.5 * (1. + alpha)) < 1.e-9,
            "active edit keeps legal target and smoothed cents");
}

Block signal(int block) {
    Block x;
    for (int i = 0; i < H; ++i) {
        const double phase = TAU * 187.5 * (block * H + i) / SR;
        x[i] = .2 * std::cos(phase) + .08 * std::sin(2 * phase) + .06 * std::sin(3 * phase);
    }
    return x;
}

void reconfigure() {
    const AutoSettings s{.tonic = 1,
                         .scale = Scale::Minor,
                         .strength = .63,
                         .singingRetuneMs = 37.,
                         .speechRetuneMs = 11.};
    Engine a, b(s);
    require(a.setAutoSettings(s), "set before processing");
    for (int i = 0; i < 64; ++i) {
        auto x = signal(i);
        Block reference;
        auto mode = i < 20 ? Mode::Singing : i < 40 ? Mode::Speech : Mode::Singing;
        auto next = s;
        if (mode == Mode::Singing)
            next.speechRetuneMs = 3. * i;
        else
            next.singingRetuneMs = 3. * i;
        require(a.setAutoSettings(next), "inactive time update");
        if (i == 20) {
            a.reset();
            b.reset();
        }
        for (AutoSettings bad :
             {AutoSettings{.strength = 1.01}, AutoSettings{.tonic = 12},
              AutoSettings{.scale = static_cast<Scale>(-1)}, AutoSettings{.singingRetuneMs = -1.},
              AutoSettings{.speechRetuneMs = std::numeric_limits<double>::infinity()}})
            require(!a.setAutoSettings(bad), "invalid live update");
        require(b.process(x.data(), reference.data(), 1., mode), "reference processing");
        const bool bypass = i >= 32 && i < 36;
        const auto dry = x;
        require(a.process(x.data(), x.data(), 1., mode, bypass), "in-place settings processing");
        require(x == (bypass ? dry : reference),
                "inactive time, invalid updates or reset changed audio");
    }
    require(a.setAutoSettings({.strength = 0.}), "live zero strength");
    for (auto mode : {Mode::Singing, Mode::Speech}) {
        auto x = signal(64);
        const auto dry = x;
        require(a.process(x.data(), x.data(), 1., mode), "zero after wet");
        const int firstDry = mode == Mode::Singing ? autoTransitionSamples - 1 : 0;
        require(std::equal(x.begin() + firstDry, x.end(), dry.begin() + firstDry),
                "late transition to exact dry");
    }
}

void routing() {
    Engine engine, separate;
    auto raw = std::make_unique<Engine::Impl>(AutoSettings{});
    bool previous = false, blended = false;
    for (int i = 0; i < 72; ++i) {
        const bool restart = i == 0 || i == 46;
        if (restart) {
            engine.reset();
            separate.reset();
            raw->reset();
        }
        const auto mode = i % 7 == 0 ? Mode::Manual : i % 3 ? Mode::Singing : Mode::Speech;
        const bool bypass = i % 11 == 8;
        const AutoSettings settings{.strength = i >= 16 && i % 2 == 0 ? 0. : .7};
        const bool dry = mode != Mode::Manual && !settings.strength;
        require(engine.setAutoSettings(settings) && separate.setAutoSettings(settings) &&
                    raw->front.setAutoSettings(settings),
                "switch settings");
        const auto x = signal(i);
        auto y = x;
        Block wet, output;
        if (mode == Mode::Manual) std::fill_n(raw->f.ratio, H, 1.05);
        raw->process(x.data(), wet.data(), mode);
        require(engine.process(y.data(), y.data(), 1.05, mode, bypass), "switch in place");
        require(separate.process(x.data(), output.data(), 1.05, mode, bypass) && y == output,
                "in-place transition differs from separate output");
        for (int j = 0; j < H; ++j) {
            const double to = dry ? x[j] : wet[j];
            const double from = previous ? x[j] : wet[j];
            if (bypass) {
                require(y[j] == x[j], "hot bypass must stay dry");
            } else if (restart || previous == dry || j >= autoTransitionSamples - 1) {
                require(y[j] == to, "wrong route after blend");
            } else if (!j) {
                require(y[j] == from, "wrong first point");
            } else {
                // Independent weighted sum. The Apple DSP build can fuse
                // multiply-adds while this reference disables contraction.
                const double t = double(j) / (autoTransitionSamples - 1);
                const double w = t * t * (3. - 2. * t);
                const double expected = from * (1. - w) + to * w;
                const double bound =
                    8 * std::numeric_limits<double>::epsilon() * std::max(std::abs(from), std::abs(to));
                require(std::abs(y[j] - expected) <= bound, "wrong transition curve");
                blended |= expected != wet[j] && expected != x[j];
            }
        }
        previous = dry;
    }
    require(blended, "uninformative routing test");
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
        const int firstDry = i == 0 ? autoTransitionSamples - 1 : 0;
        require(std::equal(x.begin() + firstDry, x.end(), y.begin() + firstDry),
                "zero strength after manual transition");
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
        invalid({.singingRetuneMs = bad});
        invalid({.speechRetuneMs = bad});
    }
    selection();
    smoothing();
    glide();
    changingStrength();
    liveControls();
    reconfigure();
    routing();
    playback();
}
