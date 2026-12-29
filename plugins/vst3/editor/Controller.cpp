// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Editor.hpp"
#include <convturn/Stream.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <locale>
#include <sstream>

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
    if (std::strcmp(message->getMessageID(), setupCleared) == 0) {
        stream_ = {};
        refreshViews();
        return kResultTrue;
    }
    if (std::strcmp(message->getMessageID(), rateMessage)) return EditController::notify(message);
    double hz{};
    auto* attrs = message->getAttributes();
    if (!attrs || attrs->getFloat(rateKey, hz) != kResultTrue || !std::isfinite(hz) || hz <= 0.)
        return kInvalidArgument;
    int64 channels{};
    if (attrs->getInt(channelsKey, channels) == kResultTrue) {
        if (channels != 1 && channels != 2) return kInvalidArgument;
    } else {
        // Older setup messages provide the rate only. Do not keep the
        // previous bus label when the current layout is unknown.
        channels = 0;
    }
    const bool dry = !convturn::supportedRate(hz);
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.precision(8);
    text << hz / 1000. << " kHz";
    if (dry) text << " (unsupported)";
    if (channels) text << (channels == 1 ? "     /     Mono" : "     /     Stereo");
    text << "     /     Latency " << convturn::latencySamples(hz) << " samples";
    stream_ = {text.str(), dry};
    refreshViews();
    return kResultTrue;
}
tresult PLUGIN_API NativeController::disconnect(IConnectionPoint* peer) {
    const auto result = EditController::disconnect(peer);
    if (result == kResultTrue) {
        stream_ = {};
        refreshViews();
    }
    return result;
}
} // namespace ctplugin
