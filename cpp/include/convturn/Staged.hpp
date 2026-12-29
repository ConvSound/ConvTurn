// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Engine.hpp"
#include <array>

namespace convturn {
// Internal 48 kHz mono scheduler. A pending hop owns every input,
// including the original dry path. No host pointers survive process().
struct InputHop {
    std::array<double, blockSize> samples{}, ratios{};
    std::array<bool, blockSize> bypass{};
    AutoSettings tuning{};
    Mode mode = Mode::Manual;
};
class StagedEngine {
  public:
    StagedEngine();
    ~StagedEngine();
    void reset() noexcept;
    // Called only after all samples from the preceding hop have been emitted.
    // quantum is the current callback size expressed in internal samples.
    // collision is true if this same callback must deliver part of the new hop.
    bool launch(const InputHop&, int quantum, bool collision) noexcept;
    // Materialize [0,required) before this caller writes any of those samples.
    // Valid until the next launch. The initial delivery is an all-zero hop.
    const double* deliver(int required) noexcept;
    const Engine::Impl& diagnostics() const noexcept;
    int ready() const noexcept;
    bool tiled() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace convturn
