// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "pluginterfaces/vst/ivstplugview.h"
#include <cstring>

namespace ctplugin {
using namespace Steinberg;
using namespace Steinberg::Vst;

class PanelView final : public EditorView, public IParameterFinder {
  public:
    explicit PanelView(NativeController* owner) : EditorView(owner) { setRect({0, 0, width, height}); }
    ~PanelView() override {
        if (isAttached()) removed();
    }
    DEFINE_INTERFACES
    DEF_INTERFACE(IParameterFinder)
    END_DEFINE_INTERFACES(EditorView)
    REFCOUNT_METHODS(EditorView)

    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return type && !std::strcmp(type, kPlatformTypeNSView) ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (!parent || isAttached() || isPlatformTypeSupported(type) != kResultTrue ||
            !NSThread.isMainThread)
            return kResultFalse;
        NSView* view = (__bridge NSView*)parent;
        if (![view isKindOfClass:NSView.class]) return kInvalidArgument;
        panel_ = [[ConvSoundTurnPanel alloc]
            initWithController:static_cast<NativeController*>(getController())];
        if (!panel_) return kResultFalse;
        [view addSubview:panel_];
        return EditorView::attached(parent, type);
    }
    tresult PLUGIN_API removed() override {
        if (!isAttached()) return kResultFalse;
        [panel_ disconnect];
        [panel_ removeFromSuperview];
        panel_ = nil;
        return EditorView::removed();
    }
    tresult PLUGIN_API checkSizeConstraint(ViewRect* size) override {
        if (!size) return kInvalidArgument;
        size->right = size->left + width;
        size->bottom = size->top + height;
        return kResultTrue;
    }
    tresult PLUGIN_API onSize(ViewRect* size) override {
        if (!size || size->getWidth() != width || size->getHeight() != height) return kResultFalse;
        return EditorView::onSize(size);
    }
    tresult PLUGIN_API onKeyDown(char16 key, int16 code, int16 mods) override {
        return [panel_ key:key code:code modifiers:mods] ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API onFocus(TBool focus) override {
        if (!focus) [panel_ leave];
        return panel_ ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API onWheel(float distance) override {
        return [panel_ wheel:distance] ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API findParameter(int32 x, int32 y, ParamID& tag) override {
        tag = panel_ ? [panel_ parameterAt:NSMakePoint(x, y)] : kNoParamId;
        return tag == kNoParamId ? kResultFalse : kResultTrue;
    }
    void refresh() { [panel_ refresh]; }

  private:
    ConvSoundTurnPanel* __strong panel_ = nil;
};

IPlugView* PLUGIN_API NativeController::createView(FIDString name) {
    return name && !std::strcmp(name, ViewType::kEditor) ? new PanelView(this) : nullptr;
}
void NativeController::refreshView(EditorView* view) {
    static_cast<PanelView*>(view)->refresh();
}
} // namespace ctplugin
