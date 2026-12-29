// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include <convturn/Stream.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace convturn;
namespace {
void check(bool condition, const char* why, int rate = 0, int pos = -1) {
    if (condition) return;
    std::fprintf(stderr, "stream rate=%d pos=%d %s\n", rate, pos, why);
    std::exit(1);
}

using Frame = std::array<double, 2>;

void route(int hz, int pdc, int tail) {
    check(latencySamples(hz) == pdc && tailSamples(hz) == tail, "declared timing", hz);
    constexpr int cut = 62 * blockSize + 244;
    const int total = cut + tail + 2 * blockSize;
    std::vector<Frame> x(total), reference(total);
    for (int i = 0; i < cut; ++i) x[i] = {.5 * std::sin(i * .031), 0.};
    Stream plugin(hz, 2);
    StreamControl c;
    c.ratio = 1.065;
    // One full render, a differently sliced render with sample-accurate
    // bypass, then a zero-strength render from reset with no wet residue.
    for (int pass = 0; pass < 3; ++pass) {
        plugin.reset();
        c.mode = pass == 2 ? Mode::Speech : Mode::Manual;
        c.tuning.strength = pass == 2 ? 0. : 1.;
        auto bypass = [pass](int i) { return pass == 1 && (i % 757 < 311 || i % 256 == 255); };
        constexpr int sizes[]{1, 1, 64, 127, 3, 128, 511, 512, 17, 257, 255};
        int changed = 0, last = -1;
        for (int start = 0, j = 0; start < total; ++j) {
            int n = pass ? sizes[j % std::size(sizes)] : 256;
            n = std::min(n, total - start);
            plugin.beginBlock(n);
            for (int i = start; i < start + n; ++i) {
                c.bypass = bypass(i);
                auto y = x[i];
                check(plugin.push(y.data(), c), "push failed", hz, i);
                check(y[1] == 0. && std::isfinite(y[0]), "silent lane or finite", hz, i);
                const auto dry = i < pdc ? Frame{} : x[i - pdc];
                if (!pass) reference[i] = y;
                if (pass == 2 || i < pdc || !supportedRate(hz) || bypass(i - pdc))
                    check(y == dry, "delayed dry", hz, i);
                else
                    check(y == reference[i], "hot path or segmentation", hz, i);
                changed += y != dry;
                if (y[0] != 0.) last = i;
            }
            start += n;
        }
        check(last < cut + tail, "truncated tail", hz, last);
        if (pass == 0 && hz == sampleRate)
            check(last + 1 == cut + tail, "lost final sustain samples", hz, last);
        if (pass != 2 && supportedRate(hz)) check(changed > 1000, "inactive wet path", hz);
    }
}

void rejectedLaunch(int hz, int channels) {
    Stream s(hz, channels);
    StreamControl c;
    c.mode = Mode::Singing;
    c.tuning.strength = 2.;
    s.beginBlock(512);
    bool rejected = false;
    for (int i = 0; i < 512; ++i) {
        Frame x{.25, -.125};
        if (!s.push(x.data(), c)) {
            rejected = true;
            break;
        }
    }
    check(rejected, "accepted malformed settings", hz);
    // The failed launch had already consumed the last slot of the building
    // hop. A new callback must not try to write slot 256, even on lane two.
    const int pdc = latencySamples(hz);
    c.tuning.strength = 0.;
    s.beginBlock(pdc + 512);
    for (int i = 0; i < pdc + 512; ++i) {
        Frame x{.001 * i, -.001 * i};
        check(s.push(x.data(), c), "failed to recover", hz, i);
        const double a = .001 * std::max(0, i - pdc);
        check(x[0] == a && (channels == 1 || x[1] == -a), "stale state", hz, i);
    }
}
} // namespace

int main() {
    for (double hz : {0., -1., std::numeric_limits<double>::quiet_NaN(),
                      std::numeric_limits<double>::infinity(), 48000.}) {
        bool rejected = false;
        try {
            Stream invalid(hz, hz == 48000. ? 3 : 1);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        check(rejected, "invalid configuration");
    }
    for (int hz : {44100, 48000, 88200, 96000})
        for (int channels : {1, 2})
            rejectedLaunch(hz, channels);
    route(44100, 364, 503);
    route(48000, 256, 268);
    route(88200, 706, 963);
    route(96000, 768, 1048);
    route(32000, 256, 256);
    std::puts("stream adapter passed");
}
