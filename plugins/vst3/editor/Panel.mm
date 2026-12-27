// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "Design.hpp"
#include <convturn/Engine.hpp>

using namespace ctplugin;
using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace design;

namespace {
enum Part { Knob, Minus, Plus, Reset, Manual, Singing, Speech, Switch, Theme, Parts };
struct Placement {
    NSString* __unsafe_unretained name;
    NSString* __unsafe_unretained title;
    NSString* __unsafe_unretained tip;
    NSRect frame;
    ParamID id;
};

// 832 wide, 40 pt margins, twelve 48 pt columns separated by 16 pt gutters.
// The first four columns are the pitch readout, the last four are modes.
const Placement layout[] = {
    {@"ct.pitch", @"Pitch in semitones",
     @"Drag vertically. Hold Shift for fine tuning. Double-click for zero.",
     NSMakeRect(248, 104, 272, 264), Pitch},
    {@"ct.minus", @"Down one semitone", @"Lower by one semitone", NSMakeRect(40, 292, 60, 48), Pitch},
    {@"ct.plus", @"Up one semitone", @"Raise by one semitone", NSMakeRect(108, 292, 60, 48), Pitch},
    {@"ct.reset", @"Reset pitch", @"Return to zero semitones", NSMakeRect(180, 292, 60, 48), Pitch},
    {@"ct.manual", @"Manual", @"Shift the voice by a fixed interval", NSMakeRect(552, 168, 240, 60),
     Auto},
    {@"ct.singing", @"Auto Singing", @"Automatic correction for singing, 14 ms retune",
     NSMakeRect(552, 228, 240, 60), Auto},
    {@"ct.speech", @"Auto Speech", @"Automatic correction for speech, 80 ms retune",
     NSMakeRect(552, 288, 240, 60), Auto},
    {@"ct.bypass", @"Bypass", @"Toggle latency-matched bypass", NSMakeRect(680, 28, 112, 40), Bypass},
    {@"ct.theme", @"Dark appearance", @"Switch between light and dark. This only affects the editor.",
     NSMakeRect(760, 392, 32, 32), kNoParamId}};
static_assert(std::size(layout) == Parts);

NSImage* brand(NSString* name) {
    NSBundle* bundle = [NSBundle bundleForClass:ConvSoundTurnPanel.class];
    NSURL* url = [bundle URLForResource:name withExtension:@"svg"];
    if (!url) return nil;
    NSImage* image = [[NSImage alloc] initWithContentsOfURL:url];
    image.cacheMode = NSImageCacheNever;
    return image;
}
void drawBrand(NSImage* image, NSRect bounds) {
    [image drawInRect:bounds
              fromRect:NSZeroRect
             operation:NSCompositingOperationSourceOver
              fraction:1.
        respectFlipped:YES
                 hints:@{
                     NSImageHintInterpolation : @(NSImageInterpolationHigh)
                 }];
}
bool parsePitch(NSString* text, double& value) {
    if (text.length == 0 || text.length > 32) return false;
    auto trimmed =
        [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    auto ascii = [[trimmed stringByReplacingOccurrencesOfString:@"−" withString:@"-"]
        stringByReplacingOccurrencesOfString:@","
                                  withString:@"."];
    if ([ascii
            rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"-+0123456789."]
                                        invertedSet]]
            .location != NSNotFound)
        return false;
    auto scanner = [NSScanner scannerWithString:ascii];
    scanner.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    return [scanner scanDouble:&value] && scanner.isAtEnd && std::isfinite(value);
}
} // namespace

@interface ConvSoundTurnPanel (Controls)
@property(nonatomic, readonly) BOOL dark;
@property(nonatomic, readonly) double pitch;
@property(nonatomic, readonly) int mode;
@property(nonatomic, readonly) BOOL bypassed;
@property(nonatomic, readonly) BOOL dryOnly;
- (BOOL)activate:(Part)part;
- (BOOL)step:(double)interval;
- (BOOL)changePitch:(double)value dragging:(BOOL)dragging;
- (void)finishDrag;
- (void)focus:(NSControl*)control keyboard:(BOOL)keyboard;
- (void)startNumber;
@end

