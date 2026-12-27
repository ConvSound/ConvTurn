// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "front.hpp"
#include <cstdint>
namespace convturn {
struct Clock {
    double phase{};
    std::int64_t turns{};
    void finish(double angle) noexcept;
    void bind(int a, int b) noexcept;
    void tick(Frame&) noexcept;
};
struct Carrier {
    static constexpr int span = 12 * H;
    int age = span;
    double frequency = 0, travel = 0, amount = 0, left[2]{}, extra = 0, offset[K]{};
    bool active() const { return age < span; }
    bool supported(const Frame&, Front&, double old) const noexcept;
    bool returns(const double*, double now) const noexcept;
    void bind(int a, int b) noexcept;
    void start(const Frame&, const double*, double*, double phase, double freq) noexcept;
    void advance(const Frame&, const double*, double*, bool shifted) noexcept;
};
struct Link {
    double tail[25]{}, travel = 0;
    int order = 0;
    C phase = 1.;
    void bind(int a, int b) noexcept;
    void handoff(const Frame&, double peak, double theta) noexcept;
    void meet(const double*, double*) const noexcept;
};
} // namespace convturn
