// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#include <algorithm>
#include <cmath>
#include <numbers>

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

constexpr double radiansPerSt = 38. * std::numbers::pi / 180.;
inline void dial(NSPoint c, double st, bool enabled, bool hover, const Palette& p) {
    auto position = [&](double value, double radius) {
        const double angle = value * radiansPerSt;
        return NSMakePoint(c.x + radius * std::sin(angle), c.y - radius * std::cos(angle));
    };
    // The ratio range is asymmetric in semitones. Zero is vertical and each
    // whole step subtends exactly 38 degrees, including at both endpoints.
    const double low = 12. * std::log2(.8), high = 12. * std::log2(1.2);
    for (int i = -38; i <= 31; ++i) {
        bool major = i % 10 == 0, half = i % 5 == 0;
        const double v = i / 10.;
        const CGFloat length = major ? 14 : half ? 9 : 5;
        auto color = enabled ? (major ? p.ink : p.note) : p.rule;
        line(position(v, 92), position(v, 92 + length), color, major ? 2 : 1);
        if (major) {
            auto pt = position(v, 121);
            NSString* numeral =
                i == 0 ? @"0"
                       : [NSString stringWithFormat:@"%@%d", i < 0 ? @"−" : @"+", std::abs(i / 10)];
            label(numeral, pt.x, round(pt.y) + 5, font(14, i == 0 ? 700 : 500, true),
                  enabled ? p.ink : p.note, .5);
        }
    }
    for (double v : {low, high})
        line(position(v, 92), position(v, 101), enabled ? p.ink : p.rule, 1.25);
    circle(c.x, c.y, 82, enabled ? p.ink : p.rule);
    if (enabled && hover) circle(c.x, c.y, 86, p.note, 1.);
    line(position(st, 44), position(st, 82), p.bg, 3.);
}
} // namespace design