@interface ConvSoundTurnControl : NSControl
@property(nonatomic, weak) ConvSoundTurnPanel* panel;
@property(nonatomic) Part part;
@property(nonatomic) BOOL hovered;
- (instancetype)initWithPart:(Part)part panel:(ConvSoundTurnPanel*)panel;
- (void)cancelTracking;
@end

@interface ConvSoundTurnNumber : NSTextField
@property(nonatomic, weak) ConvSoundTurnPanel* panel;
@property(nonatomic) BOOL requested;
@end

@implementation ConvSoundTurnControl {
    NSTrackingArea* _area;
    BOOL _down;
    double _originY, _startValue;
}
- (instancetype)initWithPart:(Part)part panel:(ConvSoundTurnPanel*)panel {
    const auto& spec = layout[part];
    if ((self = [super initWithFrame:spec.frame])) {
        _part = part;
        _panel = panel;
        self.identifier = spec.name;
        self.toolTip = spec.tip;
        self.focusRingType = NSFocusRingTypeNone;
        self.accessibilityElement = YES;
        self.accessibilityLabel = spec.title;
        self.accessibilityHelp = spec.tip;
        self.accessibilityRole = part == Knob                         ? NSAccessibilitySliderRole
                                 : (part >= Manual && part <= Speech) ? NSAccessibilityRadioButtonRole
                                 : (part == Switch || part == Theme)  ? NSAccessibilityCheckBoxRole
                                                                      : NSAccessibilityButtonRole;
    }
    return self;
}
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return self.enabled;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}
- (void)updateTrackingAreas {
    if (_area) [self removeTrackingArea:_area];
    _area = [[NSTrackingArea alloc] initWithRect:NSZeroRect
                                         options:NSTrackingMouseEnteredAndExited |
                                                 NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
                                           owner:self
                                        userInfo:nil];
    [self addTrackingArea:_area];
    [super updateTrackingAreas];
}
- (void)resetCursorRects {
    if (self.enabled)
        [self addCursorRect:self.bounds
                     cursor:_part == Knob ? NSCursor.resizeUpDownCursor : NSCursor.pointingHandCursor];
}
- (void)mouseEntered:(NSEvent*)event {
    self.hovered = YES;
    self.needsDisplay = YES;
}
- (void)mouseExited:(NSEvent*)event {
    self.hovered = NO;
    self.needsDisplay = YES;
}

- (id)accessibilityValue {
    switch (_part) {
    case Knob:
        return @(_panel.pitch);
    case Manual:
    case Singing:
    case Speech:
        return @(_panel.mode == _part - Manual);
    case Switch:
        return @(_panel.bypassed);
    case Theme:
        return @(_panel.dark);
    default:
        return nil;
    }
}
- (NSString*)accessibilityValueDescription {
    if (_part == Knob) return [pitchString(_panel.pitch) stringByAppendingString:@" semitones"];
    if (_part == Switch) return _panel.bypassed ? @"Bypassed" : _panel.dryOnly ? @"Dry only" : @"Active";
    return [super accessibilityValueDescription];
}
- (id)accessibilityMinValue {
    return _part == Knob ? @(12. * log2(.8)) : nil;
}
- (id)accessibilityMaxValue {
    return _part == Knob ? @(12. * log2(1.2)) : nil;
}
- (BOOL)accessibilityPerformIncrement {
    return self.enabled && _part == Knob && [_panel step:.01];
}
- (BOOL)accessibilityPerformDecrement {
    return self.enabled && _part == Knob && [_panel step:-.01];
}
- (BOOL)accessibilityPerformPress {
    return self.enabled && [_panel activate:_part];
}
- (void)performClick:(id)sender {
    if (self.enabled) [_panel activate:_part];
}

