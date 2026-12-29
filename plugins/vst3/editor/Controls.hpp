// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Editor.hpp"
#include "../ids.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace ctplugin {
// Both views edit the same controller. Retain the ID of an open gesture:
// host automation may reassign the dial before mouse-up.
class Controls {
  public:
    NativeController* owner = nullptr;
    int value(ParameterId id) const { return stepValue(id, owner->getParamNormalized(id)); }
    double plain(ParameterId id) const {
        return owner->normalizedParamToPlain(id, owner->getParamNormalized(id));
    }
    double dialPosition(int mode) const {
        const auto id = dialParameter(mode);
        return mode ? double(value(id)) / steps[id] : owner->getParamNormalized(id);
    }
    void finish() {
        if (drag_ != Steinberg::Vst::kNoParamId) {
            const auto id = drag_;
            drag_ = Steinberg::Vst::kNoParamId;
            owner->endEdit(id);
        }
    }
    bool set(ParameterId id, double n, bool drag = false) {
        if (!owner || !std::isfinite(n)) return false;
        n = std::clamp(n, 0., 1.);
        if (!drag || drag_ != id) finish();
        const double previous = owner->getParamNormalized(id);
        if (steps[id] ? stepValue(id, previous) == stepValue(id, n) : std::abs(previous - n) < 1.e-12)
            return false;
        // Start only on an effective change. A click without movement or
        // a hit at the limit must not generate a phantom automation edit.
        if (drag_ != id) {
            if (owner->beginEdit(id) != Steinberg::kResultOk) return false;
            if (drag) drag_ = id;
        }
        owner->setParamNormalized(id, n);
        const bool accepted = owner->performEdit(id, n) == Steinberg::kResultOk;
        if (!accepted && owner->getParamNormalized(id) == n) owner->setParamNormalized(id, previous);
        if (!drag) owner->endEdit(id);
        return accepted;
    }
    bool changeDial(int mode, double amount, bool drag = false) {
        if (!owner || !std::isfinite(amount)) return false;
        const auto id = dialParameter(mode);
        auto n = owner->plainParamToNormalized(id, clampDial(mode, amount));
        if (n < 1.e-12) n = 0.;
        if (n > 1. - 1.e-12) n = 1.;
        return set(id, n, drag);
    }
    static double clampDial(int mode, double v) {
        return mode ? std::clamp(v, 0., 200.) : std::clamp(v, 12. * std::log2(.8), 12. * std::log2(1.2));
    }
    bool dragDial(int mode, double& start, double dy, bool fine) {
        const double step = mode ? (fine ? .1 : 1.) : (fine ? .002 : .02);
        start = clampDial(mode, start + dy * step);
        if (mode || start <= 12. * std::log2(.8) || start >= 12. * std::log2(1.2))
            return changeDial(mode, start, true);
        return changeDial(mode, std::round(start * 100.) / 100., true);
    }
    bool stepKey(int offset) { return set(Tonic, double((value(Tonic) + offset + 12) % 12) / 11.); }
    bool strength(double percent, bool drag = false) {
        return set(Strength, std::round(percent) / 100., drag);
    }
    // A track click may be the first half of a reset. Only a real drag
    // edits immediately. A delayed single click must not override automation
    // or interrupt a gesture that started while the timer was running.
    void startStrength(double x) {
        startX_ = x;
        priorStrength_ = owner->getParamNormalized(Strength);
        moved_ = false;
    }
    void dragStrength(double x) {
        moved_ |= std::abs(x - startX_) >= 3.;
        if (moved_) strength(100. * (x - 8.) / 224., true);
    }
    bool canClickStrength() const {
        return owner && !moved_ && drag_ == Steinberg::Vst::kNoParamId &&
               owner->getParamNormalized(Strength) == priorStrength_;
    }
    void clickStrength() {
        if (canClickStrength()) strength(100. * (startX_ - 8.) / 224.);
    }

  private:
    Steinberg::Vst::ParamID drag_ = Steinberg::Vst::kNoParamId;
    double startX_ = 0., priorStrength_ = 0.;
    bool moved_ = false;
};

inline double dialAngle(bool retune, double value) {
    return (retune ? (value - 100.) * 1.35 : value * 38.) * std::numbers::pi / 180.;
}

// Major ticks every 25 ms or semitone. Pitch zero remains vertical even
// though the range is asymmetric. Retune spans a 270-degree arc.
template <class Tick> void dialTicks(bool retune, Tick tick) {
    if (retune) {
        for (int i = 0; i <= 80; ++i)
            tick(i * 2.5, i % 10 == 0, i % 5 == 0);
    } else {
        for (int i = -38; i <= 31; ++i)
            tick(i / 10., i % 10 == 0, i % 5 == 0);
        for (double v : {12. * std::log2(.8), 12. * std::log2(1.2)})
            tick(v, false, true);
    }
}
} // namespace ctplugin
