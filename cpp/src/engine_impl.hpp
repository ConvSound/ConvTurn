// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "continuity.hpp"
#include "pressure.hpp"
#include "transfer.hpp"
#ifdef CT_PROFILE
#include <chrono>
#endif
namespace convturn {
struct Engine::Impl {
    explicit Impl(const AutoSettings& settings) : front(settings), dryAuto(settings.strength == 0.) {}
#ifdef CT_PROFILE
    std::chrono::steady_clock::time_point ts[10]{};
#endif
    Frame f;
    Front front;
    const bool dryAuto;
    Pressure pressure;
    Transfer transfer;
    Clock clock;
    Carrier carrier;
    Link link;
    Matrix uncolored{};
    bool shifted = false, rendered = false;
    double distance = 0;
    int bindA = 0, bindB = 0;
    void reset() noexcept;
    void retire() noexcept;
    void bind(int, int) noexcept;
    void render(const double*, double*) noexcept;
    void produce(const double*, double*) noexcept;
    void process(const double*, double*, Mode) noexcept;
};
} // namespace convturn
