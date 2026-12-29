// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "Design.hpp"

using namespace ctplugin;
using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace design;

namespace {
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
    Root,
    Chromatic,
    Major,
    Minor,
    Amount,
    Parts
};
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
    {@"ct.singing", @"Auto Singing", @"Correct the center of a sung note", NSMakeRect(552, 228, 240, 60),
     Auto},
    {@"ct.speech", @"Auto Speech", @"Follow the observed speech pitch", NSMakeRect(552, 288, 240, 60),
     Auto},
    {@"ct.bypass", @"Bypass", @"Toggle latency-matched bypass", NSMakeRect(680, 28, 112, 40), Bypass},
    {@"ct.theme", @"Dark appearance", @"Switch between light and dark. This only affects the editor.",
     NSMakeRect(760, 512, 32, 32), kNoParamId},
    {@"ct.key", @"Key", @"Choose a key. Chromatic uses all twelve notes.", NSMakeRect(40, 424, 176, 44),
     Tonic},
    {@"ct.chromatic", @"Chromatic", @"All twelve semitones", NSMakeRect(232, 424, 104, 44), NoteScale},
    {@"ct.major", @"Major", @"Major scale", NSMakeRect(336, 424, 72, 44), NoteScale},
    {@"ct.minor", @"Natural minor", @"Natural minor scale", NSMakeRect(408, 424, 128, 44), NoteScale},
    {@"ct.strength", @"Strength",
     @"Auto correction strength. Zero returns dry audio. Double-click for 100%.",
     NSMakeRect(552, 424, 240, 44), Strength}};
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
NSString* dialString(double value, int mode) {
    return mode ? [NSString stringWithFormat:@"%d", int(value)] : pitchString(value);
}
bool parseNumber(NSString* text, double& value) {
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
@property(nonatomic, readonly) double dial;
- (int)valueFor:(ParameterId)parameter;
- (BOOL)adjust:(Part)part by:(int)step;
- (void)dragDial:(double&)start by:(double)dy fine:(BOOL)fine;
- (void)startStrength:(double)x;
- (void)dragStrength:(double)x;
- (void)clickStrength;
- (BOOL)canClickStrength;
@property(nonatomic, readonly) int mode;
@property(nonatomic, readonly) BOOL bypassed;
@property(nonatomic, readonly) BOOL dryOnly;
- (BOOL)activate:(Part)part;
- (BOOL)step:(double)interval;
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
- (void)cancelStrengthClick;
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
        self.accessibilityRole =
            (part == Knob || part == Root || part == Amount) ? NSAccessibilitySliderRole
            : ((part >= Manual && part <= Speech) || (part >= Chromatic && part <= Minor))
                ? NSAccessibilityRadioButtonRole
            : (part == Switch || part == Theme) ? NSAccessibilityCheckBoxRole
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
                     cursor:_part == Knob     ? NSCursor.resizeUpDownCursor
                            : _part == Amount ? NSCursor.resizeLeftRightCursor
                                              : NSCursor.pointingHandCursor];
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
        return @(_panel.dial);
    case Root:
        return @([_panel valueFor:Tonic]);
    case Amount:
        return @([_panel valueFor:Strength]);
    case Chromatic:
    case Major:
    case Minor:
        return @([_panel valueFor:NoteScale] == _part - Chromatic);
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
    if (_part == Knob)
        return [dialString(_panel.dial, _panel.mode)
            stringByAppendingString:_panel.mode ? @" milliseconds" : @" semitones"];
    if (_part == Root) return [NSString stringWithUTF8String:keyNames[([_panel valueFor:Tonic])]];
    if (_part == Amount) return [NSString stringWithFormat:@"%d percent", [_panel valueFor:Strength]];
    if (_part == Switch)
        return _panel.bypassed                              ? @"Bypassed"
               : _panel.dryOnly                             ? @"Dry only"
               : _panel.mode && ![_panel valueFor:Strength] ? @"Dry (0%)"
                                                            : @"Active";
    return [super accessibilityValueDescription];
}
- (id)accessibilityMinValue {
    if (_part == Root || _part == Amount) return @0;
    return _part == Knob ? @(_panel.mode ? 0. : 12. * log2(.8)) : nil;
}
- (id)accessibilityMaxValue {
    if (_part == Root) return @11;
    if (_part == Amount) return @100;
    return _part == Knob ? @(_panel.mode ? 200. : 12. * log2(1.2)) : nil;
}
- (BOOL)accessibilityPerformIncrement {
    return self.enabled && [_panel adjust:_part by:1];
}
- (BOOL)accessibilityPerformDecrement {
    return self.enabled && [_panel adjust:_part by:-1];
}
- (BOOL)accessibilityPerformPress {
    return self.enabled && [_panel activate:_part];
}
- (void)performClick:(id)sender {
    if (self.enabled) [_panel activate:_part];
}

