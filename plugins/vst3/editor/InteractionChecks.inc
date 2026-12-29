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
    for (auto part : {Hit::dial, Hit::value, Hit::reset, Hit::minus, Hit::plus})
        locate(part, SingingRetune);
    locate(Hit::keyPrev, Tonic);
    locate(Hit::keyNext, Tonic);
    for (auto part : {Hit::chromatic, Hit::major, Hit::minor})
        locate(part, NoteScale);
    locate(Hit::strength, Strength);
    std::puts("IParameterFinder=pass dial=Pitch/SingingRetune key=pass scale=pass strength=pass");
    click(root, Hit::plus);
    verify(ctl.getParamNormalized(SingingRetune) == .075 && handler.lastId == SingingRetune,
           "singing edit");
    click(root, Hit::dial, 2);
    verify(ctl.getParamNormalized(SingingRetune) == .07, "singing reset");
    expected(-.74, "retune changed manual pitch");
    hostPitch(-2.25);
    click(root, Hit::manual);
    expected(-2.25, "automation while Auto");
    click(root, Hit::reset);
    expected(0., "mouse reset");
    std::puts("NSWindow clicks=pass doubleClick=pass drag=oneGesture threeUpdates=pass fine=pass "
              "interrupted=pass dialMapping=pass");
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
        if (b == .5) {
            String128 label{};
            verify(ctl.getParamStringByValue(Bypass, b, label) == kResultTrue, "bypass text");
            std::printf("bypass midpoint indicator=Bypassed text=%s\n",
                        strcmp16(label, STR16("On")) == 0 ? "On" : "Off");
            verify(strcmp16(label, STR16("On")) == 0, "bypass midpoint label");
        }
    }
    verify(ctl.setParamNormalized(Auto, 0.) == kResultTrue && handler.gestures == start &&
               handler.valid && !handler.editing,
           "automation feedback");
    std::puts("keyboardTab=pass keys=pass hostShortcuts=pass autoBoundaries=7 bypassBoundaries=5 "
              "automationEcho=0");
    auto plain = [&](ParamID id) { return ctl.normalizedParamToPlain(id, ctl.getParamNormalized(id)); };
    auto checkAuto = [&](int m, int singing, int speech) {
        const int ms = m == 1 ? singing : speech;
        auto image = snapshot(root);
        verify(plain(SingingRetune) == singing && plain(SpeechRetune) == speech && modeShown(image, m) &&
                   dialShows(image, ms, true),
               "retune knob or time memory");
        verify(handler.valid && !handler.editing, "unbalanced retune gesture");
#ifdef CT_APPKIT_EDITOR
        verify(accessibleState(root, 0., m, false, ms) && numberField(root).intValue == ms,
               "accessible retune readout");
#endif
    };
    click(root, Hit::singing);
    type("40", KEY_RETURN);
    checkAuto(1, 40, 80);
    start = handler.gestures;
    handler.denyBegin = true;
    click(root, Hit::plus);
    handler.denyBegin = false;
    verify(handler.gestures == start && !handler.editing, "refused begin left an edit");
    handler.denyPerform = true;
    click(root, Hit::minus);
    handler.denyPerform = false;
    checkAuto(1, 40, 80);
    verify(handler.gestures == start + 1 && handler.valid && !handler.editing,
           "refused value was not rolled back");
    std::puts("hostRefusedBegin=noEdit hostRefusedValue=restored");
    start = handler.gestures;
    mouse(root, NSEventTypeLeftMouseDown);
    mouse(root, NSEventTypeLeftMouseDragged, 4.);
    mouse(root, NSEventTypeLeftMouseDragged, 14., 1, NSEventModifierFlagShift);
    verify(handler.editing && handler.lastId == SingingRetune && plain(SingingRetune) == 45.,
           "fine retune drag");
    verify(ctl.setParamNormalized(Auto, 1.) == kResultTrue, "speech interrupts singing drag");
    mouse(root, NSEventTypeLeftMouseDragged, 55.);
    mouse(root, NSEventTypeLeftMouseUp, 55.);
    verify(handler.gestures == start + 1 && handler.lastId == SingingRetune, "edit changed tracks");
    checkAuto(2, 45, 80);
    for (auto part : {Hit::dial, Hit::value, Hit::reset, Hit::minus, Hit::plus})
        locate(part, SpeechRetune);
    type("0", KEY_RETURN);
    checkAuto(2, 45, 0);
    start = handler.gestures;
    click(root, Hit::minus);
    verify(handler.gestures == start, "wrote past minimum retune");
    click(root, Hit::dial);
    key(KEY_UP);
    key(KEY_RIGHT, kShiftKey);
    checkAuto(2, 45, 11);
    type("250", KEY_RETURN);
    checkAuto(2, 45, 200);
    start = handler.gestures;
    verify(ctl.setParamNormalized(SpeechRetune, .999) == kResultTrue && plain(SpeechRetune) == 200.,
           "off-grid time not rounded");
    click(root, Hit::plus);
    verify(handler.gestures == start, "phantom edit at rounded maximum");
    click(root, Hit::reset);
    click(root, Hit::singing);
    checkAuto(1, 45, 80);
    type("40", KEY_RETURN);
    click(root, Hit::keyPrev);
    verify(plain(Tonic) == 11 && handler.lastId == Tonic, "key wrap");
    key(KEY_RIGHT);
    verify(plain(Tonic) == 0, "key keyboard");
    click(root, Hit::keyNext);
    verify(plain(Tonic) == 1, "key increment");
    click(root, Hit::major);
    verify(plain(NoteScale) == 1 && handler.lastId == NoteScale, "major edit");
    key(KEY_RIGHT);
    verify(plain(NoteScale) == 2, "natural minor keyboard");
    key(KEY_TAB);
    key(KEY_HOME);
    verify(plain(Strength) == 0. && !active(snapshot(root)) && tuningShown(snapshot(root), 2, 0),
           "strength zero dry status");
    key(KEY_RIGHT, kShiftKey);
    verify(plain(Strength) == 10., "strength keyboard");
    start = handler.gestures;
    int beforeReset = handler.performs;
    click(root, Hit::strength, 2);
    waitForStrengthClick();
    std::printf("strengthDoubleClick from=10 to=%.0f writes=%d gestures=%d\n", plain(Strength),
                handler.performs - beforeReset, handler.gestures - start);
    verify(plain(Strength) == 100. && handler.performs == beforeReset + 1 &&
               handler.gestures == start + 1 && handler.lastId == Strength && !handler.editing &&
               handler.valid,
           "double-click sent an intermediate Strength edit");
    beforeReset = handler.performs;
    start = handler.gestures;
    click(root, Hit::strength, 2);
    waitForStrengthClick();
    verify(plain(Strength) == 100. && handler.performs == beforeReset && handler.gestures == start,
           "redundant Strength reset");
    click(root, Hit::strength);
    verify(plain(Strength) == 100. && handler.performs == beforeReset,
           "Strength single click changed before double-click timeout");
    verify(ctl.setParamNormalized(Strength, .37) == kResultTrue, "host Strength update");
    waitForStrengthClick();
    verify(plain(Strength) == 37. && handler.performs == beforeReset,
           "pending Strength click overwrote host automation");
    click(root, Hit::strength);
    view.onFocus(false);
    waitForStrengthClick();
    verify(plain(Strength) == 37. && handler.performs == beforeReset,
           "pending Strength click survived focus loss");
    click(root, Hit::strength);
    waitForStrengthClick();
    verify(plain(Strength) == 50. && handler.performs == beforeReset + 1 &&
               handler.gestures == start + 1 && !handler.editing && handler.valid,
           "Strength single click");
    std::puts("strengthResetAt100=noEdit hostChange=cancel focusLoss=cancel singleClick=oneEdit");
    verify(ctl.setParamNormalized(Strength, .10) == kResultTrue, "restore slider start");
    start = handler.gestures;
    auto slider = [&](NSEventType event, double offset) {
        mouse(root, event, 0., 1, 0, Hit::strength, offset);
    };
    slider(NSEventTypeLeftMouseDown, 0.);
    slider(NSEventTypeLeftMouseDragged, 1.);
    verify(!handler.editing && plain(Strength) == 10., "Strength pointer jitter opened a drag");
    slider(NSEventTypeLeftMouseDragged, 56.);
    verify(handler.editing && plain(Strength) == 75., "slider drag");
    verify(ctl.setParamNormalized(Auto, 1.) == kResultTrue && handler.editing &&
               handler.lastId == Strength && handler.gestures == start,
           "mode automation interrupted an unrelated Strength drag");
    slider(NSEventTypeLeftMouseDragged, 45.);
    slider(NSEventTypeLeftMouseUp, 45.);
    verify(handler.lastId == Strength && plain(Strength) == 70. && handler.gestures == start + 1 &&
               !handler.editing && handler.valid,
           "strength gesture");
    verify(ctl.setParamNormalized(Auto, .5) == kResultTrue, "restore Singing after slider drag");
    click(root, Hit::keyPrev);
    click(root, Hit::major);
    view.onFocus(false);
    verify(tuningShown(snapshot(root), 1, 70), "manual scale or strength not drawn");
    capture(root, directory, @"singing-major", 1);
    capture(root, directory, @"singing-major", 2);
    click(root, Hit::value);
    key(0, 0, u'9');
    start = handler.gestures;
    verify(ctl.setParamNormalized(Auto, 1.) == kResultTrue &&
               ctl.setParamNormalized(SingingRetune, 0.) == kResultTrue &&
               ctl.setParamNormalized(SpeechRetune, .625) == kResultTrue,
           "automation during text entry");
    view.onFocus(false);
    checkAuto(2, 0, 125);
    verify(handler.gestures == start, "stale text overwrote automated retune");
    click(root, Hit::manual);
    expected(0., "manual memory");
    for (auto id : {SingingRetune, SpeechRetune, Tonic, NoteScale, Strength})
        verify(ctl.setParamNormalized(id, defaults[id]) == kResultTrue, "restore Auto defaults");
    std::puts("retune=independent dial=0..200 interruptedDrag=balanced strengthAcrossModes=pass key=wrap scale=3 "
              "strength=0..100 tab=pass automationEcho=0");
}
