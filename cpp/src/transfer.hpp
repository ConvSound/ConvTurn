// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "common.hpp"
namespace convturn {
// Mid-band and high-band gains share the raw target, never the dry residual.
struct Transfer {
    double mid[K]{}, upper[K]{}, lastControl = 1;
    double previous[K]{}, previousF = 0;
    int previousN = 0;
    double fluctuation = 0;
    void bind(int a, int b) noexcept;
    void apply(Frame& f) noexcept;
};
} // namespace convturn
