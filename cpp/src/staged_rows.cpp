// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// A separate TU keeps the original row operator's code generation intact.
#include "transfer_kernels.inc"

#include "staged_rows.hpp"
#include <cstring>
#include <type_traits>

namespace convturn {
namespace {
struct Rows final : RowRequests {
    // Small bounded per-hop cache of exact requests, not of smoothed gains.
    struct Row {
        double ratio, low[M], high[U];
    } cache[8]{};
    Mid low;
    // Persistent destination for the active upper profile across row deliveries.
    Upper high{SR};
    double fast[U], slow[U], mix[U];
    double evaluated = -1.;
    double prior = 1., travel = 0., ready = 0.;
    int m = 0, n = 0, used = 0, next = 0;
    Row* last = nullptr;
    bool color = false;

    void prepare(Frame& f, Transfer& t) noexcept override {
        const double freq = mean(f.hz);
        m = n = used = next = 0;
        last = nullptr;
        while (m < f.n && (m + 1) * freq < 4200)
            m++;
        while (n < f.n && (n + 1) * freq < 13800)
            n++;
        if (!f.live) {
            std::fill_n(t.mid, K, 0.);
            std::fill_n(t.upper, K, 0.);
        }
        const bool changing = std::any_of(f.ratio, f.ratio + H, [](double r) { return r != 1.; });
        // Keep both inputs to the variance reduction local as in Transfer::apply.
        // Their storage affects vectorization and fused rounding in native builds.
        double power[U]{};
        for (int i = 0; i < H; i++)
            for (int j = 0; j < n; j++)
                power[j] += std::norm(f.dest[i][j]);
        for (int j = 0; j < n; j++)
            power[j] /= H;
        ready = ramp((f.active * freq / SR - 2.75) / 1.25);
        Upper upper(freq);
        t.fluctuation = 0.;
        color = f.frequency[0] != 0 && changing && ready > 0;
        if (f.frequency[0]) {
            if (color) {
                // Mid's input uses 14 padded orders on each side. It was
                // previously a new local; clear the tail after a grid shrink.
                std::fill_n(low.pad + 14 + m, 14, 0.);
                low.init(f, power, m, freq);
            }
            upper.init(f, t, power, n, freq, color);
        } else
            t.previousN = 0;
        static_assert(std::is_trivially_copyable_v<Upper>);
        // Copy the complete representation only when gains will use it. Inactive
        // and unused array tails need never be read as floating-point values.
        if (upper.active)
            std::memcpy(&high, &upper, sizeof upper);
        else
            high.active = false;
        std::copy_n(t.upper, n, fast);
        std::copy_n(t.upper, n, slow);
        prior = f.live ? t.lastControl : f.ratio[0];
        travel = 0.;
        evaluated = -1.;
    }

    Row* request(double r) noexcept {
        if (last && r == last->ratio) return last;
        for (int i = 0; i < used; ++i)
            if (cache[i].ratio == r) return &cache[i];
        auto& row = cache[next];
        used = std::min(used + 1, 8);
        next = (next + 1) % 8;
        row.ratio = r;
        if (color && r != 1.)
            low.gains(r, row.low);
        else
            std::fill_n(row.low, m, 0.);
        std::fill_n(row.high, n, 0.);
        if (high.active && r != 1.) high.gains(r, row.high);
        return &row;
    }

    void apply(Frame& f, Transfer& t, int first, int stop) noexcept override {
        const double a = std::exp(-.1), b = std::exp(-1.);
        for (int i = first; i < stop; i++) {
            const double r = f.ratio[i];
            last = request(r);
            for (int j = 0; j < m; j++) {
                t.mid[j] = (1 - a) * (ready * last->low[j]) + a * t.mid[j];
                f.dest[i][j] *= 1 + t.mid[j];
            }
            travel = std::max(travel, std::abs(r - prior));
            // Only the ramp weights depend on the maximum excursion. The
            // filter states below must advance even at a constant ratio.
            if (travel != evaluated) {
                for (int j = 0; j < n; ++j)
                    mix[j] = ramp(2 * travel * (j + 1));
                evaluated = travel;
            }
            for (int j = 0; j < n; j++) {
                double target = r == 1. ? 0. : ready * last->high[j];
                slow[j] = (1 - a) * target + a * slow[j];
                fast[j] = (1 - b) * target + b * fast[j];
                t.upper[j] = slow[j] + mix[j] * (fast[j] - slow[j]);
                f.dest[i][j] *= 1 + t.upper[j];
            }
        }
        if (stop == H) {
            t.lastControl = f.ratio[H - 1];
            std::fill(t.mid + m, t.mid + K, 0.);
            std::fill(t.upper + n, t.upper + K, 0.);
        }
    }
};
} // namespace
std::unique_ptr<RowRequests> makeRowRequests() {
    return std::make_unique<Rows>();
}
} // namespace convturn
