// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Local preview is silent. Capture mode also tests an in-memory processor
// connected through the SDK host interfaces. No audio device, no audio files.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include "ids.hpp"
#include "editor/Editor.hpp"
#include <convturn/Stream.hpp>
#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstplugview.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/connectionproxy.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <pthread.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

@interface CSCTPreviewWindow : NSWindow
@property(nonatomic, assign) Steinberg::IPlugView* client;
@end
@implementation CSCTPreviewWindow
- (void)sendEvent:(NSEvent*)event {
    using namespace Steinberg;
    // Native field editors handle composition, text input and IME directly.
    // Otherwise let the VST3 view consume the keys it handles.
    if (_client && event.type == NSEventTypeKeyDown &&
        ![self.firstResponder isKindOfClass:NSTextView.class]) {
        int16 mods = 0;
        if (event.modifierFlags & NSEventModifierFlagShift) mods |= kShiftKey;
        if (event.modifierFlags & NSEventModifierFlagOption) mods |= kAlternateKey;
        if (event.modifierFlags & NSEventModifierFlagCommand) mods |= kCommandKey;
        if (event.modifierFlags & NSEventModifierFlagControl) mods |= kControlKey;
        auto chars = event.charactersIgnoringModifiers;
        char16 c = chars.length ? [chars characterAtIndex:0] : 0;
        int16 code = 0;
        switch (c) {
        case NSTabCharacter:
        case NSBackTabCharacter:
            code = KEY_TAB;
            break;
        case NSCarriageReturnCharacter:
        case NSEnterCharacter:
            code = KEY_RETURN;
            break;
        case 27:
            code = KEY_ESCAPE;
            break;
        case ' ':
            code = KEY_SPACE;
            break;
        case NSUpArrowFunctionKey:
            code = KEY_UP;
            break;
        case NSDownArrowFunctionKey:
            code = KEY_DOWN;
            break;
        case NSLeftArrowFunctionKey:
            code = KEY_LEFT;
            break;
        case NSRightArrowFunctionKey:
            code = KEY_RIGHT;
            break;
        case NSDeleteCharacter:
        case NSBackspaceCharacter:
            code = KEY_BACK;
            break;
        case NSDeleteFunctionKey:
            code = KEY_DELETE;
            break;
        case NSEndFunctionKey:
            code = KEY_END;
            break;
        case NSHomeFunctionKey:
            code = KEY_HOME;
            break;
        }
        if (_client->onKeyDown(c, code, mods) == kResultTrue) return;
    }
    [super sendEvent:event];
}
- (void)resignKeyWindow {
    if (_client) _client->onFocus(false);
    [super resignKeyWindow];
}
@end

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace ctplugin;

