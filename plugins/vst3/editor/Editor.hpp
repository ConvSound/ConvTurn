// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "public.sdk/source/vst/vsteditcontroller.h"
#include <vector>

namespace ctplugin {
inline constexpr char rateMessage[] = "ConvTurnRT/SetupRate";
inline constexpr char rateKey[] = "Hz";

// The host calls IEditController on its UI thread. Keep the editor bridge
// here, outside the processor, with no polling or shared audio state.
class NativeController : public Steinberg::Vst::EditController {
  public:
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString name) override;
    Steinberg::tresult PLUGIN_API setKnobMode(Steinberg::Vst::KnobMode mode) override {
        return mode == Steinberg::Vst::kLinearMode ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID id,
                                                     Steinberg::Vst::ParamValue value) override;
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage* message) override;
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint* peer) override;
    void editorAttached(Steinberg::Vst::EditorView*) override;
    void editorRemoved(Steinberg::Vst::EditorView*) override;
    bool dark() const { return dark_; }
    double rate() const { return rate_; } // Zero means no setup message received.
    void toggleAppearance();

  private:
    // Attached views hold a strong reference to this controller. These are
    // non-owning so closing the last view cannot form a retain cycle.
    std::vector<Steinberg::Vst::EditorView*> views_;
    static void refreshView(Steinberg::Vst::EditorView* view);
    void refreshViews();
    bool dark_ = false;
    double rate_ = 0.;
};
} // namespace ctplugin
