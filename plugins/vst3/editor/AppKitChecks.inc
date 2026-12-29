// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Native controls expose values and actions independently of the pixels
// and VST3 parameter events checked by the shared preview host.
NSView* findView(NSView* root, NSString* name) {
    if ([root.identifier isEqualToString:name]) return root;
    for (NSView* child in root.subviews)
        if (auto found = findView(child, name)) return found;
    return nil;
}

NSControl* control(NSView* root, NSString* name) {
    NSView* view = findView(root, name);
    verify([view isKindOfClass:NSControl.class], std::string("missing control ") + name.UTF8String);
    return (NSControl*)view;
}
NSTextField* numberField(NSView* root) {
    return (NSTextField*)control(root, @"ct.value");
}
bool accessibleState(NSView* root, double semitones, int mode, bool bypassed, int ms = -1) {
    auto dial = control(root, @"ct.pitch");
    id value = dial.accessibilityValue;
    const double expected = mode ? (ms >= 0 ? ms : mode == 1 ? 14 : 80) : semitones;
    if (![value isKindOfClass:NSNumber.class] || !closeEnough([value doubleValue], expected) ||
        !dial.enabled || !numberField(root).enabled ||
        ![dial.accessibilityLabel containsString:mode == 1   ? @"Singing"
                                                 : mode == 2 ? @"Speech"
                                                             : @"Pitch"])
        return false;
    int index = 0;
    for (auto name : {@"ct.manual", @"ct.singing", @"ct.speech"})
        if ([control(root, name).accessibilityValue boolValue] != (mode == index++)) return false;
    return [control(root, @"ct.bypass").accessibilityValue boolValue] == bypassed;
}

void testAccessibility(NSView* root, IEditController& ctl, Handler& handler) {
    auto dial = control(root, @"ct.pitch");
    auto field = numberField(root);
    auto check = [&](double st, int mode = 0, bool bypassed = false) {
        verify(accessibleState(root, st, mode, bypassed), "accessible control state");
        verify(!field.currentEditor, "unrequested numeric edit on attach/automation");
        auto text = [field.stringValue stringByReplacingOccurrencesOfString:@"−" withString:@"-"];
        verify(std::abs(text.doubleValue - (mode ? mode == 1 ? 14 : 80 : st)) < .00501,
               "visible numeric readout out of sync");
    };
    auto edit = [&](NSString* name, ParamID parameter, double expected) {
        int before = handler.gestures;
        auto item = control(root, name);
        BOOL acted = item == dial ? [item accessibilityPerformIncrement]
                                  : [item accessibilityPerformPress];
        verify(acted && handler.valid && !handler.editing && handler.gestures == before + 1 &&
                   handler.lastId == parameter && closeEnough(handler.lastValue, expected) &&
                   closeEnough(ctl.getParamNormalized(parameter), expected),
               std::string("incorrect accessibility action for ") + name.UTF8String);
    };
    check(0.);
    edit(@"ct.plus", Pitch, ctl.plainParamToNormalized(Pitch, 1.));
    check(1.);
    edit(@"ct.minus", Pitch, .5);
    edit(@"ct.pitch", Pitch, ctl.plainParamToNormalized(Pitch, .01));
    check(.01);
    edit(@"ct.singing", Auto, .5);
    check(.01, 1);
    edit(@"ct.pitch", SingingRetune, 15. / 200.);
    edit(@"ct.reset", SingingRetune, .07);
    auto tonic = control(root, @"ct.key");
    auto strength = control(root, @"ct.strength");
    verify([tonic accessibilityPerformDecrement] && ctl.getParamNormalized(Tonic) == 1. &&
               [tonic.accessibilityValueDescription isEqualToString:@"B"] &&
               [tonic accessibilityPerformIncrement] && ctl.getParamNormalized(Tonic) == 0.,
           "key accessibility wrap");
    edit(@"ct.major", NoteScale, .5);
    verify([control(root, @"ct.major").accessibilityValue boolValue] &&
               ![control(root, @"ct.chromatic").accessibilityValue boolValue],
           "scale accessibility");
    edit(@"ct.chromatic", NoteScale, 0.);
    verify([strength accessibilityPerformDecrement] && ctl.getParamNormalized(Strength) == .99 &&
               [strength.accessibilityValueDescription isEqualToString:@"99 percent"] &&
               [strength accessibilityPerformIncrement] && ctl.getParamNormalized(Strength) == 1.,
           "strength accessibility");
    edit(@"ct.speech", Auto, 1.);
    edit(@"ct.pitch", SpeechRetune, 81. / 200.);
    edit(@"ct.reset", SpeechRetune, .4);
    edit(@"ct.bypass", Bypass, 1.);
    check(.01, 2, true);
    edit(@"ct.bypass", Bypass, 0.);
    edit(@"ct.manual", Auto, 0.);
    check(.01);
    int before = handler.gestures;
    auto theme = control(root, @"ct.theme");
    verify([theme accessibilityPerformPress] && [theme.accessibilityValue boolValue] &&
               [theme accessibilityPerformPress] && ![theme.accessibilityValue boolValue],
           "appearance accessibility");
    for (double a : {0., .249999, .25, .5, .749999, .75, 1., 0.}) {
        verify(ctl.setParamNormalized(Auto, a) == kResultTrue, "automate Auto");
        check(.01, a < .25 ? 0 : a < .75 ? 1 : 2);
    }
    for (double b : {0., .499999, .5, 1., 0.}) {
        verify(ctl.setParamNormalized(Bypass, b) == kResultTrue, "automate Bypass");
        check(.01, 0, b >= .5);
    }
    verify(ctl.setParamNormalized(Pitch, .5) == kResultTrue && handler.gestures == before,
           "appearance or automation created edit");
    check(0.);
    std::puts("appkitAccessibility=pass actions=pass readout=pass thresholds=pass");
}