- (void)cancelStrengthClick {
    [NSObject cancelPreviousPerformRequestsWithTarget:self
                                             selector:@selector(commitStrengthClick)
                                               object:nil];
}
- (void)commitStrengthClick {
    [_panel clickStrength];
}
- (void)mouseDown:(NSEvent*)event {
    if (!self.enabled) return;
    if (_part == Amount) [self cancelStrengthClick];
    [_panel focus:self keyboard:NO];
    if ((_part == Knob || _part == Amount) && event.clickCount > 1) {
        [_panel activate:_part == Knob ? Reset : Amount];
        return;
    }
    _originY = event.locationInWindow.y;
    _startValue = _panel.dial;
    _down = YES;
    if (_part == Amount)
        [_panel startStrength:[self convertPoint:event.locationInWindow fromView:nil].x];
    self.needsDisplay = YES;
}
- (void)mouseDragged:(NSEvent*)event {
    if (!_down || !self.enabled) return;
    if (_part == Knob) {
        double y = event.locationInWindow.y;
        [_panel dragDial:_startValue
                      by:y - _originY
                    fine:(event.modifierFlags & NSEventModifierFlagShift) != 0];
        _originY = y;
    } else if (_part == Amount) {
        [_panel dragStrength:[self convertPoint:event.locationInWindow fromView:nil].x];
    } else {
        self.hovered =
            NSPointInRect([self convertPoint:event.locationInWindow fromView:nil], self.bounds);
        self.needsDisplay = YES;
    }
}
- (void)mouseUp:(NSEvent*)event {
    if (!_down) return;
    _down = NO;
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    if (_part == Amount && NSPointInRect(pt, self.bounds) && [_panel canClickStrength])
        [self performSelector:@selector(commitStrengthClick)
                   withObject:nil
                   afterDelay:NSEvent.doubleClickInterval];
    if (_part == Knob || _part == Amount)
        [_panel finishDrag];
    else if (self.enabled && NSPointInRect(pt, self.bounds)) {
        if (_part == Root)
            [_panel adjust:Root by:pt.x < NSMidX(self.bounds) ? -1 : 1];
        else
            [_panel activate:_part];
    }
    self.needsDisplay = YES;
}
- (void)cancelTracking {
    if (_part == Amount) [self cancelStrengthClick];
    // A host mode change only reassigns the dial. An unrelated Strength
    // gesture in the same panel must stay open until its own mouse-up.
    if (!_down) return;
    _down = NO;
    if (_part == Knob || _part == Amount) [_panel finishDrag];
    self.needsDisplay = YES;
}
- (void)scrollWheel:(NSEvent*)event {
    if ((_part != Knob && _part != Root && _part != Amount) || !self.enabled) {
        [super scrollWheel:event];
        return;
    }
    if (event.momentumPhase != NSEventPhaseNone || event.scrollingDeltaY == 0.) return;
    const int sign = event.scrollingDeltaY > 0. ? 1 : -1;
    const bool fine = event.modifierFlags & NSEventModifierFlagShift;
    if (_part == Knob && !_panel.mode)
        [_panel step:sign * (fine ? .01 : .1)];
    else
        [_panel adjust:_part by:sign * (_part == Root || fine ? 1 : 5)];
}
- (void)drawRect:(NSRect)dirty {
    const Palette p(_panel.dark);
    auto b = self.bounds;
    bool hover = self.enabled && _hovered;
    bool press = self.enabled && _down;
    switch (_part) {
    case Knob:
        dial(NSMakePoint(NSMidX(b), NSMidY(b) + 4), _panel.dial, _panel.mode != 0, hover || press, p);
        break;
    case Manual:
    case Singing:
    case Speech: {
        bool selected = _panel.mode == _part - Manual;
        if (hover || press) rect(b, [p.ink colorWithAlphaComponent:press ? .09 : .045]);
        light(5, 30, selected, p);
        label(layout[_part].title, 24, 36, font(17, selected ? 700 : 400), p.ink);
        NSString* speed =
            _part == Manual ? @"—"
                            : [NSString stringWithFormat:@"%d ms", [_panel valueFor:_part == Singing
                                                                                        ? SingingRetune
                                                                                        : SpeechRetune]];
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
    case Root: {
        design::outline(b, hover || press ? p.ink : p.rule);
        NSString* key = [NSString stringWithUTF8String:keyNames[([_panel valueFor:Tonic])]];
        label(key, 88, 28, font(17, 700), p.ink, .5);
        for (double sign : {-1., 1.}) {
            double x = 88 + 68 * sign;
            line({x - sign * 5, 17}, {x, 22}, p.ink, 1.5);
            line({x, 22}, {x - sign * 5, 27}, p.ink, 1.5);
        }
        break;
    }
    case Chromatic:
    case Major:
    case Minor: {
        const bool selected = [_panel valueFor:NoteScale] == _part - Chromatic;
        if (selected)
            rect(b, p.ink);
        else
            design::outline(b, hover || press ? p.ink : p.rule);
        label(layout[_part].title, NSMidX(b), 27, font(14, selected ? 700 : 400),
              selected ? p.bg : p.ink, .5);
        break;
    }
    case Amount: {
        double x = 8 + 224 * [_panel valueFor:Strength] / 100.;
        rect(NSMakeRect(8, 21, 224, 2), p.rule);
        rect(NSMakeRect(8, 21, x - 8, 2), p.ink);
        circle(x, 22, 8, p.ink);
        if (hover || press) circle(x, 22, 3, p.bg);
        break;
    }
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
    CGFloat w = label(dialString(_panel.dial, _panel.mode), 2, 54, font(60, 700, true), color, 0,
                      _panel.mode ? 0. : -.8);
    label(_panel.mode ? @"ms" : @"st", w + 12, 54, font(24, 500), color);
}
@end

@implementation ConvSoundTurnPanel {
    Controls _edits;
    ConvSoundTurnControl* _items[Parts];
    ConvSoundTurnNumber* _number;
    NSControl* _focus;
    BOOL _keyboard, _cancelNumber, _modifiedNumber, _initialised;
    NSImage* _product[2];
    NSImage* _studio[2];
    double _dial;
    StreamInfo _stream;
    NSString* _details;
    int _values[count];
    int _mode;
    BOOL _bypassed, _dark;
}
- (instancetype)initWithController:(NativeController*)owner {
    if ((self = [super initWithFrame:NSMakeRect(0, 0, ctplugin::width, ctplugin::height)])) {
        _edits.owner = owner;
        self.identifier = @"ct.panel";
        self.accessibilityElement = YES;
        self.accessibilityRole = NSAccessibilityGroupRole;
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
        _number.editable = YES;
        _number.selectable = YES;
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
    return _stream.dryOnly;
}
- (int)mode {
    return _mode;
}
- (double)dial {
    return _dial;
}
- (int)valueFor:(ParameterId)parameter {
    return _values[parameter];
}

- (void)refresh {
    if (!_edits.owner) return;
    const int next = _edits.value(Auto);
    const auto id = dialParameter(next);
    const double normalized = _edits.dialPosition(next);
    const double previous = _dial;
    const bool reassigned = !_initialised || _mode != next;
    if (reassigned) {
        for (auto part : {Knob, Minus, Plus, Reset})
            [_items[part] cancelTracking];
        if (_number.currentEditor) [self abandonNumber];
        NSString* titles[] = {next == 1 ? @"Singing retune in milliseconds"
                                        : @"Speech retune in milliseconds",
                              @"Down one millisecond", @"Up one millisecond", @"Reset retune"};
        NSString* tips[] = {
            @"Drag vertically. Hold Shift for fine adjustment. Double-click to reset retune.",
            @"Decrease by one millisecond", @"Increase by one millisecond",
            @"Restore this mode's default time"};
        for (auto part : {Knob, Minus, Plus, Reset}) {
            auto item = _items[part];
            item.accessibilityLabel = next ? titles[part] : layout[part].title;
            item.toolTip = next ? tips[part] : layout[part].tip;
            item.accessibilityHelp = item.toolTip;
        }
        _number.accessibilityLabel = next ? titles[Knob] : @"Manual pitch in semitones";
        _number.toolTip = next ? @"Enter milliseconds (0–200). Return to apply, Esc to cancel."
                               : @"Click to enter semitones. Return to apply, Esc to cancel.";
    }
    const bool setupChanged = !_initialised || _stream != _edits.owner->streamInfo();
    if (setupChanged) {
        _stream = _edits.owner->streamInfo();
        _details = [NSString stringWithUTF8String:_stream.details.c_str()];
        self.accessibilityLabel = [@"ConvTurn. " stringByAppendingString:_details];
        if (self.window)
            NSAccessibilityPostNotification(self, NSAccessibilityTitleChangedNotification);
    }
    const bool full = reassigned || _dark != _edits.owner->dark() || setupChanged;
    bool changed[count]{};
    for (auto parameter : {Auto, Bypass, SingingRetune, SpeechRetune, Tonic, NoteScale, Strength}) {
        const int value = _edits.value(parameter);
        changed[parameter] = _values[parameter] != value;
        _values[parameter] = value;
    }
    if (changed[Strength]) [_items[Amount] cancelStrengthClick];
    _initialised = YES;
    _mode = next;
    _dial = _edits.plain(id);
    _bypassed = _values[Bypass];
    _dark = _edits.owner->dark();
    const bool moved = previous != _dial;
    for (int i = 0; i < Parts; ++i) {
        auto item = _items[i];
        const BOOL enabled = (i != Minus || normalized > 0.) && (i != Plus || normalized < 1.);
        if (item.enabled != enabled) {
            item.enabled = enabled;
            [self.window invalidateCursorRectsForView:item];
            item.needsDisplay = YES;
        }
        const bool updated = (i == Knob && (moved || reassigned)) ||
                             (i >= Manual && i <= Speech &&
                              (reassigned || (i == Singing && changed[SingingRetune]) ||
                               (i == Speech && changed[SpeechRetune]))) ||
                             (i == Switch && (changed[Bypass] || changed[Strength] || full)) ||
                             (i == Root && changed[Tonic]) ||
                             (i >= Chromatic && i <= Minor && changed[NoteScale]) ||
                             (i == Amount && changed[Strength]);
        if (full || updated) item.needsDisplay = YES;
        if (updated && self.window)
            NSAccessibilityPostNotification(item, NSAccessibilityValueChangedNotification);
    }
    if (full) _number.textColor = Palette(_dark).ink;
    if (full || moved) {
        if (!_number.currentEditor) _number.stringValue = dialString(_dial, _mode);
        _number.needsDisplay = YES;
    }
    if (_focus && !_focus.enabled) {
        _focus = nil;
        self.needsDisplay = YES;
    }
    if (full || changed[Bypass] || changed[Strength])
        self.needsDisplay = YES;
    else if (!_mode && moved)
        [self setNeedsDisplayInRect:NSMakeRect(40, 244, 200, 28)];
}

- (void)drawRect:(NSRect)dirty {
    const Palette p(_dark);
    rect(self.bounds, p.bg);
    if (NSMinY(dirty) < 72) drawBrand(_product[_dark], NSMakeRect(40, 28, 216, 216 * 104. / 568.5));
    if (NSMaxY(dirty) > 516) drawBrand(_studio[_dark], NSMakeRect(40, 519, 208, 208 * 115. / 1275.0559));
    const bool dry = _mode && !_values[Strength];
    NSString* state = _bypassed      ? @"Bypassed"
                      : self.dryOnly ? @"Dry only"
                      : dry          ? @"Dry (0%)"
                                     : @"Active";
    CGFloat status = label(state, 656, 54, font(16, 500), p.ink, 1);
    light(656 - status - 14, 48, !_bypassed && !self.dryOnly && !dry, p);
    rect(NSMakeRect(40, 92, 752, 2), p.ink);
    rect(NSMakeRect(40, 372, 752, 1), p.rule);
    rect(NSMakeRect(40, 492, 752, 1), p.ink);
    label(_mode ? @"Retune" : @"Pitch", 40, 146, font(24, 600), p.ink, 0, -.6);
    label(@"Mode", 552, 146, font(24, 600), p.ink, 0, -.6);
    label(@"Retune", 792, 146, font(12), p.note, 1);
    for (CGFloat y : {168., 228., 288., 348.})
        rect(NSMakeRect(552, y, 240, 1), p.rule);
    NSString* subtitle = _mode == 0   ? [NSString stringWithFormat:@"%.4f ×", std::exp2(_dial / 12.)]
                         : _mode == 1 ? @"Auto Singing"
                                      : @"Auto Speech";
    label(subtitle, 40, 260, font(16, 400, true), p.note);
    label(@"Key", 40, 408, font(16, 600), p.ink);
    label(@"Scale", 232, 408, font(16, 600), p.ink);
    label(@"Strength", 552, 408, font(16, 600), p.ink);
    label([NSString stringWithFormat:@"%d %%", _values[Strength]], 792, 408, font(16, 600, true), p.ink,
          1.);
    label(_details, 732, 533, font(13, 400, true), self.dryOnly ? p.ink : p.note, 1);
    rect(NSMakeRect(748, 520, 1, 16), p.rule);
    if (_keyboard && _focus && _focus.enabled) {
        NSRect r = NSInsetRect(_focus.frame, -6, -6);
        if (_focus == _items[Knob])
            circle(NSMidX(r), NSMidY(r) + 4, 87, p.ink, 2);
        else
            design::outline(r, p.ink, 2);
    }
}
- (ParamID)parameterAt:(NSPoint)pt {
    if (NSPointInRect(pt, _number.frame)) return dialParameter(_mode);
    for (const auto& spec : layout)
        if (NSPointInRect(pt, spec.frame)) return spec.id == Pitch ? dialParameter(_mode) : spec.id;
    return kNoParamId;
}
- (BOOL)step:(double)interval {
    return _edits.changeDial(_mode, _dial + interval);
}
- (BOOL)adjust:(Part)part by:(int)step {
    if (!_edits.owner) return NO;
    if (part == Root) return _edits.stepKey(step);
    if (part == Amount) return _edits.strength(_values[Strength] + step);
    if (part == Knob) return [self step:step * (_mode ? 1. : .01)];
    return NO;
}
- (void)dragDial:(double&)start by:(double)dy fine:(BOOL)fine {
    _edits.dragDial(_mode, start, dy, fine);
}
- (void)startStrength:(double)x {
    _edits.startStrength(x);
}
- (void)dragStrength:(double)x {
    _edits.dragStrength(x);
}
- (void)clickStrength {
    _edits.clickStrength();
}
- (BOOL)canClickStrength {
    return _edits.canClickStrength();
}
- (void)finishDrag {
    _edits.finish();
}
- (BOOL)activate:(Part)part {
    if (!_edits.owner || !_items[part].enabled) return NO;
    switch (part) {
    case Manual:
    case Singing:
    case Speech:
        return _edits.set(Auto, double(part - Manual) * .5);
    case Switch:
        return _edits.set(Bypass, _bypassed ? 0. : 1.);
    case Minus:
        return [self step:-1.];
    case Plus:
        return [self step:1.];
    case Reset:
        return _edits.set(dialParameter(_mode), defaults[dialParameter(_mode)]);
    case Root:
        return _edits.stepKey(1);
    case Chromatic:
    case Major:
    case Minor:
        return _edits.set(NoteScale, double(part - Chromatic) * .5);
    case Amount:
        return _edits.strength(100.);
    case Theme:
        _edits.owner->toggleAppearance();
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
    if (!_edits.owner || !_number.enabled) return;
    [self finishDrag];
    _focus = _number;
    _keyboard = NO;
    _cancelNumber = NO;
    _modifiedNumber = NO;
    _number.stringValue = _mode ? dialString(_dial, _mode) : [NSString stringWithFormat:@"%.2f", _dial];
    _number.requested = YES;
    [_number selectText:nil];
    _number.requested = NO;
    _number.needsDisplay = YES;
    self.needsDisplay = YES;
}
- (void)abandonNumber {
    _cancelNumber = YES;
    [_number abortEditing];
    _number.stringValue = dialString(_dial, _mode);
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
        parseNumber(_number.stringValue, value))
        _edits.changeDial(_mode, value);
    _number.stringValue = dialString(_dial, _mode);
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
    _edits.owner = nullptr;
    _number.delegate = nil;
    _number.panel = nil;
    for (int i = 0; i < Parts; ++i)
        _items[i].panel = nil;
}
- (BOOL)wheel:(float)distance {
    if (!std::isfinite(distance) || !distance) return NO;
    int sign = distance > 0. ? 1 : -1;
    if (_items[Root].hovered) return [self adjust:Root by:sign];
    if (_items[Amount].hovered) return [self adjust:Amount by:sign * 5];
    return _items[Knob].hovered && [self step:sign * (_mode ? 5. : .1)];
}

// Hosts own key routing in VST3. Handle only keys that we consume and
// leave transport/shortcuts alone. Ordinary Cocoa text editing still works
// when the host dispatches directly to the active field editor.
- (BOOL)key:(char16)key code:(int16)code modifiers:(int16)mods {
    if (!_edits.owner || (mods & (kCommandKey | kControlKey | kAlternateKey))) return NO;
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
        if (_focus == _number) [self focus:_items[Knob] keyboard:YES];
        NSControl* order[] = {_items[Switch], _items[Knob],      _items[Minus],   _items[Plus],
                              _items[Reset],  _items[Manual],    _items[Singing], _items[Speech],
                              _items[Root],   _items[Chromatic], _items[Major],   _items[Minor],
                              _items[Amount], _items[Theme]};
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
    if (part == Knob && code == KEY_HOME) {
        [self activate:Reset];
        return YES;
    }
    if (part == Amount && (code == KEY_HOME || code == KEY_END)) {
        _edits.strength(code == KEY_HOME ? 0. : 100.);
        return YES;
    }
    int direction = code == KEY_UP || code == KEY_RIGHT    ? 1
                    : code == KEY_DOWN || code == KEY_LEFT ? -1
                                                           : 0;
    if (!direction) return NO;
    if (part == Knob || part == Root || part == Amount) {
        const bool shift = mods & kShiftKey;
        if (part == Knob && !_mode)
            [self step:direction * (shift ? 1. : .01)];
        else
            [self adjust:part by:direction * (shift && part != Root ? 10 : 1)];
        return YES;
    }
    if ((part >= Manual && part <= Speech) || (part >= Chromatic && part <= Minor)) {
        const auto base = part >= Chromatic ? Chromatic : Manual;
        if (code == KEY_UP || code == KEY_DOWN) direction = -direction;
        Part next = Part(base + (part - base + direction + 3) % 3);
        [self focus:_items[next] keyboard:YES];
        [self activate:next];
        return YES;
    }
    return NO;
}
@end
