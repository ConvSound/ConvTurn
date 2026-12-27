// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "vstgui/plugin-bindings/vst3editor.h"
#include "vstgui/uidescription/uicontentprovider.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ctplugin {
using namespace Steinberg;
using namespace Steinberg::Vst;

// Use the SDK editor adapter for platform handles, DPI, keyboard translation
// and the Linux host run loop. Keep the template in memory so the same binary
// can open its custom view independently of the host's working directory.
class PanelTemplate final : public VSTGUI::UIDescription {
    static constexpr char json[] = R"({
        "vstgui-ui-description": {
            "version": "1",
            "templates": {
                "ConvTurn": {"attributes": {"class": "CView", "size": "832, 448"}}
            }
        }
    })";
    VSTGUI::MemoryContentProvider bytes{json, sizeof(json) - 1};

  public:
    PanelTemplate() : UIDescription(static_cast<VSTGUI::IContentProvider*>(nullptr)) {
        setContentProvider(&bytes);
    }
};

class PanelView final : public VSTGUI::VST3Editor {
  public:
    explicit PanelView(NativeController* owner)
        : VST3Editor(VSTGUI::makeOwned<PanelTemplate>(), owner, "ConvTurn") {}
    ~PanelView() override {
        if (getFrame()) removed();
    }

    VSTGUI::CView* createView(const VSTGUI::UIAttributes&, const VSTGUI::IUIDescription*) override {
        return new Panel(*static_cast<NativeController*>(getController()));
    }
    void onViewAdded(VSTGUI::CFrame* parent, VSTGUI::CView* view) override {
        VST3Editor::onViewAdded(parent, view);
        if (auto* panel = dynamic_cast<Panel*>(view)) {
            panel_ = panel;
            parent->registerKeyboardHook(panel_);
        }
    }
    void onViewRemoved(VSTGUI::CFrame* parent, VSTGUI::CView* view) override {
        if (view == panel_) {
            parent->unregisterKeyboardHook(panel_);
            panel_->leave();
            panel_ = nullptr;
        }
        VST3Editor::onViewRemoved(parent, view);
    }
    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        if (!type || VST3Editor::isPlatformTypeSupported(type) != kResultTrue) return kResultFalse;
#if SMTG_OS_LINUX && !CT_HAS_WAYLAND
        // The SDK advertises Wayland even when VSTGUI only builds X11 frames.
        if (std::strcmp(type, kPlatformTypeWaylandSurfaceID) == 0) return kResultFalse;
#endif
        return kResultTrue;
    }
    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (getFrame() || isPlatformTypeSupported(type) != kResultTrue) return kResultFalse;
        // Wayland's parent surface is supplied by IWaylandFrame instead.
        if ((!parent) != (std::strcmp(type, kPlatformTypeWaylandSurfaceID) == 0))
            return kResultFalse;
        const auto result = VST3Editor::attached(parent, type);
        if (!panel_ || !getFrame() || !getFrame()->getPlatformFrame()) {
            VST3Editor::removed();
            return kResultFalse;
        }
        return result;
    }
    tresult PLUGIN_API removed() override {
        if (!getFrame()) return kResultFalse;
        return VST3Editor::removed();
    }
    void PLUGIN_API close() override {
        if (panel_) panel_->leave();
        VST3Editor::close();
        // An in-flight event may retain the old frame beyond close().
        frame = nullptr;
    }
    bool beforeSizeChange(const VSTGUI::CRect& next, const VSTGUI::CRect& old) override {
        // The first layout runs before the native frame exists. The SDK
        // notifies the host once the frame has opened at the requested size.
        if (!getFrame()->getPlatformFrame()) return true;
        return VST3Editor::beforeSizeChange(next, old);
    }
    tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) override {
        if (!std::isfinite(factor) || factor * minSize.y < 1. ||
            factor * maxSize.x > std::numeric_limits<int32>::max())
            return kInvalidArgument;
        const auto previous = getContentScaleFactor();
        VST3Editor::setContentScaleFactor(factor);
        if (!getFrame()) {
            // Hosts may query getSize before providing an IPlugFrame.
            auto size = getRect();
            checkSizeConstraint(&size);
            setRect(size);
        } else if (getFrame()->getTransform().m11 != getAbsScaleFactor()) {
            // Host declined resize. Keep hit testing in the old coordinates.
            contentScaleFactor = previous;
            return kResultFalse;
        }
        return kResultTrue;
    }
    tresult PLUGIN_API canResize() override { return kResultFalse; }
    tresult PLUGIN_API checkSizeConstraint(ViewRect* size) override {
        return size ? VST3Editor::checkSizeConstraint(size) : kInvalidArgument;
    }
    tresult PLUGIN_API onSize(ViewRect* size) override {
        if (!size) return kInvalidArgument;
        auto expected = *size;
        checkSizeConstraint(&expected);
        if (size->getWidth() != expected.getWidth() || size->getHeight() != expected.getHeight())
            return kResultFalse;
        return VST3Editor::onSize(size);
    }
    tresult PLUGIN_API onFocus(TBool focus) override {
        if (!focus && panel_) panel_->leave();
        return panel_ ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API findParameter(int32 x, int32 y, ParamID& tag) override {
        const auto scale = getAbsScaleFactor();
        tag = panel_ ? panel_->parameterAt({x / scale, y / scale}) : kNoParamId;
        return tag == kNoParamId ? kResultFalse : kResultTrue;
    }
    void refresh() {
        if (panel_) panel_->refresh();
    }

  private:
    Panel* panel_ = nullptr; // owned by the VSTGUI frame
};

IPlugView* PLUGIN_API NativeController::createView(FIDString name) {
    return name && !std::strcmp(name, ViewType::kEditor) ? new PanelView(this) : nullptr;
}
void NativeController::refreshView(EditorView* view) {
    static_cast<PanelView*>(view)->refresh();
}
} // namespace ctplugin
