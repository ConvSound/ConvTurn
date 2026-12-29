// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Engine.hpp"

namespace convturn {
// Host and internal sampling periods in common integer ticks. The two delays
// are FIR group delays, not the lengths of the filters.
struct StreamRate {
    int hostTicks;
    int coreTicks;
    int inputDelay;
    int outputDelay;
};

constexpr bool supportedRate(double hz) noexcept {
    return hz == 44100. || hz == sampleRate || hz == 88200. || hz == 96000.;
}
constexpr StreamRate streamRate(double hz) noexcept {
    int u = 1, d = 1;
    if (hz == 44100.) {
        u = 160;
        d = 147;
    } else if (hz == 88200.) {
        u = 80;
        d = 147;
    } else if (hz == 96000.) {
        d = 2;
    } else {
        return {1, 1, 0, 0};
    }
    const int a = 64 * (u > d ? u : d);
    const int b = a + (u - (2 * a + blockSize * d) % u) % u;
    return {u, d, a, b};
}
constexpr int latencySamples(double hz) noexcept {
    const auto [u, d, a, b] = streamRate(hz);
    return (a + b + blockSize * d) / u;
}
// Conservative silence to supply after the last source sample, including PDC.
// sustain() can hold the last twelve rows of an otherwise-quiet block.
constexpr int tailSamples(double hz) noexcept {
    if (!supportedRate(hz)) return blockSize;
    const auto [u, d, a, b] = streamRate(hz);
    return (2 * a + 2 * b + (blockSize + 12) * d) / u;
}

// Internal plug-in adapter. All calls on one instance are serialized. The
// original, public Engine continues to process one 48 kHz mono hop at a time.
struct StreamControl {
    double ratio = 1.;
    AutoSettings tuning{};
    Mode mode = Mode::Manual;
    bool bypass = false;
};

class Stream {
  public:
    // Construct or replace only during non-realtime configuration.
    Stream(double hz, int channels);
    ~Stream();
    void reset() noexcept;
    // Announce the actual callback length, then push exactly that many
    // sample frames. The host may supply a different length on every call.
    void beginBlock(int samples) noexcept;
    // On failure discard the rest of this block. The adapter resets both
    // channels, so the next beginBlock starts a fresh stream.
    bool push(double* frame, const StreamControl& control) noexcept;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace convturn