- (void)mouseDown:(NSEvent*)event {
    if (!self.enabled) return;
    [_panel focus:self keyboard:NO];
    if (_part == Knob && event.clickCount > 1) {
        [_panel activate:Reset];
        return;
    }
    _originY = event.locationInWindow.y;
    _startValue = _panel.pitch;
    _down = YES;
    self.needsDisplay = YES;
}
- (void)mouseDragged:(NSEvent*)event {
    if (!_down || !self.enabled) return;
    if (_part == Knob) {
        double y = event.locationInWindow.y;
        double scale = (event.modifierFlags & NSEventModifierFlagShift) ? .002 : .02;
        _startValue = std::clamp(_startValue + (y - _originY) * scale, 12. * log2(.8), 12. * log2(1.2));
        _originY = y;
        const double snapped = (_startValue <= 12. * log2(.8) || _startValue >= 12. * log2(1.2))
                                   ? _startValue
                                   : std::round(_startValue * 100.) / 100.;
        [_panel changePitch:snapped dragging:YES];
    } else {
        self.hovered =
            NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds);
        self.needsDisplay = YES;
    }
}
- (void)mouseUp:(NSEvent*)event {
    if (!_down) return;
    _down = NO;
    if (_part == Knob)
        [_panel finishDrag];
    else if (self.enabled &&
             NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds))
        [_panel activate:_part];
    self.needsDisplay = YES;
}
- (void)cancelTracking {
    _down = NO;
    if (_part == Knob) [_panel finishDrag];
    self.needsDisplay = YES;
}
- (void)scrollWheel:(NSEvent*)event {
    if (_part != Knob || !self.enabled) {
        [super scrollWheel:event];
        return;
    }
    if (event.momentumPhase != NSEventPhaseNone || event.scrollingDeltaY == 0.) return;
    [_panel step:copysign((event.modifierFlags & NSEventModifierFlagShift) ? .01 : .1,
                          event.scrollingDeltaY)];
}
- (void)drawRect:(NSRect)dirty {
    const Palette p(_panel.dark);
    auto b = self.bounds;
    bool hover = self.enabled && _hovered;
    bool press = self.enabled && _down;
    switch (_part) {
    case Knob:
        dial(NSMakePoint(NSMidX(b), NSMidY(b) + 4), _panel.pitch, self.enabled, hover || press, p);
        break;
    case Manual:
    case Singing:
    case Speech: {
        bool selected = _panel.mode == _part - Manual;
        if (hover || press) rect(b, [p.ink colorWithAlphaComponent:press ? .09 : .045]);
        light(5, 30, selected, p);
        label(layout[_part].title, 24, 36, font(17, selected ? 700 : 400), p.ink);
        NSString* speed = _part == Manual ? @"—" : _part == Singing ? @"14 ms" : @"80 ms";
        label(speed, b.size.width - 1, 35, font(14, selected ? 500 : 400, true),
              selected ? p.ink : p.note, 1);
        break;
    }
    case Switch: {
        bool filled = _panel.bypassed || hover;
        if (filled)
            rect(b, press ? p.note : p.ink);
        else
            design::outline(b, p.ink);
        label(_panel.bypassed ? @"Activate" : @"Bypass", NSMidX(b), NSMidY(b) + 6, font(16, 500),
              filled ? p.bg : p.ink, .5);
        break;
    }
    case Minus:
    case Plus: {
        if (press || hover)
            rect(b, press ? p.note : p.ink);
        else
            design::outline(b, self.enabled ? p.ink : p.rule);
        NSColor* color = !self.enabled ? p.rule : (hover || press) ? p.bg : p.ink;
        CGFloat x = NSMidX(b), y = NSMidY(b);
        rect(NSMakeRect(x - 8, y - 1, 16, 2), color);
        if (_part == Plus) rect(NSMakeRect(x - 1, y - 8, 2, 16), color);
        break;
    }
    case Reset:
        label(@"Reset", NSMidX(b), NSMidY(b) + 5, font(14, 500), self.enabled ? p.ink : p.note, .5);
        if (hover || press) rect(NSMakeRect(11, 34, 38, 1), p.ink);
        break;
    case Theme: {
        CGFloat x = NSMidX(b), y = NSMidY(b);
        circle(x, y, 8, p.ink, 1.5);
        [NSGraphicsContext saveGraphicsState];
        NSRectClip(NSMakeRect(x - 9, y - 9, 9, 18));
        circle(x, y, 8, p.ink);
        [NSGraphicsContext restoreGraphicsState];
        if (hover || press) circle(x, y, 12, p.note, 1.);
        break;
    }
    default:
        break;
    }
}
@end

