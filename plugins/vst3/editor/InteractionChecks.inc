// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Compiled into ct_editor_host, never into the plug-in. All pointer events
// stay inside our NSWindow and go through its normal AppKit hit testing.
NSPoint centerOf(NSView* view) {
    return [view convertPoint:NSMakePoint(NSMidX(view.bounds), NSMidY(view.bounds)) toView:nil];
}
void mouse(NSView* view, NSEventType type, double deltaY = 0., int clicks = 1,
           NSEventModifierFlags flags = 0) {
    NSPoint p = centerOf(view);
    p.y += deltaY;
    auto window = view.window;
    if (type == NSEventTypeLeftMouseDown) {
        NSView* hit = [window.contentView hitTest:p];
        verify(hit == view || [hit isDescendantOf:view], "AppKit hit test failed");
    }
    auto event = [NSEvent mouseEventWithType:type
                                    location:p
                               modifierFlags:flags
                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:window.windowNumber
                                     context:nil
                                 eventNumber:1
                                  clickCount:clicks
                                    pressure:1.f];
    verify(event != nil, "create mouse event");
    [window sendEvent:event];
}
void click(NSView* root, NSString* name, int clicks = 1) {
    NSControl* item = control(root, name);
    mouse(item, NSEventTypeLeftMouseDown, 0, clicks);
    mouse(item, NSEventTypeLeftMouseUp, 0, clicks);
}

