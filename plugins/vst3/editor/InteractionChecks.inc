// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Compiled into ct_editor_host, never into the plug-in. All pointer events
// stay inside our NSWindow and go through its normal AppKit hit testing.
void testPointer(NSView* root, IPlugView& view, IEditController& ctl, Handler& handler,
                 NSString* directory) {
    auto st = [&]() { return ctl.normalizedParamToPlain(Pitch, ctl.getParamNormalized(Pitch)); };
    auto expected = [&](double value, std::string reason) {
        if (!closeEnough(st(), value)) {
            std::fprintf(stderr, "expected %.9f st got %.9f, gestures=%d, editing=%d\n", value, st(),
                         handler.gestures, handler.editing);
            verify(false, reason);
        }
    };
    auto hostPitch = [&](double value) {
        int before = handler.performs;
        verify(ctl.setParamNormalized(Pitch, ctl.plainParamToNormalized(Pitch, value)) == kResultTrue,
               "set host pitch");
        verify(handler.performs == before, "unexpected echo");
    };
    FUnknownPtr<IParameterFinder> finder(&view);
    verify(finder, "IParameterFinder");
    auto locate = [&](Hit part, ParamID id) {
        NSPoint point = position(part);
        ParamID tag = 42;
        verify((finder->findParameter(int32(point.x), int32(point.y), tag) == kResultTrue) ==
                       (id != kNoParamId) &&
                   tag == id,
               "wrong parameter under pointer");
    };
    for (auto id : {Hit::dial, Hit::value, Hit::reset, Hit::minus, Hit::plus})
        locate(id, Pitch);
    for (auto id : {Hit::manual, Hit::singing, Hit::speech})
        locate(id, Auto);
    locate(Hit::bypass, Bypass);
    locate(Hit::theme, kNoParamId);
    std::puts("IParameterFinder=pass hits=10");
    hostPitch(0.);
    int start = handler.gestures;
    click(root, Hit::plus);
    expected(1., "mouse plus");
    click(root, Hit::minus);
    expected(0., "mouse minus");
    click(root, Hit::dial);
    verify(handler.gestures == start + 2 && !handler.editing, "no-op click wrote automation");
    int updates = handler.performs;
    mouse(root, NSEventTypeLeftMouseDown);
    mouse(root, NSEventTypeLeftMouseDragged, 25.);
    expected(.5, "first drag");
    mouse(root, NSEventTypeLeftMouseDragged, 50.);
    expected(1., "second drag");
    mouse(root, NSEventTypeLeftMouseDragged, 55., 1, NSEventModifierFlagShift);
    expected(1.01, "shift-drag");
    verify(handler.editing && handler.performs == updates + 3, "continuous drag was split");
    mouse(root, NSEventTypeLeftMouseUp, 55.);
    verify(handler.valid && !handler.editing && handler.gestures == start + 3, "unbalanced drag");
    click(root, Hit::dial, 2);
    expected(0., "double-click reset");
    auto key = [&](int16 code, int16 mods = 0, char16 character = 0) {
        verify(view.onKeyDown(character, code, mods) == kResultTrue,
               "key not handled: code=" + std::to_string(code) +
                   " character=" + std::to_string(character));
    };
    key(KEY_RIGHT);
    expected(.01, "keyboard step");
    key(KEY_LEFT, kShiftKey);
    expected(-.99, "keyboard full step");
    key(KEY_HOME);
    expected(0., "keyboard reset");
    verify(view.onKeyDown(u's', 0, kCommandKey) == kResultFalse &&
               view.onKeyDown(u'x', 0, 0) == kResultFalse,
           "unrelated shortcuts captured");
    mouse(root, NSEventTypeLeftMouseDown);
    mouse(root, NSEventTypeLeftMouseDragged, -37.);
    verify(handler.editing, "missing drag gesture");
    verify(ctl.setParamNormalized(Auto, .5) == kResultTrue, "Auto during drag");
    mouse(root, NSEventTypeLeftMouseUp, -37.);
    verify(modeShown(snapshot(root), 1) && !handler.editing && handler.valid,
           "interrupted drag not closed");
    expected(-.74, "interrupted drag");
    start = handler.gestures;
    click(root, Hit::reset);
    click(root, Hit::plus);
    click(root, Hit::dial, 2);
    click(root, Hit::value);
    verify(handler.gestures == start && !handler.editing, "disabled pitch accepted edit");
#ifdef CT_APPKIT_EDITOR
    verify(!numberField(root).currentEditor && ![control(root, @"ct.pitch") accessibilityPerformDecrement],
           "disabled native control accepted edit");
#endif
    hostPitch(-2.25);
    click(root, Hit::manual);
    expected(-2.25, "automation while Auto");
    click(root, Hit::reset);
    expected(0., "mouse reset");
    std::puts("NSWindow clicks=pass doubleClick=pass drag=oneGesture threeUpdates=pass fine=pass "
              "interrupted=pass autoLock=pass");
    auto type = [&](const char* value, int16 commit) {
        click(root, Hit::value);
#ifdef CT_APPKIT_EDITOR
        verify(numberField(root).currentEditor, "field edit did not start");
#endif
        for (const char* p = value; *p; ++p)
            key(0, 0, *p);
        key(commit);
#ifdef CT_APPKIT_EDITOR
        verify(!numberField(root).currentEditor, "field edit did not end");
#endif
    };
    type("-1.25", KEY_RETURN);
    expected(-1.25, "direct input");
    type("+1,50", KEY_ENTER);
    expected(1.5, "decimal comma");
    start = handler.gestures;
    type("2.75", KEY_ESCAPE);
    expected(1.5, "escape");
    type("1.2.3", KEY_RETURN);
    expected(1.5, "malformed input");
    verify(handler.gestures == start, "cancelled/invalid text wrote automation");
    type("20", KEY_RETURN);
    expected(12. * std::log2(1.2), "upper endpoint");
    int beforeLimit = handler.gestures;
    click(root, Hit::plus);
    verify(ctl.getParamNormalized(Pitch) == 1. && handler.gestures == beforeLimit, "upper clamp");
#ifdef CT_APPKIT_EDITOR
    verify(!control(root, @"ct.plus").enabled, "upper control enabled");
#endif
    capture(root, directory, @"upper", 1);
    type("-10", KEY_RETURN);
    expected(12. * std::log2(.8), "lower endpoint");
    beforeLimit = handler.gestures;
    click(root, Hit::minus);
    verify(ctl.getParamNormalized(Pitch) == 0. && handler.gestures == beforeLimit, "lower clamp");
#ifdef CT_APPKIT_EDITOR
    verify(!control(root, @"ct.minus").enabled, "lower control enabled");
#endif
    capture(root, directory, @"lower", 1);
    start = handler.gestures;
    type("", KEY_RETURN);
    expected(12. * std::log2(.8), "rounded on blur");
    hostPitch(.123456);
    type("", KEY_RETURN);
    expected(.123456, "precision lost on blur");
    verify(handler.gestures == start, "unmodified input wrote automation");
    click(root, Hit::value);
    key(0, 0, u'2');
    verify(ctl.setParamNormalized(Auto, 1.) == kResultTrue, "Auto during typing");
#ifdef CT_APPKIT_EDITOR
    verify(!numberField(root).currentEditor, "Auto did not close field editor");
#endif
    expected(.123456, "late text overwrote host");
    click(root, Hit::manual);
    click(root, Hit::value);
#ifdef CT_APPKIT_EDITOR
    auto editor = (NSTextView*)numberField(root).currentEditor;
    verify(editor != nil, "native text editor");
    [editor insertText:@"−0.75" replacementRange:editor.selectedRange];
    [editor doCommandBySelector:@selector(insertNewline:)];
#else
    key(0, 0, u'9');
    key(0, kCommandKey, u'a');
    for (char16 c : std::u16string(u"−0.75"))
        key(0, 0, c);
    key(KEY_RETURN);
#endif
    expected(-.75, "select all and unicode minus");
    click(root, Hit::value);
    key(0, 0, u'2');
    view.onFocus(false);
    verify(view.onKeyDown(0, KEY_UP, 0) == kResultFalse, "pitch edit survived loss of focus");
    expected(-.75, "uncommitted text survived loss of focus");
    std::puts("text=pass decimalComma=pass unicodeMinus=pass cancel=pass malformed=reject limits=pass "
              "uneditedPrecision=pass");
    click(root, Hit::reset);
    [root.window makeFirstResponder:nil];
    view.onFocus(false);
    key(KEY_TAB);
    key(KEY_TAB);
    key(KEY_UP);
    expected(.01, "tab to pitch");
    key(KEY_HOME);
    view.onFocus(false);
    start = handler.gestures;
    for (double a : {0., .249999, .25, .5, .749999, .75, 1.}) {
        verify(ctl.setParamNormalized(Auto, a) == kResultTrue, "discrete Auto");
        int m = a < .25 ? 0 : a < .75 ? 1 : 2;
        verify(modeShown(snapshot(root), m), "Auto readback threshold");
    }
    for (double b : {0., .499999, .5, 1., 0.}) {
        verify(ctl.setParamNormalized(Bypass, b) == kResultTrue, "discrete Bypass");
        verify(active(snapshot(root)) == (b < .5), "bypass threshold");
    }
    verify(ctl.setParamNormalized(Auto, 0.) == kResultTrue && handler.gestures == start &&
               handler.valid && !handler.editing,
           "automation feedback");
    std::puts("keyboardTab=pass keys=pass hostShortcuts=pass autoBoundaries=7 bypassBoundaries=5 "
              "automationEcho=0");
}
