// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "common.hpp"

namespace convturn {
// One front end per stream. Constructor reserves all analysis workspace.
struct Front {
    explicit Front(const AutoSettings& settings = {});
    ~Front();
    Front(const Front&) = delete;
    Front& operator=(const Front&) = delete;
    void observe(Frame& f, const double* x) noexcept;
    double carrierProposal(const Frame& f, double old) noexcept;
    double peakHz() const noexcept;
    void controls(Frame& f, Mode mode) noexcept;
    void resetVoice(Frame& f) noexcept;
    void rebind(Frame& f, int a, int b) noexcept;
    void source(Frame& f) noexcept;
    void reset() noexcept;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace convturn
