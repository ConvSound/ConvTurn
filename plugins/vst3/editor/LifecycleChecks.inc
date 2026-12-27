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
               size.getHeight() == 448 && second->canResize() == kResultFalse,
           "fixed size");
    ViewRect odd{23, 51, 900, 600};
    verify(second->onSize(&odd) == kResultFalse && second->checkSizeConstraint(&odd) == kResultTrue &&
               odd.getWidth() == size.getWidth() && odd.getHeight() == size.getHeight() &&
               odd.left == 23 && odd.top == 51 && second->onSize(&odd) == kResultTrue,
           "size constraint");
    verify(second->isPlatformTypeSupported(kPlatformTypeHWND) == kResultFalse &&
               second->attached(nullptr, kPlatformTypeNSView) != kResultTrue,
           "reject foreign platform/null");
    NSView* extra = [[NSView alloc] initWithFrame:root.bounds];
    NSView* parallel = [[NSView alloc] initWithFrame:root.bounds];
    NSView* sentinel = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 4, 4)];
    [extra addSubview:sentinel];
    verify(isolated->attached((__bridge void*)parallel, kPlatformTypeNSView) == kResultTrue &&
               second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultTrue &&
               second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultFalse,
           "exclusive attachment");
    int before = handler.gestures;
    verify([control(extra, @"ct.plus") accessibilityPerformPress], "sibling pitch");
    verify(closeEnough([control(root, @"ct.pitch").accessibilityValue doubleValue], 1.) &&
               closeEnough([control(parallel, @"ct.pitch").accessibilityValue doubleValue], 0.) &&
               handler.gestures == before + 1 && otherHandler->gestures == 0,
           "view sync or instance isolation");
    verify([control(root, @"ct.theme") accessibilityPerformPress] &&
               [control(extra, @"ct.theme").accessibilityValue boolValue] &&
               ![control(parallel, @"ct.theme").accessibilityValue boolValue],
           "appearance isolation");
    verify([control(parallel, @"ct.singing") accessibilityPerformPress] &&
               control(root, @"ct.pitch").enabled && !control(parallel, @"ct.pitch").enabled &&
               otherHandler->gestures == 1 && otherHandler->valid,
           "mode isolation");

    auto held = control(extra, @"ct.plus");
    verify(second->removed() == kResultTrue && extra.subviews.count == 1 &&
               sentinel.superview == extra && ![held accessibilityPerformPress] &&
               handler.gestures == before + 1,
           "dangling edit or changed owner");
    for (int n = 0; n < 32; ++n) {
        @autoreleasepool {
            verify(ctl.setParamNormalized(Pitch, (n % 7) / 6.) == kResultTrue,
                   "automate while detached");
            verify(second->attached((__bridge void*)extra, kPlatformTypeNSView) == kResultTrue &&
                       [control(extra, @"ct.theme").accessibilityValue boolValue],
                   "reattach theme");
            verify(closeEnough([control(extra, @"ct.pitch").accessibilityValue doubleValue],
                               ctl.normalizedParamToPlain(Pitch, (n % 7) / 6.)),
                   "reattach last pitch");
            verify(second->removed() == kResultTrue && extra.subviews.count == 1, "detach");
        }
    }
    verify([control(root, @"ct.theme") accessibilityPerformPress] &&
               ctl.setParamNormalized(Pitch, .5) == kResultTrue && handler.gestures == before + 1,
           "theme/attach created gesture");
    verify(isolated->removed() == kResultTrue && parallel.subviews.count == 0, "remove isolated editor");
    isolated = nullptr;
    other->setComponentHandler(nullptr);
    verify(other->terminate() == kResultTrue, "terminate second controller");
    std::puts("size=832x448 fixed=pass badAttach=reject twoViews=sync twoInstances=isolated reattach=32 "
              "detachedControls=inert");
}