void verify(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

bool closeEnough(double a, double b) {
    return std::abs(a - b) < 1.e-7;
}

// Check the order and identity of automation callbacks independently of the
// controller's local value. A host-originated update must never echo an edit.
class Handler final : public IComponentHandler, public IPlugFrame {
  public:
    DECLARE_FUNKNOWN_METHODS
    Handler() { FUNKNOWN_CTOR }
    tresult PLUGIN_API beginEdit(ParamID id) override {
        valid &= !editing;
        if (denyBegin) return kResultFalse;
        editing = true;
        lastId = id;
        changed = false;
        return kResultOk;
    }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override {
        valid &= editing && lastId == id && value >= 0. && value <= 1.;
        changed = true;
        if (denyPerform) return kResultFalse;
        lastValue = value;
        ++performs;
        if (id < count) {
            values[id] = value;
            pending[id] = true;
        } else
            valid = false;
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(ParamID id) override {
        valid &= editing && changed && lastId == id;
        editing = false;
        ++gestures;
        return kResultOk;
    }
    tresult PLUGIN_API restartComponent(int32) override { return kNotImplemented; }
    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* requested) override {
        ViewRect current{};
        if (!view || !requested || view->getSize(&current) != kResultTrue ||
            current.getWidth() != requested->getWidth() ||
            current.getHeight() != requested->getHeight())
            return kResultFalse;
        return view->onSize(requested);
    }

    Parameters values = defaults;
    bool denyBegin = false, denyPerform = false;
    std::array<bool, count> pending{};
    int gestures = 0, performs = 0;
    ParamID lastId = kNoParamId;
    ParamValue lastValue = 0;
    bool editing = false, changed = false, valid = true;
};
IMPLEMENT_REFCOUNT(Handler)
tresult PLUGIN_API Handler::queryInterface(const TUID iid, void** object) {
    QUERY_INTERFACE(iid, object, FUnknown::iid, IComponentHandler)
    QUERY_INTERFACE(iid, object, IComponentHandler::iid, IComponentHandler)
    QUERY_INTERFACE(iid, object, IPlugFrame::iid, IPlugFrame)
    *object = nullptr;
    return kNoInterface;
}

// Exercise the public VST3 view through its host. The plug-in can draw all
// controls in one layer without exposing any native child controls.
enum class Hit {
    dial,
    value,
    minus,
    plus,
    reset,
    manual,
    singing,
    speech,
    bypass,
    theme,
    keyPrev,
    keyNext,
    chromatic,
    major,
    minor,
    strength
};
NSPoint position(Hit part) {
    constexpr NSPoint centers[] = {
        {384, 240}, {130, 210}, {70, 316}, {138, 316}, {210, 316}, {672, 198}, {672, 258}, {672, 318},
        {736, 48},  {776, 528}, {60, 446}, {196, 446}, {284, 446}, {372, 446}, {472, 446}, {672, 446}};
    return centers[static_cast<int>(part)];
}
void mouse(NSView* root, NSEventType type, double deltaY = 0., int clicks = 1,
           NSEventModifierFlags flags = 0, Hit part = Hit::dial, double deltaX = 0.) {
    NSPoint p = position(part);
    p.x += deltaX;
    p.y -= deltaY;
    if (!root.flipped) p.y = NSHeight(root.bounds) - p.y;
    auto window = root.window;
    p = [root convertPoint:p toView:nil];
    if (type == NSEventTypeLeftMouseDown) {
        NSView* hit = [root hitTest:p];
        verify(hit && hit != root && [hit isDescendantOf:root], "editor hit test failed");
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
    if (type == NSEventTypeMouseMoved)
        [[root hitTest:p] mouseMoved:event];
    else
        [window sendEvent:event];
}
void click(NSView* root, Hit part, int clicks = 1) {
    // AppKit routes the second down to the first down's view.
    if (clicks == 2) click(root, part);
    mouse(root, NSEventTypeLeftMouseDown, 0, clicks, 0, part);
    mouse(root, NSEventTypeLeftMouseUp, 0, clicks, 0, part);
}
void waitForStrengthClick() {
    [NSRunLoop.currentRunLoop
        runUntilDate:[NSDate dateWithTimeIntervalSinceNow:NSEvent.doubleClickInterval + .10]];
}

void prepareCapture(NSView* root) {
#ifndef CT_APPKIT_EDITOR
    // In an invisible window, renderInContext can keep returning an older
    // asynchronous VSTGUI backing surface after draw() has finished. Use
    // synchronous layers only in the local capture harness, never in the
    // plug-in or in a normal interactive preview.
    for (NSView* view in root.subviews)
        for (CALayer* layer in view.layer.sublayers)
            if ((id)layer.delegate == view) layer.drawsAsynchronously = NO;
#endif
}

void settle(NSView* root) {
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.04]];
    [root layoutSubtreeIfNeeded];
    [root displayIfNeeded];
    [CATransaction flush];
}

NSBitmapImageRep* bitmap(NSView* root, NSInteger scale = 1) {
    NSSize size = root.bounds.size;
    NSBitmapImageRep* image =
        [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                pixelsWide:NSInteger(size.width) * scale
                                                pixelsHigh:NSInteger(size.height) * scale
                                             bitsPerSample:8
                                           samplesPerPixel:4
                                                  hasAlpha:YES
                                                  isPlanar:NO
                                            colorSpaceName:NSDeviceRGBColorSpace
                                               bytesPerRow:0
                                              bitsPerPixel:0];
    verify(image != nil, "allocate capture");
    return image;
}