void testPointer(NSView* root, IPlugView& view, IEditController& ctl, Handler& handler,
                 NSString* directory) {
    auto field = (NSTextField*)control(root, @"ct.value");
    auto pitch = control(root, @"ct.pitch");
    auto st = [&]() { return ctl.normalizedParamToPlain(Pitch, ctl.getParamNormalized(Pitch)); };
    auto expected = [&](double value, std::string reason) {
        if (!closeEnough(st(), value)) {
            std::fprintf(stderr, "expected %.9f st got %.9f, gestures=%d, editing=%d\n", value, st(),
                         handler.gestures, handler.editing);
            verify(false, reason);
        }
        verify(closeEnough([pitch.accessibilityValue doubleValue], value), "knob out of sync");
    };
    auto hostPitch = [&](double value) {
        int before = handler.performs;
        verify(ctl.setParamNormalized(Pitch, ctl.plainParamToNormalized(Pitch, value)) == kResultTrue,
               "set host pitch");
        verify(handler.performs == before, "unexpected echo");
    };
    FUnknownPtr<IParameterFinder> finder(&view);
    verify(finder, "IParameterFinder");
    auto locate = [&](NSString* name, ParamID id) {
        auto panel = findView(root, @"ct.panel");
        NSPoint point = [panel convertPoint:centerOf(control(root, name)) fromView:nil];
        ParamID tag = 42;
        verify((finder->findParameter(int32(point.x), int32(point.y), tag) == kResultTrue) ==
                       (id != kNoParamId) &&
                   tag == id,
               "wrong parameter under pointer");
    };
    for (auto id : {@"ct.pitch", @"ct.value", @"ct.reset", @"ct.minus", @"ct.plus"})
        locate(id, Pitch);
    for (auto id : {@"ct.manual", @"ct.singing", @"ct.speech"})
        locate(id, Auto);
    locate(@"ct.bypass", Bypass);
    locate(@"ct.theme", kNoParamId);
    std::puts("IParameterFinder=pass hits=10");
    hostPitch(0.);
    int start = handler.gestures;
    click(root, @"ct.plus");
    expected(1., "mouse plus");
    click(root, @"ct.minus");
    expected(0., "mouse minus");
    click(root, @"ct.pitch");
    verify(handler.gestures == start + 2 && !handler.editing, "no-op click wrote automation");
    int updates = handler.performs;
    mouse(pitch, NSEventTypeLeftMouseDown);
    mouse(pitch, NSEventTypeLeftMouseDragged, 25.);
    expected(.5, "first drag");
    mouse(pitch, NSEventTypeLeftMouseDragged, 50.);
    expected(1., "second drag");
    mouse(pitch, NSEventTypeLeftMouseDragged, 55., 1, NSEventModifierFlagShift);
    expected(1.01, "shift-drag");
    verify(handler.editing && handler.performs == updates + 3, "continuous drag was split");
    mouse(pitch, NSEventTypeLeftMouseUp, 55.);
    verify(handler.valid && !handler.editing && handler.gestures == start + 3, "unbalanced drag");
    click(root, @"ct.pitch", 2);
    expected(0., "double-click reset");
    auto key = [&](int16 c, int16 mods = 0, char16 ascii = 0) {
        verify(view.onKeyDown(ascii, c, mods) == kResultTrue, "key not handled");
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
    mouse(pitch, NSEventTypeLeftMouseDown);
    mouse(pitch, NSEventTypeLeftMouseDragged, -37.);
    verify(handler.editing, "missing drag gesture");
    verify(ctl.setParamNormalized(Auto, .5) == kResultTrue, "Auto during drag");
    mouse(pitch, NSEventTypeLeftMouseUp, -37.);
    verify(!pitch.enabled && !handler.editing && handler.valid, "interrupted drag not closed");
    expected(-.74, "interrupted drag");
    start = handler.gestures;
    click(root, @"ct.reset");
    click(root, @"ct.plus");
    click(root, @"ct.pitch", 2);
    click(root, @"ct.value");
    verify(!field.currentEditor && ![pitch accessibilityPerformDecrement] && handler.gestures == start,
           "disabled pitch accepted edit");
    hostPitch(-2.25);
    click(root, @"ct.manual");
    expected(-2.25, "automation while Auto");
    click(root, @"ct.reset");
    expected(0., "mouse reset");
    std::puts("NSWindow clicks=pass doubleClick=pass drag=oneGesture threeUpdates=pass fine=pass "
              "interrupted=pass autoLock=pass");
    auto type = [&](const char* value, int16 commit) {
        click(root, @"ct.value");
        verify(field.currentEditor != nil, "field edit did not start");
        for (const char* p = value; *p; ++p)
            key(0, 0, *p);
        key(commit);
        verify(!field.currentEditor, "field edit did not end");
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
    verify(!control(root, @"ct.plus").enabled && ctl.getParamNormalized(Pitch) == 1., "upper clamp");
    capture(root, directory, @"upper", 1);
    type("-10", KEY_RETURN);
    expected(12. * std::log2(.8), "lower endpoint");
    verify(!control(root, @"ct.minus").enabled && ctl.getParamNormalized(Pitch) == 0., "lower clamp");
    capture(root, directory, @"lower", 1);
    start = handler.gestures;
    type("", KEY_RETURN);
    expected(12. * std::log2(.8), "rounded on blur");
    hostPitch(.123456);
    type("", KEY_RETURN);
    expected(.123456, "precision lost on blur");
    verify(handler.gestures == start, "unmodified input wrote automation");
    click(root, @"ct.value");
    key(0, 0, u'2');
    verify(ctl.setParamNormalized(Auto, 1.) == kResultTrue && !field.currentEditor,
           "Auto during typing");
    expected(.123456, "late text overwrote host");
    click(root, @"ct.manual");
    click(root, @"ct.value");
    auto editor = (NSTextView*)field.currentEditor;
    verify(editor != nil, "native text editor");
    [editor insertText:@"−0.75" replacementRange:editor.selectedRange];
    [editor doCommandBySelector:@selector(insertNewline:)];
    expected(-.75, "native text Return");
    std::puts("text=pass decimalComma=pass unicodeMinus=pass cancel=pass malformed=reject limits=pass "
              "uneditedPrecision=pass");
    click(root, @"ct.reset");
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
        int j = 0;
        for (auto id : {@"ct.manual", @"ct.singing", @"ct.speech"})
            verify([control(root, id).accessibilityValue boolValue] == (j++ == m),
                   "Auto readback threshold");
    }
    for (double b : {0., .499999, .5, 1., 0.}) {
        verify(ctl.setParamNormalized(Bypass, b) == kResultTrue, "discrete Bypass");
        verify([control(root, @"ct.bypass").accessibilityValue boolValue] == (b >= .5),
               "bypass threshold");
    }
    verify(ctl.setParamNormalized(Auto, 0.) == kResultTrue && handler.gestures == start &&
               handler.valid && !handler.editing,
           "automation feedback");
    std::puts("keyboardTab=pass keys=pass hostShortcuts=pass autoBoundaries=7 bypassBoundaries=5 "
              "automationEcho=0");
}
