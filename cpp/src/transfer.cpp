// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "transfer_kernels.inc"

namespace convturn {
void Transfer::bind(int a, int b) noexcept {
    remap(mid, a, b);
    remap(upper, a, b);
}
void Transfer::apply(Frame& f) noexcept {
    double freq = mean(f.hz);
    int m = 0, n = 0;
    while (m < f.n && (m + 1) * freq < 4200)
        m++;
    while (n < f.n && (n + 1) * freq < 13800)
        n++;
    if (!f.live) {
        std::fill_n(mid, K, 0.);
        std::fill_n(upper, K, 0.);
    }
    bool changing = std::any_of(f.ratio, f.ratio + H, [](double r) { return r != 1; });
    double power[U]{};
    for (int i = 0; i < H; i++)
        for (int j = 0; j < n; j++)
            power[j] += std::norm(f.dest[i][j]);
    for (int j = 0; j < n; j++)
        power[j] /= H;
    double ready = ramp((f.active * freq / SR - 2.75) / 1.25);
    Mid low;
    Upper high(freq);
    fluctuation = 0;
    bool color = f.frequency[0] != 0 && changing && ready > 0;
    if (f.frequency[0]) {
        if (color) low.init(f, power, m, freq);
        high.init(f, *this, power, n, freq, color);
    } else
        previousN = 0;
    double fast[U], slow[U], a = std::exp(-.1), b = std::exp(-1.);
    std::copy_n(upper, n, fast);
    std::copy_n(upper, n, slow);
    double prior = f.live ? lastControl : f.ratio[0], travel = 0;
    double v[U]{}, w[M]{};
    for (int i = 0; i < H; i++) {
        double r = f.ratio[i];
        if (!i || r != f.ratio[i - 1]) {
            if (color && r != 1)
                low.gains(r, w);
            else
                std::fill_n(w, m, 0.);
            if (high.active && r != 1) high.gains(r, v);
        }
        for (int j = 0; j < m; j++) {
            mid[j] = (1 - a) * (ready * w[j]) + a * mid[j];
            f.dest[i][j] *= 1 + mid[j];
        }
        travel = std::max(travel, std::abs(r - prior));
        for (int j = 0; j < n; j++) {
            double target = r == 1 ? 0 : ready * v[j];
            slow[j] = (1 - a) * target + a * slow[j];
            fast[j] = (1 - b) * target + b * fast[j];
            upper[j] = slow[j] + ramp(2 * travel * (j + 1)) * (fast[j] - slow[j]);
            f.dest[i][j] *= 1 + upper[j];
        }
    }
    lastControl = f.ratio[H - 1];
    std::fill(mid + m, mid + K, 0.);
    std::fill(upper + n, upper + K, 0.);
}
} // namespace convturn
