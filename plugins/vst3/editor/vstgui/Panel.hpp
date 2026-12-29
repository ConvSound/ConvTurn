// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../Editor.hpp"
#include "Design.hpp"
#include "../../ids.hpp"
#include "vstgui/lib/cframe.h"
#include "vstgui/lib/cgraphicspath.h"
#include "vstgui/lib/cvstguitimer.h"
#include "vstgui/lib/events.h"
#include "vstgui/lib/platform/common/generictextedit.h"

namespace ctplugin {
class Panel final : public VSTGUI::CView, public VSTGUI::IKeyboardHook,
                    public VSTGUI::IPlatformTextEditCallback {
  public:
    explicit Panel(NativeController& owner);
    void refresh();
    void leave();
    Steinberg::Vst::ParamID parameterAt(const VSTGUI::CPoint& point) const;
    void draw(VSTGUI::CDrawContext* context) override;
    void onMouseDownEvent(VSTGUI::MouseDownEvent& event) override;
    void onMouseMoveEvent(VSTGUI::MouseMoveEvent& event) override;
    void onMouseUpEvent(VSTGUI::MouseUpEvent& event) override;
    void onMouseCancelEvent(VSTGUI::MouseCancelEvent& event) override;
    void onMouseEnterEvent(VSTGUI::MouseEnterEvent& event) override;
    void onMouseExitEvent(VSTGUI::MouseExitEvent& event) override;
    void onMouseWheelEvent(VSTGUI::MouseWheelEvent& event) override;
    void onKeyboardEvent(VSTGUI::KeyboardEvent& event, VSTGUI::CFrame* frame) override;

  private:
    enum Part {
        Knob,
        Minus,
        Plus,
        Reset,
        Manual,
        Singing,
        Speech,
        Switch,
        Theme,
        Value,
        Root,
        Chromatic,
        Major,
        Minor,
        Amount,
        Empty
    };
    struct Placement {
        VSTGUI::CRect area;
        Steinberg::Vst::ParamID parameter;
        const char* tip;
    };
    static const Placement layout[Empty];
    static Part hit(const VSTGUI::CPoint& point);
    bool enabled(Part part) const;
    bool dryOnly() const;
    void hover(Part part);
    void activate(Part part);
    Controls edits_;
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> strengthClick_;
    void startNumber();
    void endNumber(bool apply);
    bool key(const VSTGUI::KeyboardEvent& event);

    // VSTGUI's generic single-line editor provides caret, selection, paste
    // and undo for the same host-dispatched keys on all three platforms.
    VSTGUI::CColor platformGetBackColor() const override;
    VSTGUI::CColor platformGetFontColor() const override;
    VSTGUI::CFontRef platformGetFont() const override { return inputFont_; }
    VSTGUI::CHoriTxtAlign platformGetHoriTxtAlign() const override { return VSTGUI::kLeftText; }
    const VSTGUI::UTF8String& platformGetText() const override { return initialText_; }
    const VSTGUI::UTF8String& platformGetPlaceholderText() const override { return placeholder_; }
    VSTGUI::CRect platformGetSize() const override { return translateToGlobal(layout[Value].area); }
    VSTGUI::CRect platformGetVisibleSize() const override { return platformGetSize(); }
    VSTGUI::CPoint platformGetTextInset() const override { return {2., 0.}; }
    void platformLooseFocus(bool apply) override { endNumber(apply); }
    void platformOnKeyboardEvent(VSTGUI::KeyboardEvent& event) override;
    void platformTextDidChange() override {}
    bool platformIsSecureTextEdit() override { return false; }

    NativeController& owner_;
    design::FontCache fonts_;
    VSTGUI::SharedPointer<VSTGUI::CGraphicsPath> marks_;
    Part hovered_ = Empty, down_ = Empty, focus_ = Empty;
    bool keyboard_ = false;
    int mode_ = 0;
    double normalized_ = .5, dial_ = 0., originY_ = 0., startValue_ = 0.;
    VSTGUI::UTF8String initialText_, placeholder_;
    VSTGUI::SharedPointer<VSTGUI::CFontDesc> inputFont_;
    VSTGUI::SharedPointer<VSTGUI::GenericTextEdit> number_;
};
} // namespace ctplugin
