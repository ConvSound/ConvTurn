// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Local preview is silent. Capture mode also tests an in-memory processor
// connected through the SDK host interfaces. No audio device, no audio files.
#import <Cocoa/Cocoa.h>

#include "ids.hpp"
#include <convturn/Engine.hpp>
#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/gui/iplugview.h"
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
    // The host keeps command shortcuts. An active Cocoa field editor gets
    // text input and IME events directly.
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
    Handler(){FUNKNOWN_CTOR} tresult PLUGIN_API beginEdit(ParamID id) override {
        valid &= !editing;
        editing = true;
        lastId = id;
        changed = false;
        return kResultOk;
    }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override {
        valid &= editing && lastId == id && value >= 0. && value <= 1.;
        changed = true;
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
    tresult PLUGIN_API resizeView(IPlugView*, ViewRect*) override { return kResultFalse; }

    std::array<double, count> values{.5, 0., 0.};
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

// Let any queued controller-to-view updates run, including AppKit layout.
void settle(NSView* root) {
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.04]];
    [root layoutSubtreeIfNeeded];
}

void capture(NSView* root, NSString* directory, NSString* name, NSInteger scale) {
    settle(root);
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
    image.size = size;
    auto context = [NSGraphicsContext graphicsContextWithBitmapImageRep:image];
    verify(context != nil, "bitmap context");
    [root displayRectIgnoringOpacity:root.bounds inContext:context];
    NSString* filename = [name stringByAppendingString:scale == 1 ? @".png" : @"@2x.png"];
    auto data = [image representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    verify([data writeToFile:[directory stringByAppendingPathComponent:filename] atomically:YES],
           std::string("write ") + filename.UTF8String);
    std::printf("%s %ld × %ld\n", filename.UTF8String, (long)image.pixelsWide, (long)image.pixelsHigh);
}

void inspect(NSView* root, IEditController& ctl, Handler& handler, NSString* directory) {
    auto pitch = control(root, @"ct.pitch");
    auto verifyPitch = [&](double st) {
        settle(root);
        id readout = pitch.accessibilityValue;
        verify([readout isKindOfClass:NSNumber.class] && closeEnough([readout doubleValue], st),
               "pitch readout out of sync");
        auto field = (NSTextField*)control(root, @"ct.value");
        verify(!field.currentEditor, "unrequested numeric edit on attach/automation");
        auto string = [field.stringValue stringByReplacingOccurrencesOfString:@"−" withString:@"-"];
        verify(std::abs(string.doubleValue - st) < .00501, "visible numeric readout out of sync");
    };
    auto automate = [&](ParamID parameter, double value) {
        int before = handler.gestures;
        verify(ctl.setParamNormalized(parameter, value) == kResultOk, "host parameter update");
        settle(root);
        verify(handler.valid && !handler.editing && handler.gestures == before,
               "automation echoed an edit");
    };
    auto edit = [&](NSString* name, ParamID parameter, double expected) {
        auto item = control(root, name);
        int before = handler.gestures;
        BOOL acted = parameter == Pitch && item == pitch ? [item accessibilityPerformIncrement]
                                                         : [item accessibilityPerformPress];
        settle(root);
        verify(acted && handler.valid && !handler.editing && handler.gestures == before + 1 &&
                   handler.lastId == parameter && closeEnough(handler.lastValue, expected) &&
                   closeEnough(ctl.getParamNormalized(parameter), expected),
               std::string("incorrect edit or gesture for ") + name.UTF8String);
    };

    verifyPitch(0);
    verify(pitch.enabled, "manual pitch disabled");
    capture(root, directory, @"manual", 1);
    capture(root, directory, @"manual", 2);
    automate(Pitch, ctl.plainParamToNormalized(Pitch, 1.));
    verifyPitch(1.);
    capture(root, directory, @"pitch", 2);
    capture(root, directory, @"pitch", 1);
    int previous = handler.gestures;
    verify([control(root, @"ct.theme") accessibilityPerformPress], "reverse appearance");
    capture(root, directory, @"dark", 1);
    capture(root, directory, @"dark", 2);
    verify([control(root, @"ct.theme") accessibilityPerformPress] && handler.gestures == previous,
           "appearance changed host state");
    edit(@"ct.minus", Pitch, .5);
    edit(@"ct.plus", Pitch, ctl.plainParamToNormalized(Pitch, 1.));
    edit(@"ct.pitch", Pitch, ctl.plainParamToNormalized(Pitch, 1.01));
    verifyPitch(1.01);
    edit(@"ct.singing", Auto, .5);
    verify(!pitch.enabled, "singing should disable pitch");
    capture(root, directory, @"singing", 2);
    capture(root, directory, @"singing", 1);
    edit(@"ct.speech", Auto, 1.);
    verify(!pitch.enabled, "speech should disable pitch");
    capture(root, directory, @"speech", 2);
    edit(@"ct.bypass", Bypass, 1.);
    capture(root, directory, @"bypassed", 2);
    edit(@"ct.bypass", Bypass, 0.);
    edit(@"ct.manual", Auto, 0.);
    verify(pitch.enabled, "manual should restore pitch");
    verifyPitch(1.01);
    automate(Auto, .5);
    verify(!pitch.enabled, "host did not switch editor to singing");
    automate(Auto, 0.);
    verify(pitch.enabled, "host did not switch editor to manual");
}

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
    NSMenuItem* edit = [menu addItemWithTitle:@"Edit" action:nil keyEquivalent:@""];
    edit.submenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [edit.submenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit.submenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit.submenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit.submenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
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
              auto theme = control(window.contentView, @"ct.theme");
              bool initial = [theme.accessibilityValue boolValue];
              click(window.contentView, @"ct.theme");
              completed = [theme.accessibilityValue boolValue];
              click(window.contentView, @"ct.theme");
              std::printf("preview visible=%d initial=%d first=%d second=%d\n", window.visible, initial,
                          completed, [theme.accessibilityValue boolValue]);
              completed &= ![theme.accessibilityValue boolValue];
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
    verify(view->setFrame(&handler) == kResultOk, "set editor frame");
    verify(view->attached((__bridge void*)root, kPlatformTypeNSView) == kResultOk, "attach editor");
    window.client = view;
    if (directory) {
        // NSWindow discards mouse events before ordering, even with a
        // valid content view. Keep the test window transparent and inactive.
        window.alphaValue = 0;
        [window orderBack:nil];
    }
    try {
        settle(root);
        if (!directory)
            preview(window);
        else if (!reopen) {
            inspect(root, ctl, handler, directory);
            testPointer(root, *view, ctl, handler, directory);
            testConnected(root, module, host, ctl, handler, directory);
            testLifetime(root, ctl, handler, module, host);
            testConcurrent(root, module, host, ctl, handler);
            // The host can close a window before the mouse-up arrives.
            auto pitch = control(root, @"ct.pitch");
            mouse(pitch, NSEventTypeLeftMouseDown);
            mouse(pitch, NSEventTypeLeftMouseDragged, 12.);
            verify(handler.editing, "no pending drag on close");
        } else {
            auto pitch = control(root, @"ct.pitch");
            verify(pitch.enabled && closeEnough([pitch.accessibilityValue doubleValue], -1.25),
                   "new editor did not restore host state");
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
            verify(ctl->setParamNormalized(Pitch, ctl->plainParamToNormalized(Pitch, -1.25)) ==
                       kResultOk,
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