@implementation ConvSoundTurnNumber
// AppKit otherwise auto-selects the first editable text field when a window
// is ordered, leaving an old selected value over live host automation.
- (BOOL)canBecomeKeyView {
    return NO;
}
- (BOOL)acceptsFirstResponder {
    return self.enabled && _requested;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}
- (void)mouseDown:(NSEvent*)event {
    if (self.enabled) [_panel startNumber];
}
- (void)resetCursorRects {
    if (self.enabled) [self addCursorRect:self.bounds cursor:NSCursor.IBeamCursor];
}
- (void)drawRect:(NSRect)dirty {
    Palette p(_panel.dark);
    if (self.currentEditor) {
        [super drawRect:dirty];
        rect(NSMakeRect(0, self.bounds.size.height - 2, self.bounds.size.width, 2), p.ink);
        return;
    }
    NSColor* color = self.enabled ? p.ink : p.note;
    CGFloat w = label(pitchString(_panel.pitch), 2, 54, font(60, 700, true), color, 0, -.8);
    label(@"st", w + 12, 54, font(24, 500), color);
}
@end

@implementation ConvSoundTurnPanel {
    NativeController* _owner;
    ConvSoundTurnControl* _items[Parts];
    ConvSoundTurnNumber* _number;
    NSControl* _focus;
    BOOL _keyboard, _dragging, _cancelNumber, _modifiedNumber, _initialised;
    NSImage* _product[2];
    NSImage* _studio[2];
    double _pitch, _rate;
    int _mode;
    BOOL _bypassed, _dark;
}
- (instancetype)initWithController:(NativeController*)owner {
    if ((self = [super initWithFrame:NSMakeRect(0, 0, ctplugin::width, ctplugin::height)])) {
        _owner = owner;
        self.identifier = @"ct.panel";
        self.accessibilityElement = YES;
        self.accessibilityRole = NSAccessibilityGroupRole;
        self.accessibilityLabel = @"ConvTurn. Mono, 48 kilohertz only. Latency 256 samples.";
        _product[0] = brand(@"ConvTurn");
        _product[1] = brand(@"ConvTurn-Light");
        _studio[0] = brand(@"ConvSound-Studio");
        _studio[1] = brand(@"ConvSound-Studio-Light");
        for (int i = 0; i < Parts; ++i) {
            auto item = [[ConvSoundTurnControl alloc] initWithPart:Part(i) panel:self];
            _items[i] = item;
            [self addSubview:item];
        }
        _number = [[ConvSoundTurnNumber alloc] initWithFrame:NSMakeRect(36, 176, 212, 68)];
        _number.panel = self;
        _number.identifier = @"ct.value";
        _number.accessibilityLabel = @"Manual pitch in semitones";
        _number.toolTip = @"Click to enter semitones. Return to apply, Esc to cancel.";
        _number.bordered = NO;
        _number.bezeled = NO;
        _number.drawsBackground = NO;
        _number.focusRingType = NSFocusRingTypeNone;
        _number.font = font(44, 700, true);
        _number.usesSingleLineMode = YES;
        _number.delegate = self;
        _number.automaticTextCompletionEnabled = NO;
        [self addSubview:_number];
        [self refresh];
    }
    return self;
}
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)isOpaque {
    return YES;
}
- (BOOL)dark {
    return _dark;
}
- (BOOL)bypassed {
    return _bypassed;
}
- (BOOL)dryOnly {
    return _rate > 0. && _rate != convturn::sampleRate;
}
- (int)mode {
    return _mode;
}
- (double)pitch {
    return _pitch;
}

