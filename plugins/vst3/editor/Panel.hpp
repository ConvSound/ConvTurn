// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#import <Cocoa/Cocoa.h>
#include "Editor.hpp"
#include "../ids.hpp"
#include "pluginterfaces/base/keycodes.h"

namespace ctplugin {
constexpr int width = 832, height = 568;
}

// The NSView belongs to the SDK EditorView while attached. Nothing in AppKit
// holds a controller reference after disconnect, including the field editor.
@interface ConvSoundTurnPanel : NSView <NSTextFieldDelegate>
- (instancetype)initWithController:(ctplugin::NativeController*)controller;
- (void)refresh;
- (void)disconnect;
- (BOOL)key:(Steinberg::char16)key code:(Steinberg::int16)code modifiers:(Steinberg::int16)modifiers;
- (BOOL)wheel:(float)distance;
- (void)leave;
- (Steinberg::Vst::ParamID)parameterAt:(NSPoint)point;
@end