void drawFrame(NSView* root, NSGraphicsContext* context, NSInteger scale = 1) {
    auto cg = context.CGContext;
    CGContextSaveGState(cg);
    CGContextScaleCTM(cg, scale, scale);
    [root.layer renderInContext:cg];
    CGContextRestoreGState(cg);
}

NSBitmapImageRep* snapshot(NSView* root, NSInteger scale = 1) {
    settle(root);
    auto image = bitmap(root, scale);
    auto context = [NSGraphicsContext graphicsContextWithBitmapImageRep:image];
    verify(context && root.layer, "bitmap context and layer");
    drawFrame(root, context, scale);
    image.size = root.bounds.size;
    return image;
}

// Sample solid regions only. Font metrics and antialiasing vary by device.
bool dark(NSBitmapImageRep* image) {
    auto background = [image colorAtX:20 y:20];
    verify(background.alphaComponent > .95, "empty editor capture");
    return background.greenComponent < .5;
}
bool lit(NSBitmapImageRep* image, int x, int y) {
    auto color = [image colorAtX:x y:y];
    return color.redComponent - color.greenComponent > .4;
}
bool active(NSBitmapImageRep* image) {
    for (int x = 500; x <= 650; ++x)
        if (lit(image, x, 48)) return true;
    return false;
}
bool modeShown(NSBitmapImageRep* image, int index) {
    for (int i = 0; i < 3; ++i)
        if (lit(image, 557, 198 + 60 * i) != (index == i)) return false;
    return true;
}
bool tuningShown(NSBitmapImageRep* image, int scale, int strength) {
    const bool night = dark(image);
    auto ink = [&](int x, int y) {
        const auto green = [image colorAtX:x y:y].greenComponent;
        return night ? green > .8 : green < .2;
    };
    const int segment[]{240, 344, 416};
    for (int i = 0; i < 3; ++i)
        if (ink(segment[i], 431) != (i == scale)) return false;
    // Test the thumb above the rail and outside its hover marker.
    const int x = int(std::round(560. + 224. * strength / 100.));
    return ink(x, 441) && !ink(x - 11, 441) && !ink(x + 11, 441);
}
bool dialShows(NSBitmapImageRep* image, double st, bool retune = false) {
    auto center = position(Hit::dial);
    double radians = (retune ? (st - 100.) * 1.35 : st * 38.) * std::numbers::pi / 180.;
    auto needle = [image colorAtX:NSInteger(center.x + 62. * std::sin(radians))
                                y:NSInteger(center.y - 62. * std::cos(radians))];
    auto face = [image colorAtX:NSInteger(center.x) y:NSInteger(center.y)];
    double contrast = needle.greenComponent - face.greenComponent;
    return dark(image) ? contrast < -.5 : contrast > .5;
}