- (void)refresh {
    if (!_owner) return;
    const double normalized = _owner->getParamNormalized(Pitch);
    const double mode = _owner->getParamNormalized(Auto);
    const double previous = _pitch;
    const int nextMode = mode < .25 ? 0 : mode < .75 ? 1 : 2;
    const BOOL nextBypass = _owner->getParamNormalized(Bypass) >= .5;
    const bool full = !_initialised || _mode != nextMode || _bypassed != nextBypass ||
                      _dark != _owner->dark() || _rate != _owner->rate();
    _initialised = YES;
    _pitch = _owner->normalizedParamToPlain(Pitch, normalized);
    _mode = nextMode;
    _bypassed = nextBypass;
    _dark = _owner->dark();
    _rate = _owner->rate();
    const BOOL manual = _mode == 0;
    if (!manual && full) {
        [_items[Knob] cancelTracking];
        if (_number.currentEditor) [self abandonNumber];
    }
    for (int i = 0; i < Parts; ++i) {
        if (!full && i > Plus) break;
        ConvSoundTurnControl* item = _items[i];
        BOOL enabled = (layout[i].id != Pitch || manual);
        if (i == Minus && normalized <= 0.) enabled = NO;
        if (i == Plus && normalized >= 1.) enabled = NO;
        if (item.enabled != enabled) {
            item.enabled = enabled;
            [self.window invalidateCursorRectsForView:item];
            item.needsDisplay = YES;
        }
        if (full || i == Knob) item.needsDisplay = YES;
    }
    if (_number.enabled != manual) {
        _number.enabled = manual;
        _number.editable = manual;
        _number.selectable = manual;
        [self.window invalidateCursorRectsForView:_number];
    }
    if (full) _number.textColor = Palette(_dark).ink;
    if (!_number.currentEditor) _number.stringValue = pitchString(_pitch);
    _number.needsDisplay = YES;
    if (_focus && !_focus.enabled) {
        _focus = nil;
        self.needsDisplay = YES;
    }
    if (full)
        self.needsDisplay = YES;
    else if (manual)
        [self setNeedsDisplayInRect:NSMakeRect(40, 244, 200, 28)];
    if (previous != _pitch && self.window)
        NSAccessibilityPostNotification(_items[Knob], NSAccessibilityValueChangedNotification);
}

