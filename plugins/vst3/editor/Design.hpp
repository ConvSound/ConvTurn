// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#include <algorithm>
#include <cmath>
#include "Controls.hpp"

namespace design {
// All sizes are macOS logical points.
inline NSColor* srgb(unsigned rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.
                               green:((rgb >> 8) & 255) / 255.
                                blue:(rgb & 255) / 255.
                               alpha:1.];
}
struct Palette {
    NSColor *bg, *ink, *note, *rule, *signal;
    explicit Palette(bool dark)
        : bg(srgb(dark ? 0x121314 : 0xf6f6f2)), ink(srgb(dark ? 0xf6f6f2 : 0x121314)),
          note(srgb(dark ? 0xb9bbb7 : 0x565954)), rule(srgb(dark ? 0x565954 : 0xb9bbb7)),
          signal(srgb(0xf44120)) {}
};

inline NSFont* font(CGFloat size, int weight = 400, bool numbers = false) {
    NSString* name = weight >= 600   ? @"HelveticaNeue-Bold"
                     : weight >= 500 ? @"HelveticaNeue-Medium"
                                     : @"HelveticaNeue";
    NSFont* base = [NSFont fontWithName:name size:size] ?: [NSFont systemFontOfSize:size];
    if (!numbers) return base;
    auto desc = [base.fontDescriptor fontDescriptorByAddingAttributes:@{
        NSFontFeatureSettingsAttribute : @[
            @{
                NSFontFeatureTypeIdentifierKey : @(kNumberSpacingType),
                NSFontFeatureSelectorIdentifierKey : @(kMonospacedNumbersSelector)
            },
            @{
                NSFontFeatureTypeIdentifierKey : @(kNumberCaseType),
                NSFontFeatureSelectorIdentifierKey : @(kUpperCaseNumbersSelector)
            }
        ]
    }];
    return [NSFont fontWithDescriptor:desc size:size] ?: base;
}

// Text anchors use cap height. This keeps the numerals and their units on
// one baseline even when their type sizes differ.
inline CGFloat label(NSString* string, CGFloat x, CGFloat baseline, NSFont* face, NSColor* ink,
                     CGFloat align = 0., CGFloat tracking = 0.) {
    NSDictionary* attrs = @{
        NSFontAttributeName : face,
        NSForegroundColorAttributeName : ink,
        NSKernAttributeName : @(tracking)
    };
    CGFloat width = [string sizeWithAttributes:attrs].width;
    CGFloat ascent = std::ceil(face.ascender);
    [string drawAtPoint:NSMakePoint(std::round(x - align * width), baseline - ascent)
         withAttributes:attrs];
    return width;
}
inline void rect(NSRect area, NSColor* color) {
    [color setFill];
    NSRectFillUsingOperation(area, NSCompositingOperationSourceOver);
}
inline void outline(NSRect area, NSColor* color, CGFloat width = 1) {
    [color setStroke];
    auto path = [NSBezierPath bezierPathWithRect:NSInsetRect(area, width / 2, width / 2)];
    path.lineWidth = width;
    [path stroke];
}
inline void line(NSPoint start, NSPoint end, NSColor* color, CGFloat width = 1.) {
    [color setStroke];
    auto path = [NSBezierPath bezierPath];
    path.lineWidth = width;
    [path moveToPoint:start];
    [path lineToPoint:end];
    [path stroke];
}
inline void circle(CGFloat x, CGFloat y, CGFloat radius, NSColor* color, CGFloat stroke = 0.) {
    auto path = [NSBezierPath
        bezierPathWithOvalInRect:NSMakeRect(x - radius, y - radius, 2 * radius, 2 * radius)];
    if (stroke > 0.) {
        [color setStroke];
        path.lineWidth = stroke;
        [path stroke];
    } else {
        [color setFill];
        [path fill];
    }
}
inline void light(CGFloat x, CGFloat y, bool active, const Palette& p) {
    if (active)
        circle(x, y, 4, p.signal);
    else
        circle(x, y, 3.5, p.note, 1.);
}
inline NSString* pitchString(double st) {
    if (std::abs(st) < .005) return @"0.00";
    return [NSString stringWithFormat:@"%@%.2f", st < 0 ? @"−" : @"+", std::abs(st)];
}

inline void dial(NSPoint c, double value, bool retune, bool hover, const Palette& p) {
    auto position = [&](double v, double radius) {
        const double angle = ctplugin::dialAngle(retune, v);
        return NSMakePoint(c.x + radius * std::sin(angle), c.y - radius * std::cos(angle));
    };
    ctplugin::dialTicks(retune, [&](double v, bool major, bool half) {
        const CGFloat length = major ? 14 : half ? 9 : 5;
        line(position(v, 92), position(v, 92 + length), major ? p.ink : p.note, major ? 2 : 1);
        if (!major) return;
        auto pt = position(v, 121);
        NSString* sign = retune || !v ? @"" : v < 0 ? @"−" : @"+";
        auto numeral = [NSString stringWithFormat:@"%@%d", sign, std::abs(int(v))];
        label(numeral, pt.x, round(pt.y) + 5, font(14, !v ? 700 : 500, true), p.ink, .5);
    });
    circle(c.x, c.y, 82, p.ink);
    if (hover) circle(c.x, c.y, 86, p.note, 1.);
    line(position(value, 44), position(value, 82), p.bg, 3.);
}
} // namespace design