void capture(NSView* root, NSString* directory, NSString* name, NSInteger scale) {
    // Keep captures independent of the desktop pointer over a transparent
    // test window. Move the view's hover state to the empty top margin.
    mouse(root, NSEventTypeMouseMoved, 224.);
    auto image = snapshot(root, scale);
    NSString* filename = [name stringByAppendingString:scale == 1 ? @".png" : @"@2x.png"];
    auto data = [image representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    verify([data writeToFile:[directory stringByAppendingPathComponent:filename] atomically:YES],
           std::string("write ") + filename.UTF8String);
    std::printf("%s %ld × %ld\n", filename.UTF8String, (long)image.pixelsWide, (long)image.pixelsHigh);
}

void inspect(NSView* root, IEditController& ctl, Handler& handler, NSString* directory) {
    auto verifyPitch = [&](double st) {
        auto image = snapshot(root);
        verify(closeEnough(ctl.normalizedParamToPlain(Pitch, ctl.getParamNormalized(Pitch)), st) &&
                   dialShows(image, st) && modeShown(image, 0),
               "manual dial out of sync");
    };
    auto automate = [&](ParamID parameter, double value) {
        int before = handler.gestures;
        verify(ctl.setParamNormalized(parameter, value) == kResultOk, "host parameter update");
        settle(root);
        verify(handler.valid && !handler.editing && handler.gestures == before,
               "automation echoed an edit");
    };
    auto edit = [&](Hit target, ParamID parameter, double expected) {
        int before = handler.gestures;
        click(root, target);
        settle(root);
        verify(handler.valid && !handler.editing && handler.gestures == before + 1 &&
                   handler.lastId == parameter && closeEnough(handler.lastValue, expected) &&
                   closeEnough(ctl.getParamNormalized(parameter), expected),
               "incorrect edit or gesture");
    };

    capture(root, directory, @"manual", 1);
    verifyPitch(0);
    capture(root, directory, @"manual", 2);
    automate(Pitch, ctl.plainParamToNormalized(Pitch, 1.));
    verifyPitch(1.);
    capture(root, directory, @"pitch", 2);
    capture(root, directory, @"pitch", 1);
    int previous = handler.gestures;
    click(root, Hit::theme);
    verify(dark(snapshot(root)), "switch to dark appearance");
    capture(root, directory, @"dark", 1);
    capture(root, directory, @"dark", 2);
    click(root, Hit::theme);
    verify(!dark(snapshot(root)) && handler.gestures == previous, "reverse appearance");
    edit(Hit::minus, Pitch, .5);
    edit(Hit::plus, Pitch, ctl.plainParamToNormalized(Pitch, 1.));
    verifyPitch(1.);
    edit(Hit::singing, Auto, .5);
    verify(modeShown(snapshot(root), 1), "singing not selected");
    capture(root, directory, @"singing", 2);
    capture(root, directory, @"singing", 1);
    edit(Hit::speech, Auto, 1.);
    verify(modeShown(snapshot(root), 2), "speech not selected");
    capture(root, directory, @"speech", 2);
    automate(SpeechRetune, .625);
    automate(Tonic, 10. / 11.);
    automate(NoteScale, 1.);
    automate(Strength, .70);
    verify(dialShows(snapshot(root), 125., true) && tuningShown(snapshot(root), 2, 70),
           "speech automation needle, scale or strength");
    capture(root, directory, @"speech-minor", 1);
    click(root, Hit::theme);
    capture(root, directory, @"speech-dark", 1);
    capture(root, directory, @"speech-dark", 2);
    click(root, Hit::theme);
    for (auto id : {SpeechRetune, Tonic, NoteScale, Strength})
        automate(id, defaults[id]);
    edit(Hit::bypass, Bypass, 1.);
    capture(root, directory, @"bypassed", 2);
    edit(Hit::bypass, Bypass, 0.);
    edit(Hit::manual, Auto, 0.);
    verifyPitch(1.);
    automate(Auto, .5);
    verify(modeShown(snapshot(root), 1), "host did not switch editor to singing");
    automate(Auto, 0.);
    verifyPitch(1.);
}

#ifdef CT_APPKIT_EDITOR
#include "editor/AppKitChecks.inc"
#endif
#include "editor/InteractionChecks.inc"
#include "editor/AudioChecks.inc"
#include "editor/StateChecks.inc"
#include "editor/LifecycleChecks.inc"
#include "editor/ConcurrentChecks.inc"

void preview(NSWindow* window, bool testing = false) {
    NSMenu* menu = [NSMenu new];
    NSMenuItem* app = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    app.submenu = [NSMenu new];
    [app.submenu addItemWithTitle:@"Close Preview" action:@selector(performClose:) keyEquivalent:@"w"];
    [app.submenu addItemWithTitle:@"Quit Preview" action:@selector(performClose:) keyEquivalent:@"q"];
#ifdef CT_APPKIT_EDITOR
    NSMenuItem* edit = [menu addItemWithTitle:@"Edit" action:nil keyEquivalent:@""];
    edit.submenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [edit.submenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit.submenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit.submenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit.submenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
#endif
    NSApp.mainMenu = menu;
    __block bool completed = false;
    __block bool entered = false;
    id observer = [NSNotificationCenter.defaultCenter
        addObserverForName:NSWindowWillCloseNotification
                    object:window
                     queue:nil
                usingBlock:^(NSNotification*) {
                  [NSApp stop:nil];
                  // Wake nextEventMatchingMask when a close originated in a
                  // dispatched block rather than in an AppKit event.
                  [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                                      location:NSZeroPoint
                                                 modifierFlags:0
                                                     timestamp:0
                                                  windowNumber:0
                                                       context:nil
                                                       subtype:0
                                                         data1:0
                                                         data2:0]
                           atStart:YES];
                }];
    if (testing) {
        dispatch_async(dispatch_get_main_queue(), ^{
          entered = true;
          @try {
              // finishLaunching can order a previously opened test
              // window out. Re-order this alpha-zero window off focus.
              [window orderBack:nil];
              bool initial = dark(snapshot(window.contentView));
              click(window.contentView, Hit::theme);
              bool first = dark(snapshot(window.contentView));
              click(window.contentView, Hit::theme);
              bool second = dark(snapshot(window.contentView));
              std::printf("preview visible=%d initial=%d first=%d second=%d\n", window.visible,
                          initial, first, second);
              completed = !initial && first && !second;
          } @finally {
              [window performClose:nil];
          }
        });
    } else {
        [window center];
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
    [NSApp run];
    [NSNotificationCenter.defaultCenter removeObserver:observer];
    if (testing) {
        verify(entered, "preview loop exited before delivery");
        verify(completed, "preview run loop");
        std::puts("previewAppKitRunLoop=pass close=pass");
    }
}

void show(const VST3::Hosting::Module::Ptr& module, HostApplication* host, IEditController& ctl,
          Handler& handler, NSString* directory, bool reopen) {
    auto view = owned(ctl.createView(ViewType::kEditor));
    ViewRect rect{};
    verify(view && view->getSize(&rect) == kResultOk && rect.getWidth() > 0 && rect.getHeight() > 0,
           "create editor and query size");
    verify(view->isPlatformTypeSupported(kPlatformTypeNSView) == kResultTrue, "NSView unsupported");
    auto window = [[CSCTPreviewWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, rect.getWidth(), rect.getHeight())
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.releasedWhenClosed = NO;
    window.title = @"ConvTurn RT   /   Silent preview";
    NSView* root = window.contentView;
    root.wantsLayer = YES;
    verify(view->setFrame(&handler) == kResultOk, "set editor frame");
    verify(view->attached((__bridge void*)root, kPlatformTypeNSView) == kResultOk, "attach editor");
    window.client = view;
    if (directory) {
        // NSWindow discards mouse events before ordering, even with a
        // valid content view. Keep the test window transparent and inactive.
        window.alphaValue = 0;
        [window orderBack:nil];
        prepareCapture(root);
    }
    try {
        settle(root);
        if (!directory)
            preview(window);
        else if (!reopen) {
#ifdef CT_APPKIT_EDITOR
            testAccessibility(root, ctl, handler);
#endif
            inspect(root, ctl, handler, directory);
            testPointer(root, *view, ctl, handler, directory);
            testConnected(root, module, host, ctl, handler, directory);
            testLifetime(root, ctl, handler, module, host);
            testConcurrent(root, module, host, ctl, handler);
            // The host can close a window before the mouse-up arrives.
            mouse(root, NSEventTypeLeftMouseDown);
            mouse(root, NSEventTypeLeftMouseDragged, 12.);
            verify(handler.editing, "no pending drag on close");
        } else {
            auto image = snapshot(root);
            verify(modeShown(image, 2) && dialShows(image, 125., true) && tuningShown(image, 2, 58),
                   "new editor did not restore host state");
#ifdef CT_APPKIT_EDITOR
            verify(accessibleState(root, -1.25, 2, false, 125) &&
                       [control(root, @"ct.key").accessibilityValueDescription isEqualToString:@"Bb"] &&
                       [control(root, @"ct.minor").accessibilityValue boolValue] &&
                       [control(root, @"ct.strength").accessibilityValue intValue] == 58,
                   "new editor accessibility state");
#endif
            verify(ctl.setParamNormalized(Auto, .5) == kResultOk && dialShows(snapshot(root), 16., true),
                   "new editor lost the inactive retune");
            verify(ctl.setParamNormalized(Auto, 0.) == kResultOk && dialShows(snapshot(root), -1.25),
                   "new editor lost manual pitch");
            preview(window, true);
        }
    } catch (...) {
        window.client = nullptr;
        view->removed();
        view->setFrame(nullptr);
        throw;
    }
    window.client = nullptr;
    verify(view->removed() == kResultOk && root.subviews.count == 0, "detach editor");
    if (directory && !reopen) {
        verify(!handler.editing && handler.valid, "closing left an unbalanced gesture");
        std::puts("closedDuringDrag=balanced");
    }
    view->setFrame(nullptr);
    if (directory && !reopen) [window close];
}

void run(const VST3::Hosting::Module::Ptr& module, NSString* directory) {
    const auto& factory = module->getFactory();
    auto host = owned(new HostApplication);
    factory.setHostContext(host);
    auto ctl = factory.createInstance<IEditController>(VST3::UID::fromTUID(controllerId));
    verify(ctl && ctl->initialize(host) == kResultOk, "initialize controller");
    auto handler = owned(new Handler);
    verify(ctl->setComponentHandler(handler) == kResultOk, "install component handler");
    try {
        @autoreleasepool {
            show(module, host, *ctl, *handler, directory, false);
        }
        if (directory) {
            int before = handler->gestures;
            const Parameters settings{
                ctl->plainParamToNormalized(Pitch, -1.25), 1., 0., .08, .625, 10. / 11., 1., .58};
            for (ParamID id = 0; id < count; ++id)
                verify(ctl->setParamNormalized(id, settings[id]) == kResultOk,
                       "host update while detached");
            @autoreleasepool {
                show(module, host, *ctl, *handler, directory, true);
            }
            verify(handler->valid && !handler->editing && handler->gestures == before, "edit on reopen");
        }
    } catch (...) {
        ctl->setComponentHandler(nullptr);
        ctl->terminate();
        throw;
    }
    ctl->setComponentHandler(nullptr);
    verify(ctl->terminate() == kResultOk, "terminate controller");
    if (directory)
        std::printf("editor=pass gestures=%d automation=pass reopen=pass\n", handler->gestures);
}
} // namespace

int main(int argc, char** argv) try {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    @autoreleasepool {
        if (argc == 4 &&
            (std::string(argv[2]) == "--read-state" || std::string(argv[2]) == "--write-state")) {
            std::string error;
            auto path = std::filesystem::canonical(argv[1]).string();
            auto module = VST3::Hosting::Module::create(path, error);
            verify(bool(module), error);
            std::printf("bundle=%s\n", path.c_str());
            stateCheck(module, std::string(argv[2]) == "--write-state", argv[3]);
            return 0;
        }
        verify(argc >= 1 && argc <= 3,
               "ConvTurn Preview [path/to/ConvTurnRT.vst3 | --local] [capture-directory]");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:argc == 3 ? NSApplicationActivationPolicyAccessory
                                             : NSApplicationActivationPolicyRegular];
        NSString* directory = nil;
        if (argc == 3) {
            [NSApp finishLaunching];
            std::filesystem::create_directories(argv[2]);
            directory = [NSString stringWithUTF8String:argv[2]];
            verify(directory != nil, "invalid capture directory");
        }
        std::string error;
        auto base =
            std::filesystem::path(NSBundle.mainBundle.bundlePath.fileSystemRepresentation).parent_path();
        auto bundle =
            (argc == 1 || std::string(argv[1]) == "--local" || std::string(argv[1]).starts_with("-psn_"))
                ? base / "VST3" / CT_CONFIGURATION / "ConvTurnRT.vst3"
                : std::filesystem::path(argv[1]);
        if (argc == 1 && !std::filesystem::exists(bundle)) {
            auto alert = [NSAlert new];
            alert.messageText = @"ConvTurnRT.vst3 could not be found";
            alert.informativeText =
                @"Open this preview from its original build directory, beside the VST3 folder.";
            [alert runModal];
            return 1;
        }
        auto module = VST3::Hosting::Module::create(std::filesystem::canonical(bundle).string(), error);
        verify(bool(module), error);
        std::printf("bundle=%s\n", std::filesystem::canonical(bundle).c_str());
        @autoreleasepool {
            run(module, directory);
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ct_editor_host: %s\n", e.what());
    return 1;
}
