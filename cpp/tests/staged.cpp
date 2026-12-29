// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include <convturn/Staged.hpp>
#include "engine_impl.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

using namespace convturn;
namespace {
using Block = std::array<double, H>;
int hop = 0;
void check(bool ok, const char* what, int row = -1) {
    if (!ok) {
        std::fprintf(stderr, "staged hop=%d row=%d %s\n", hop, row, what);
        std::exit(1);
    }
}
template <class T>
void exact(const T* a, const T* b, int n, const char* what, int row = -1) {
    check(!std::memcmp(a, b, n * sizeof(T)), what, row);
}

void state(const Engine::Impl& a, const Engine::Impl& b) {
    check(a.shifted == b.shifted && a.rendered == b.rendered && a.distance == b.distance &&
              a.lastAutoDry == b.lastAutoDry && a.bindA == b.bindA && a.bindB == b.bindB,
          "engine");
    check(a.f.live == b.f.live && a.f.n == b.f.n && a.f.m == b.f.m && a.f.oldLen == b.f.oldLen &&
              a.f.birth == b.f.birth && a.f.revisionLen == b.f.revisionLen &&
              a.f.target == b.f.target && a.f.note == b.f.note,
          "frame");
    check(a.clock.phase == b.clock.phase && a.clock.turns == b.clock.turns &&
              a.link.phase == b.link.phase && a.link.order == b.link.order &&
              a.link.travel == b.link.travel && a.carrier.age == b.carrier.age,
          "handoff");
    check(a.transfer.lastControl == b.transfer.lastControl &&
              a.transfer.previousN == b.transfer.previousN &&
              a.transfer.previousF == b.transfer.previousF &&
              a.transfer.fluctuation == b.transfer.fluctuation,
          "profile");
    exact(a.transfer.previous, b.transfer.previous, a.transfer.previousN, "previous");
    exact(a.transfer.mid, b.transfer.mid, K, "mid");
    exact(a.transfer.upper, b.transfer.upper, K, "upper");
    exact(a.link.tail, b.link.tail, 25, "tail");
    exact(a.f.path, b.f.path, a.f.oldLen, "path");
    exact(a.f.ratio, b.f.ratio, H, "ratios");
    exact(a.f.theta, b.f.theta, H, "theta");
    exact(a.f.keep, b.f.keep, H, "coupling");
    if (!a.rendered || !a.f.n) return;
    exact(a.f.fallback[H - 1], b.f.fallback[H - 1], a.f.n, "fallback seed");
    const bool skipped = std::isnan(b.f.fallback[0][0].real());
    for (int j = 0; j < H; ++j) {
        exact(a.f.z[j], b.f.z[j], a.f.n, "source", j);
        exact(a.f.dest[j], b.f.dest[j], a.f.n, "destination", j);
        exact(a.f.w[j], b.f.w[j], a.f.n, "rotations", j);
        if (skipped && j < H - 1) {
            for (int k = 0; k < a.f.n; ++k)
                check(std::isnan(b.f.fallback[j][k].real()) && std::isnan(b.f.fallback[j][k].imag()),
                      "partial fallback write", j);
        } else
            exact(a.f.fallback[j], b.f.fallback[j], a.f.n, "fallback", j);
    }
}

InputHop make(double& phase) {
    InputHop x;
    x.mode = hop % 91 < 41 ? Mode::Manual : hop % 91 < 68 ? Mode::Singing : Mode::Speech;
    x.tuning = {.tonic = (hop / 11) % 12, .scale = Scale((hop / 13) % 3),
                .strength = std::array{1., .0, .01, .05, 1., .1, 0., 1.}[hop % 8],
                .singingRetuneMs = std::array{0., 14., 80., 200.}[(hop / 3) % 4],
                .speechRetuneMs = std::array{200., 80., 14., 0.}[(hop / 5) % 4]};
    const double hz = std::array{108.4, 216.8, 444., 84.5, 313., 156.5, 193., 96.5}[hop / 32];
    for (int i = 0; i < H; ++i) {
        double a = (hop >= 81 && hop < 91) || (hop >= 145 && hop < 155) ? 0. : .25;
        if ((hop % 11 == 1 && i > 75) || (hop % 11 == 2 && i < 67)) a *= .2;
        x.samples[i] = a * (std::cos(phase) + .36 * std::sin(2 * phase) +
                            .2 * std::cos(3 * phase) + .08 * std::sin(19 * phase));
        phase += TAU * hz / SR;
        x.bypass[i] = (hop * H + i) % 183 < 19 || hop % 31 == 17 || i == H - 1;
        x.ratios[i] = hop % 7 == 2 ? 1. : hop % 7 == 3 ? std::exp2(1. / 12.) :
                      .8 + .4 * ((i * 3 + hop * 47) % 1024) / 1024.;
    }
    return x;
}

void scenario(bool offset) {
    Engine ref;
    StagedEngine stage;
    const Block zero{};
    Block expected{};
    double phase = 0.;
    int resets = 0, sliced = 0, onset = 0, skipped = 0;
    auto initial = [&] {
        check(stage.ready() == H && !stage.deliver(-1) && !stage.deliver(H + 1), "bounds");
        exact(stage.deliver(H), zero.data(), H, "initial silence");
    };
    initial();
    check(!stage.launch(InputHop{}, 0, false), "invalid quantum");
    for (hop = 0; hop < 256; ++hop) {
        auto input = make(phase);
        check(ref.setAutoSettings(input.tuning), "settings");
        check(ref.process(input.samples.data(), expected.data(), input.ratios.data(), input.mode),
              "reference");
        for (int i = 0; i < H; ++i)
            if (input.bypass[i]) expected[i] = input.samples[i];

        // A skipped fallback row must not be read. The last row must always
        // be written and seed the next hop, even after a reset during delivery.
        auto& frame = const_cast<Frame&>(stage.diagnostics().f);
        const double nan = std::numeric_limits<double>::quiet_NaN();
        for (auto& row : frame.fallback)
            std::fill_n(row, K, C{nan, nan});
        const bool active = frame.live;
        const int q = offset ? std::array{64, 128, 2, 3, 17, 127, 129, 255}[hop % 8]
                             : std::array{64, 128, 256, 512}[hop % 4];
        check(stage.launch(input, q, offset), "launch");
        const int before = stage.ready();
        check(stage.deliver(0) && stage.ready() == before, "zero-length request advanced");
        if (stage.ready() < H)
            check(!stage.launch(input, q, offset), "overwrote an incomplete hop");
        input.samples.fill(-9.);
        input.ratios.fill(9.);
        input.bypass.fill(true);
        input.tuning.tonic = 12;
        input.mode = Mode::Speech;
        for (int due : {1, 2, 3, 5, 17, 33, 64, 65, 96, 127, 128, 159, 175, 207, 255, 256}) {
            const double* output = stage.deliver(due);
            check(output && stage.ready() >= due, "late", due);
            // Recheck the entire prefix each time, including already visible samples.
            exact(expected.data(), output, due, "delivery", due);
            if (due == 1 && stage.ready() == 1) {
                check(stage.tiled(), "missing row scheduler");
                ++sliced;
                if (!active) ++onset;
            }
            if (due == 17 && stage.ready() < H && (hop == 13 || hop == 49 || hop == 111)) {
                stage.reset();
                ref.reset();
                initial();
                ++resets;
                break;
            }
        }
        state(ref.diagnostics(), stage.diagnostics());
        if (stage.diagnostics().rendered && frame.n && std::isnan(frame.fallback[0][0].real())) {
            check(active && !frame.restart && !frame.changed && !frame.revisionLen, "unsafe skip");
            ++skipped;
        }
    }
    check(skipped > 0, "fallback skip not exercised");
    if (offset) check(sliced && onset && resets, "missing split, onset or partial reset coverage");
    std::printf("offset=%d hops=%d firstRowOnly=%d onset=%d resetDuringSlice=%d skipped=%d\n",
                offset, hop, sliced, onset, resets, skipped);
}
} // namespace

int main() {
    scenario(false);
    scenario(true);
}
