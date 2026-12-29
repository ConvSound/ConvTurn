// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Verify host-owned hierarchy, lifetime and isolation. This runs with a
// first editor still attached and never creates an extra frontmost window.
void testLifetime(NSView* root, IEditController& ctl, Handler& handler,
                  const VST3::Hosting::Module::Ptr& module, HostApplication* host) {
    verify(ctl.createView("other") == nullptr && ctl.createView(nullptr) == nullptr,
           "unsupported view type");
    FUnknownPtr<IEditController2> extended(&ctl);
    verify(extended && extended->setKnobMode(kLinearMode) == kResultTrue &&
               extended->setKnobMode(kCircularMode) == kResultFalse,
           "knob mode declaration");
    auto other = module->getFactory().createInstance<IEditController>(VST3::UID::fromTUID(controllerId));
    verify(other && other->initialize(host) == kResultTrue, "second controller");
    auto otherHandler = owned(new Handler);
    verify(other->setComponentHandler(otherHandler) == kResultTrue, "second handler");
    auto isolated = owned(other->createView(ViewType::kEditor));
    auto second = owned(ctl.createView(ViewType::kEditor));
    ViewRect size{};
    verify(second && isolated && second->getSize(&size) == kResultTrue && size.getWidth() == 832 &&
               size.getHeight() == 568 && second->canResize() == kResultFalse,
           "fixed size");
#ifndef CT_APPKIT_EDITOR
    // Windows hosts can supply display scale before the frame is available.
    FUnknownPtr<IPlugViewContentScaleSupport> dpi(second);
    verify(dpi && dpi->setContentScaleFactor(0.f) != kResultTrue &&
               dpi->setContentScaleFactor(1.25f) == kResultTrue &&
               second->getSize(&size) == kResultTrue && size.getWidth() == 1040 &&
               size.getHeight() == 710 && dpi->setContentScaleFactor(1.f) == kResultTrue &&
               second->getSize(&size) == kResultTrue && size.getWidth() == 832 &&
               size.getHeight() == 568,
           "editor scale before attachment");
#endif
    ViewRect odd{23, 51, 900, 600};
    verify(second->onSize(&odd) == kResultFalse && second->checkSizeConstraint(&odd) == kResultTrue &&
               odd.getWidth() == size.getWidth() && odd.getHeight() == size.getHeight() &&
               odd.left == 23 && odd.top == 51 && second->onSize(&odd) == kResultTrue,
           "size constraint");
    verify(second->isPlatformTypeSupported(kPlatformTypeHWND) == kResultFalse &&
               second->attached(nullptr, kPlatformTypeNSView) != kResultTrue,
           "reject foreign platform/null");
    auto offscreen = [](NSRect rect) {
        auto window = [[NSWindow alloc] initWithContentRect:rect
                                                 styleMask:NSWindowStyleMaskBorderless
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
        window.releasedWhenClosed = NO;
        window.contentView.wantsLayer = YES;
        window.alphaValue = 0;
        [window orderBack:nil];
        return window;
    };
    auto siblingWindow = offscreen(root.bounds);
    auto otherWindow = offscreen(root.bounds);
    NSView* extra = siblingWindow.contentView;
    NSView* parallel = otherWindow.contentView;
    verify(second->setFrame(&handler) == kResultTrue &&
               isolated->setFrame(otherHandler) == kResultTrue, "install sibling frames");
    NSView* sentinel = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 4, 4)];
    [extra addSubview:sentinel];
    verify(isolated->attached((__bridge void*)parallel, kPlatformTypeNSView) == kResultTrue &&
               second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultTrue &&
               second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultFalse,
           "exclusive attachment");
    prepareCapture(extra);
    prepareCapture(parallel);
    int before = handler.gestures;
    click(extra, Hit::plus);
    verify(dialShows(snapshot(root), 1.) && dialShows(snapshot(parallel), 0.) &&
               handler.gestures == before + 1 && otherHandler->gestures == 0,
           "view sync or instance isolation");
    click(root, Hit::theme);
    verify(dark(snapshot(extra)) && !dark(snapshot(parallel)), "appearance isolation");
    click(parallel, Hit::singing);
    verify(modeShown(snapshot(root), 0) && modeShown(snapshot(parallel), 1) &&
               otherHandler->gestures == 1 && otherHandler->valid,
           "mode isolation");

#ifdef CT_APPKIT_EDITOR
    auto held = control(extra, @"ct.plus");
    verify(accessibleState(root, 1., 0, false) && accessibleState(parallel, 0., 1, false) &&
               [control(extra, @"ct.theme").accessibilityValue boolValue] &&
               ![control(parallel, @"ct.theme").accessibilityValue boolValue],
           "accessibility state shared between instances");
#endif
    verify(second->removed() == kResultTrue && extra.subviews.count == 1 &&
               sentinel.superview == extra && handler.gestures == before + 1,
           "dangling edit or changed owner");
#ifdef CT_APPKIT_EDITOR
    verify(![held accessibilityPerformPress] && handler.gestures == before + 1,
           "detached native control remained active");
#endif
    for (int n = 0; n < 32; ++n) {
        @autoreleasepool {
            verify(ctl.setParamNormalized(Pitch, (n % 7) / 6.) == kResultTrue,
                   "automate while detached");
            verify(second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultTrue,
                   "reattach editor");
            prepareCapture(extra);
            auto image = snapshot(extra);
            verify(dark(image) && dialShows(image, ctl.normalizedParamToPlain(Pitch, (n % 7) / 6.)),
                   "reattach theme and pitch");
#ifdef CT_APPKIT_EDITOR
            verify([control(extra, @"ct.theme").accessibilityValue boolValue] &&
                       accessibleState(extra, ctl.normalizedParamToPlain(Pitch, (n % 7) / 6.), 0, false),
                   "reattach accessibility state");
#endif
            verify(second->removed() == kResultTrue && extra.subviews.count == 1, "detach");
        }
    }
    click(root, Hit::theme);
    verify(!dark(snapshot(root)) && ctl.setParamNormalized(Pitch, .5) == kResultTrue &&
               handler.gestures == before + 1,
           "theme/attach created gesture");
    verify(isolated->removed() == kResultTrue && parallel.subviews.count == 0, "remove isolated editor");
    second->setFrame(nullptr);
    isolated->setFrame(nullptr);
    [siblingWindow close];
    [otherWindow close];
    isolated = nullptr;
    other->setComponentHandler(nullptr);
    verify(other->terminate() == kResultTrue, "terminate second controller");
    std::puts("size=832x568 fixed=pass badAttach=reject twoViews=sync twoInstances=isolated reattach=32 "
              "parentHierarchy=preserved");
}
