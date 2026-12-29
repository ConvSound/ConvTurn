// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "public.sdk/source/vst/vsteditcontroller.h"
#include <string>
#include <vector>

namespace ctplugin {
inline constexpr char rateMessage[] = "ConvTurnRT/SetupRate";
inline constexpr char setupCleared[] = "ConvTurnRT/SetupCleared";
inline constexpr char rateKey[] = "Hz";
inline constexpr char channelsKey[] = "Channels";

// Without a setup notification only advertise capabilities. The processor
// owns the current rate and bus layout, neither belongs to preset state.
struct StreamInfo {
    std::string details = "Supports 44.1, 48, 88.2 and 96 kHz     /     Mono or stereo";
    bool dryOnly = false;
    bool operator==(const StreamInfo&) const = default;
};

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
    const StreamInfo& streamInfo() const { return stream_; }
    void toggleAppearance();

  private:
    // Attached views hold a strong reference to this controller. These are
    // non-owning so closing the last view cannot form a retain cycle.
    std::vector<Steinberg::Vst::EditorView*> views_;
    static void refreshView(Steinberg::Vst::EditorView* view);
    void refreshViews();
    bool dark_ = false;
    StreamInfo stream_;
};
} // namespace ctplugin
