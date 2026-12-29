// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <memory>
#include <optional>

namespace convturn {

inline constexpr int blockSize = 256;
inline constexpr int sampleRate = 48000;
inline constexpr int autoTransitionSamples = 96;

enum class Mode { Manual, Singing, Speech };
enum class Scale { Chromatic, Major, Minor }; // Minor uses the natural minor scale.

// The two Auto modes share a scale and strength, but remember separate times.
struct AutoSettings {
    int tonic = 0; // C = 0, C sharp / D flat = 1, ..., B = 11.
    Scale scale = Scale::Chromatic;
    double strength = 1.0; // 0 selects dry audio, 1 applies the full correction.
    // A mode-specific time overrides the shared time. All times are finite
    // and nonnegative. Omit both levels for Singing 14 ms and Speech 80 ms.
    std::optional<double> retuneMs = std::nullopt;
    std::optional<double> singingRetuneMs = std::nullopt;
    std::optional<double> speechRetuneMs = std::nullopt;
};

// Construct one engine per mono stream off the audio thread. Calls on the same
// instance must be serialized. All processing workspace is reserved up front.
class Engine {
  public:
    Engine();
    // Throws std::invalid_argument for an invalid tonic, scale, strength or time.
    explicit Engine(AutoSettings settings);
    ~Engine();

    // Replace the complete configuration between process calls. Safe on the
    // audio thread. Returns false without changing anything on invalid input.
    bool setAutoSettings(const AutoSettings& settings) noexcept;

    // Clear stream history while keeping the latest Auto settings.
    void reset() noexcept;

    // Each buffer holds blockSize doubles. Input and output may alias.
    // Manual takes a multiplier in [0.8, 1.2] per sample or a single constant.
    // Singing and Speech ignore ratios. Entering or leaving zero-strength Auto
    // blends wet and dry from sample 0 to autoTransitionSamples - 1 inclusive.
    // The first block after reset has no blend. Bypass returns the dry block while
    // keeping the stream warm. Invalid input clears output and returns false
    // without advancing the stream.
    bool process(const double* in, double* out, const double* ratios, Mode mode = Mode::Manual,
                 bool bypass = false) noexcept;
    bool process(const double* in, double* out, double ratio, Mode mode = Mode::Manual,
                 bool bypass = false) noexcept;

    // Internal diagnostics for the in-tree tests.
    struct Impl;
    const Impl& diagnostics() const noexcept { return *p; }

  private:
    std::unique_ptr<Impl> p;
};

} // namespace convturn