- (void)drawRect:(NSRect)dirty {
    const Palette p(_dark);
    rect(self.bounds, p.bg);
    if (NSMinY(dirty) < 72) drawBrand(_product[_dark], NSMakeRect(40, 28, 216, 216 * 104. / 568.5));
    if (NSMaxY(dirty) > 396) drawBrand(_studio[_dark], NSMakeRect(40, 399, 208, 208 * 115. / 1275.0559));
    NSString* state = _bypassed ? @"Bypassed" : self.dryOnly ? @"Dry only" : @"Active";
    CGFloat status = label(state, 656, 54, font(16, 500), p.ink, 1);
    light(656 - status - 14, 48, !_bypassed && !self.dryOnly, p);
    rect(NSMakeRect(40, 92, 752, 2), p.ink);
    rect(NSMakeRect(40, 372, 752, 1), p.ink);
    label(_mode ? @"Manual pitch" : @"Pitch", 40, 146, font(24, 600), _mode ? p.note : p.ink, 0, -.6);
    label(@"Mode", 552, 146, font(24, 600), p.ink, 0, -.6);
    label(@"Retune", 792, 146, font(12), p.note, 1);
    for (CGFloat y : {168., 228., 288., 348.})
        rect(NSMakeRect(552, y, 240, 1), p.rule);
    NSString* ratio = [NSString stringWithFormat:@"%.4f ×", std::exp2(_pitch / 12.)];
    label(_mode == 0 ? ratio : @"Inactive in Auto", 40, 260, font(16, 400, true), p.note);
    NSString* details =
        self.dryOnly
            ? [NSString stringWithFormat:
                            @"%.6g kHz input    /    Set host to 48 kHz    /    Latency 256 samples",
                            _rate / 1000.]
            : @"48 kHz only     /     Mono     /     Latency 256 samples";
    label(details, 732, 413, font(13, 400, true), self.dryOnly ? p.ink : p.note, 1);
    rect(NSMakeRect(748, 400, 1, 16), p.rule);
    if (_keyboard && _focus && _focus.enabled) {
        NSRect r = NSInsetRect(_focus.frame, -6, -6);
        if (_focus == _items[Knob])
            circle(NSMidX(r), NSMidY(r) + 4, 87, p.ink, 2);
        else
            design::outline(r, p.ink, 2);
    }
}
- (ParamID)parameterAt:(NSPoint)pt {
    if (NSPointInRect(pt, _number.frame)) return Pitch;
    for (const auto& spec : layout)
        if (NSPointInRect(pt, spec.frame)) return spec.id;
    return kNoParamId;
}
- (BOOL)set:(ParamID)parameter normalized:(double)value dragging:(BOOL)drag {
    if (!_owner || !std::isfinite(value)) return NO;
    value = std::clamp(value, 0., 1.);
    const double previous = _owner->getParamNormalized(parameter);
    if (std::abs(previous - value) < 1.e-12) return NO;
    if (!drag) [self finishDrag];
    // Open the gesture only on the first effective change. A click without
    // movement or a hit at the limit must not generate a phantom edit.
    if (!_dragging) {
        if (_owner->beginEdit(parameter) != kResultOk) return NO;
        _dragging = drag;
    }
    _owner->setParamNormalized(parameter, value);
    const bool accepted = _owner->performEdit(parameter, value) == kResultTrue;
    if (!accepted && _owner->getParamNormalized(parameter) == value)
        _owner->setParamNormalized(parameter, previous);
    if (!drag) _owner->endEdit(parameter);
    return accepted;
}
- (BOOL)changePitch:(double)value dragging:(BOOL)drag {
    if (!_owner || _mode || !std::isfinite(value)) return NO;
    value = std::clamp(value, 12. * log2(.8), 12. * log2(1.2));
    double n = _owner->plainParamToNormalized(Pitch, value);
    if (n < 1.e-12) n = 0.;
    if (n > 1. - 1.e-12) n = 1.;
    return [self set:Pitch normalized:n dragging:drag];
}
- (BOOL)step:(double)interval {
    return [self changePitch:_pitch + interval dragging:NO];
}
- (void)finishDrag {
    if (_dragging && _owner) {
        _dragging = NO;
        _owner->endEdit(Pitch);
    }
}
- (BOOL)activate:(Part)part {
    if (!_owner || !_items[part].enabled) return NO;
    switch (part) {
    case Manual:
    case Singing:
    case Speech:
        return [self set:Auto normalized:double(part - Manual) * .5 dragging:NO];
    case Switch:
        return [self set:Bypass normalized:_bypassed ? 0. : 1. dragging:NO];
    case Minus:
        return [self step:-1.];
    case Plus:
        return [self step:1.];
    case Reset:
        return [self changePitch:0. dragging:NO];
    case Theme:
        _owner->toggleAppearance();
        return YES;
    case Knob:
        [self startNumber];
        return YES;
    default:
        return NO;
    }
}
- (void)focus:(NSControl*)control keyboard:(BOOL)keyboard {
    _focus = control;
    _keyboard = keyboard;
    if (control) [self.window makeFirstResponder:control];
    self.needsDisplay = YES;
}
- (void)startNumber {
    if (!_owner || !_number.enabled) return;
    [self finishDrag];
    _focus = _number;
    _keyboard = NO;
    _cancelNumber = NO;
    _modifiedNumber = NO;
    _number.stringValue = [NSString stringWithFormat:@"%.2f", _pitch];
    _number.requested = YES;
    [_number selectText:nil];
    _number.requested = NO;
    _number.needsDisplay = YES;
    self.needsDisplay = YES;
}
- (void)abandonNumber {
    _cancelNumber = YES;
    [_number abortEditing];
    _number.stringValue = pitchString(_pitch);
    _number.needsDisplay = YES;
    _cancelNumber = NO;
}
- (void)controlTextDidChange:(NSNotification*)notification {
    _modifiedNumber = YES;
}
- (void)controlTextDidEndEditing:(NSNotification*)notification {
    double value{};
    if (_modifiedNumber && !_cancelNumber &&
        [notification.userInfo[@"NSTextMovement"] integerValue] != NSCancelTextMovement &&
        parsePitch(_number.stringValue, value))
        [self changePitch:value dragging:NO];
    _number.stringValue = pitchString(_pitch);
    _number.needsDisplay = YES;
}
- (BOOL)control:(NSControl*)control textView:(NSTextView*)textView doCommandBySelector:(SEL)selector {
    if (selector == @selector(insertNewline:)) {
        [self focus:_items[Knob] keyboard:NO];
        return YES;
    }
    if (selector == @selector(cancelOperation:)) {
        [self abandonNumber];
        [self focus:_items[Knob] keyboard:NO];
        return YES;
    }
    return NO;
}
- (void)mouseDown:(NSEvent*)event {
    if (_number.currentEditor) [self.window makeFirstResponder:nil];
    _focus = nil;
    self.needsDisplay = YES;
}
- (void)leave {
    for (int i = 0; i < Parts; ++i)
        [_items[i] cancelTracking];
    if (_number.currentEditor) [self abandonNumber];
    _focus = nil;
    self.needsDisplay = YES;
}
- (void)disconnect {
    [self leave];
    _owner = nullptr;
    _number.delegate = nil;
    _number.panel = nil;
    for (int i = 0; i < Parts; ++i)
        _items[i].panel = nil;
}
- (BOOL)wheel:(float)distance {
    if (!std::isfinite(distance) || !distance || !_items[Knob].hovered) return NO;
    return [self step:std::copysign(.1, distance)];
}

