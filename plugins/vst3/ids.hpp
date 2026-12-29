// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/vst/vsttypes.h"
#include <array>

namespace ctplugin {
inline const Steinberg::FUID processorId(0x0A8AAEE2, 0x205E4374, 0xB9DE919C, 0x5E771457);
inline const Steinberg::FUID controllerId(0xCC23CFE2, 0xF7904990, 0xA5673065, 0x59AE4B72);
// IDs are also the order of the normalized values in the component state.
enum ParameterId : Steinberg::Vst::ParamID {
    Pitch = 0,
    Auto = 1,
    Bypass = 2,
    SingingRetune = 3,
    SpeechRetune = 4,
    Tonic = 5,
    NoteScale = 6,
    Strength = 7,
    count = 8
};
using Parameters = std::array<double, count>;
inline constexpr Parameters defaults{.5, 0., 0., 14. / 200., 80. / 200., 0., 0., 1.};
inline constexpr std::array<int, count> steps{0, 2, 1, 200, 200, 11, 2, 100};
inline constexpr const char* keyNames[]{"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
inline constexpr const char* scaleNames[]{"Chromatic", "Major", "Natural minor"};

// Round to the nearest step, including Auto's original .25 and .75 boundaries.
inline int stepValue(Steinberg::Vst::ParamID id, double v) noexcept {
    if (id == Auto) return v < .25 ? 0 : v < .75 ? 1 : 2;
    if (id == Bypass) return v >= .5;
    return !(v > 0.) ? 0 : v >= 1. ? steps[id] : int(v * steps[id] + .5);
}
inline ParameterId dialParameter(int mode) noexcept {
    return mode == 0 ? Pitch : mode == 1 ? SingingRetune : SpeechRetune;
}
} // namespace ctplugin
