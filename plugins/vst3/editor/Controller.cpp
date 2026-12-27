// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Editor.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ctplugin {
using namespace Steinberg;
using namespace Steinberg::Vst;

void NativeController::refreshViews() {
    for (auto* view : views_)
        refreshView(view);
}

void NativeController::editorAttached(EditorView* view) {
    views_.push_back(view);
}
void NativeController::editorRemoved(EditorView* view) {
    std::erase(views_, view);
}
tresult PLUGIN_API NativeController::setParamNormalized(ParamID id, ParamValue value) {
    if (!std::isfinite(value)) return kInvalidArgument;
    const auto previous = getParamNormalized(id);
    const auto result = EditController::setParamNormalized(id, value);
    if (result == kResultOk && previous != getParamNormalized(id))
        refreshViews();
    return result;
}
void NativeController::toggleAppearance() {
    dark_ = !dark_;
    refreshViews();
}
tresult PLUGIN_API NativeController::notify(IMessage* message) {
    if (!message || !message->getMessageID()) return kInvalidArgument;
    if (std::strcmp(message->getMessageID(), rateMessage)) return EditController::notify(message);
    double hz{};
    auto* attrs = message->getAttributes();
    if (!attrs || attrs->getFloat(rateKey, hz) != kResultTrue || !std::isfinite(hz) || hz <= 0.)
        return kInvalidArgument;
    rate_ = hz;
    refreshViews();
    return kResultTrue;
}
tresult PLUGIN_API NativeController::disconnect(IConnectionPoint* peer) {
    const auto result = EditController::disconnect(peer);
    if (result == kResultTrue) {
        rate_ = 0.;
        refreshViews();
    }
    return result;
}
} // namespace ctplugin
