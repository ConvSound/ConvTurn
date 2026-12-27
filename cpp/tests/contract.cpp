// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "engine_impl.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
using namespace convturn;
using Block = std::array<double, H>;
void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s\n", message);
        std::exit(1);
    }
}
Block tone(int block, double freq = 187.5) {
    Block x;
    for (int i = 0; i < H; i++) {
        double a = TAU / SR * freq * (i + block * H);
        x[i] = .11 * std::cos(a) + .06 * std::sin(2 * a) + .04 * std::cos(3 * a + .4) +
               .03 * std::sin(5 * a - .6);
        for (int k = 19; k < 43; k++)
            x[i] += .006 * std::cos(k * a + std::sin(2 * k));
    }
    return x;
}
Block run(Engine& p, const Block& x, double r, Mode mode = Mode::Manual, bool bypass = false) {
    Block y;
    require(p.process(x.data(), y.data(), r, mode, bypass), "valid block");
    require(std::all_of(y.begin(), y.end(), [](double u) { return std::isfinite(u); }),
            "finite samples");
    return y;
}
int main() {
    Engine a, b;
    constexpr double r = 1.0594630943592953;
    Block x, y, z, u;
    for (int i = 0; i < 28; i++) {
        x = tone(i);
        require(run(a, x, 1.) == x, "fresh neutral");
        y = run(b, x, r);
    }
    require(y != x, "pitch changes samples");
    a.reset();
    b.reset();
    for (int i = 0; i < 36; ++i) {
        x = tone(i);
        y = run(a, x, r);
        z = run(b, x, r, Mode::Manual, i < 26);
        require(z == (i < 26 ? x : y), "hot bypass");
        require(a.diagnostics().f.m == std::min(N, H * (i + 1)), "bounded history");
    }
    auto displaced = run(a, tone(36), 1.);
    require(displaced != tone(36), "unity retains displacement");
    for (Mode mode : {Mode::Manual, Mode::Singing, Mode::Speech}) {
        a.reset();
        Engine fresh;
        for (int i = 0; i < 80; i++) {
            x = (i >= 26 && i < 33) ? Block{} : tone(i, 218. + 2. * std::sin(i * .12));
            double p = i % 2 ? .8 : 1.2;
            y = run(a, x, p, mode);
            require(y == run(fresh, x, p, mode), "reset replay");
            if (i == 32) require(!a.diagnostics().f.live && y == x, "silence resets voice");
        }
        require(a.diagnostics().f.live, "voice re-entry");
    }
    for (double bad : {-1., .79999999, 1.20000001, std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::infinity()}) {
        x = tone(0);
        u.fill(1.);
        u[255] = bad;
        require(!a.process(x.data(), y.data(), u.data()) && y == Block{}, "invalid ratio");
    }
    for (double bad :
         {std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity(), 1.e200}) {
        x = tone(0);
        x[88] = bad;
        require(!a.process(x.data(), y.data(), 1.) && y == Block{}, "reject nonfinite or unsafe input");
    }
    a.reset();
    b.reset();
    for (int i = 0; i < 32; ++i) {
        x = tone(i);
        u.fill(r);
        z = x;
        require(a.process(z.data(), z.data(), u.data()) && z == run(b, x, r),
                "in-place and scalar equality");
    }
    for (int cut : {1, 2, 7, 31, 63, 127, 129, 239, 255}) {
        a.reset();
        b.reset();
        for (int i = 0; i < 20; i++) {
            x = tone(i);
            y = run(a, x, r);
            z = run(b, x, r);
            require(y == z, "same prefix");
        }
        x = tone(20);
        u.fill(r);
        for (int j = cut; j < H; j++)
            u[j] = .8 + .399 * (j - cut) / (H - cut);
        y = run(a, x, r);
        require(b.process(x.data(), z.data(), u.data()), "varying ratio");
        require(std::equal(y.begin(), y.begin() + cut, z.begin()),
                "later control cannot affect earlier output");
        require(!std::equal(y.begin() + cut, y.end(), z.begin() + cut), "suffix changes");
    }
    // Identical received block, unrelated following audio/commands.
    std::array<double, 2 * H> input{}, control{};
    for (int kind = 0; kind < 2; kind++) {
        a.reset();
        b.reset();
        for (int i = 0; i < 20; i++) {
            x = tone(i);
            run(a, x, r);
            run(b, x, r);
        }
        x = tone(20);
        std::copy(x.begin(), x.end(), input.begin());
        control.fill(r);
        require(a.process(input.data(), y.data(), control.data()), "first input");
        if (kind)
            std::fill_n(input.data() + H, H, .2);
        else
            std::fill_n(control.data() + H, H, .8);
        require(b.process(input.data(), z.data(), control.data()) && y == z,
                "future memory independence");
        Block old = z;
        require(b.process(input.data() + H, x.data(), control.data() + H) && z == old,
                "committed output stable");
    }
    for (double level : {1.e-310, 1.e-18, 1.e-6, 1., 8., 1.e6}) {
        a.reset();
        for (int i = 0; i < 24; i++) {
            for (int j = 0; j < H; j++)
                x[j] = level * ((i % 6 == 0) ? (j == 255)
                                : i % 6 == 1 ? 1.
                                : i % 6 == 2 ? (j % 2 ? -1. : 1.)
                                             : std::sin(.021 * (i * H + j)));
            run(a, x, i % 2 ? .8 : 1.2);
        }
    }
    std::puts("PASS neutral, displacement, bypass, history, mode reset, loss/reentry, rejected input, "
              "in-place, control/audio prefix, finite extremes");
}