// Hosts own key routing in VST3. Handle only keys that we consume and
// leave transport/shortcuts alone. Ordinary Cocoa text editing still works
// when the host dispatches directly to the active field editor.
- (BOOL)key:(char16)key code:(int16)code modifiers:(int16)mods {
    if (!_owner || (mods & (kCommandKey | kControlKey | kAlternateKey))) return NO;
    if (NSTextView* editor = (NSTextView*)_number.currentEditor) {
        if (code == KEY_ESCAPE) {
            [self abandonNumber];
            [self focus:_items[Knob] keyboard:YES];
            return YES;
        }
        if (code == KEY_RETURN || code == KEY_ENTER) {
            [self focus:_items[Knob] keyboard:YES];
            return YES;
        }
        if (code == KEY_BACK) {
            [editor deleteBackward:nil];
            return YES;
        }
        if (code == KEY_DELETE) {
            [editor deleteForward:nil];
            return YES;
        }
        if (code == KEY_LEFT) {
            [editor moveLeft:nil];
            return YES;
        }
        if (code == KEY_RIGHT) {
            [editor moveRight:nil];
            return YES;
        }
        if ((key >= u'0' && key <= u'9') || key == u'+' || key == u'-' || key == u'.' || key == u',') {
            unichar c = key;
            [editor insertText:[NSString stringWithCharacters:&c length:1]
                replacementRange:editor.selectedRange];
            return YES;
        }
        if (code != KEY_TAB) return NO;
    }
    if (code == KEY_TAB) {
        NSControl* order[] = {_items[Switch],  _items[Knob],   _items[Minus],
                              _items[Plus],    _items[Reset],  _items[Manual],
                              _items[Singing], _items[Speech], _items[Theme]};
        constexpr int n = std::size(order);
        int direction = (mods & kShiftKey) ? -1 : 1;
        int index = direction == 1 ? -1 : n;
        for (int i = 0; i < n; ++i)
            if (_focus == order[i]) index = i;
        for (int i = index + direction; i >= 0 && i < n; i += direction) {
            if (!order[i].enabled) continue;
            [self focus:order[i] keyboard:YES];
            return YES;
        }
        [self leave];
        return NO;
    }
    if (!_focus || !_focus.enabled || _focus == _number) return NO;
    Part part = ((ConvSoundTurnControl*)_focus).part;
    if (code == KEY_RETURN || code == KEY_ENTER || code == KEY_SPACE) {
        [self activate:part];
        return YES;
    }
    if (part == Knob) {
        if (code == KEY_HOME) {
            [self activate:Reset];
            return YES;
        }
        const int direction = code == KEY_UP || code == KEY_RIGHT    ? 1
                              : code == KEY_DOWN || code == KEY_LEFT ? -1
                                                                     : 0;
        if (direction) {
            [self step:direction * ((mods & kShiftKey) ? 1. : .01)];
            return YES;
        }
    } else if (part >= Manual && part <= Speech) {
        int direction = code == KEY_UP || code == KEY_LEFT      ? -1
                        : code == KEY_DOWN || code == KEY_RIGHT ? 1
                                                                : 0;
        if (direction) {
            Part next = Part(Manual + (part - Manual + direction + 3) % 3);
            [self focus:_items[next] keyboard:YES];
            [self activate:next];
            return YES;
        }
    }
    return NO;
}
@end
