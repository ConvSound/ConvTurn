// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "common.hpp"
namespace convturn {
// Construct offline. All processing scratch and state are private to one stream.
struct Pressure {
    Pressure();
    ~Pressure();
    Pressure(const Pressure&) = delete;
    Pressure& operator=(const Pressure&) = delete;
    void reset() noexcept;
    void resetVoice() noexcept;
    void rebind(Frame&, int a, int b) noexcept;
    void prepare(Frame&, double returning) noexcept;
    bool needsOnlyLastFallback(const Frame&) const noexcept;
    void estimate(Frame&) noexcept;
    // Process contiguous rows in order. The first range starts each hop.
    void rotate(Frame&, int first = 0, int stop = H) noexcept;
    void support(Frame&, const Matrix& uncolored, double weight, int first = 0, int stop = H) noexcept;

  private:
    struct Data;
    std::unique_ptr<Data> p;
};
} // namespace convturn
