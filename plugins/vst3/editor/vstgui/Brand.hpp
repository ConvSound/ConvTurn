// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "vstgui/lib/cdrawcontext.h"
#include "vstgui/lib/cgraphicspath.h"
#include <initializer_list>

namespace design {
// The outlines in ../art/ConvTurn.svg and ../art/ConvSound-Studio.svg use the
// same glyphs. Draw their paths directly at the host's scale in either
// palette, without requiring an SVG renderer or an installed brand font.
inline VSTGUI::SharedPointer<VSTGUI::CGraphicsPath> createMarks(VSTGUI::CDrawContext& context) {
    auto path = VSTGUI::owned(context.createGraphicsPath());
    if (!path) return nullptr;
    auto glyph = [&](char letter, double x, double y, double scale) {
        if (letter == 'u') {
            x += 69 * scale;
            y += 126 * scale;
            scale = -scale;
            letter = 'n';
        }
        auto point = [&](double a, double b) { return VSTGUI::CPoint{x + a * scale, y + b * scale}; };
        switch (letter) {
        case 'C':
            path->beginSubpath(point(92, 33));
            path->addLine(point(68, 33));
            path->addBezierCurve(point(66, 22), point(59, 17), point(47, 17));
            path->addBezierCurve(point(31, 17), point(23, 30), point(23, 50));
            path->addBezierCurve(point(23, 70), point(31, 83), point(47, 83));
            path->addBezierCurve(point(60, 83), point(67, 76), point(69, 63));
            path->addLine(point(92, 63));
            path->addBezierCurve(point(90, 87), point(73, 102), point(47, 102));
            path->addBezierCurve(point(18, 102), point(0, 81), point(0, 50));
            path->addBezierCurve(point(0, 19), point(18, -2), point(47, -2));
            path->addBezierCurve(point(72, -2), point(90, 11), point(92, 33));
            path->closeSubpath();
            break;
        case 'o':
            path->beginSubpath(point(38, 102));
            path->addBezierCurve(point(14.5, 102), point(0, 86), point(0, 63));
            path->addBezierCurve(point(0, 40), point(14.5, 24), point(38, 24));
            path->addBezierCurve(point(61.5, 24), point(76, 40), point(76, 63));
            path->addBezierCurve(point(76, 86), point(61.5, 102), point(38, 102));
            path->closeSubpath();
            path->beginSubpath(point(38, 85));
            path->addBezierCurve(point(49, 85), point(54.5, 76), point(54.5, 63));
            path->addBezierCurve(point(54.5, 50), point(49, 41), point(38, 41));
            path->addBezierCurve(point(27, 41), point(21.5, 50), point(21.5, 63));
            path->addBezierCurve(point(21.5, 76), point(27, 85), point(38, 85));
            path->closeSubpath();
            break;
        case 'n':
            path->beginSubpath(point(0, 26));
            path->addLine(point(20.5, 26));
            path->addLine(point(20.5, 36));
            path->addBezierCurve(point(25, 28), point(33, 24), point(43, 24));
            path->addBezierCurve(point(60, 24), point(69, 34), point(69, 52));
            path->addLine(point(69, 100));
            path->addLine(point(47.5, 100));
            path->addLine(point(47.5, 56));
            path->addBezierCurve(point(47.5, 46), point(43.5, 41.5), point(35.5, 41.5));
            path->addBezierCurve(point(27, 41.5), point(21.5, 48), point(21.5, 58));
            path->addLine(point(21.5, 100));
            path->addLine(point(0, 100));
            path->closeSubpath();
            break;
        case 'v':
            path->beginSubpath(point(0, 26));
            path->addLine(point(23, 26));
            path->addLine(point(37.5, 78.5));
            path->addLine(point(52, 26));
            path->addLine(point(74, 26));
            path->addLine(point(49, 100));
            path->addLine(point(24.5, 100));
            path->closeSubpath();
            break;
        case 'T':
            path->beginSubpath(point(0, 0));
            path->addLine(point(84, 0));
            path->addLine(point(84, 20));
            path->addLine(point(53.5, 20));
            path->addLine(point(53.5, 100));
            path->addLine(point(30.5, 100));
            path->addLine(point(30.5, 20));
            path->addLine(point(0, 20));
            path->closeSubpath();
            break;
        case 'r':
            path->beginSubpath(point(0, 26));
            path->addLine(point(20.5, 26));
            path->addLine(point(20.5, 39));
            path->addBezierCurve(point(25, 28), point(33, 23), point(46, 25));
            path->addLine(point(46, 45));
            path->addBezierCurve(point(30, 43), point(21.5, 50), point(21.5, 65));
            path->addLine(point(21.5, 100));
            path->addLine(point(0, 100));
            path->closeSubpath();
            break;
        case '&':
            path->beginSubpath(point(92, 33));
            path->addLine(point(68, 33));
            path->addBezierCurve(point(66, 22), point(59, 17), point(47, 17));
            path->addBezierCurve(point(31, 17), point(23, 30), point(23, 50));
            path->addBezierCurve(point(23, 70), point(31, 83), point(47, 83));
            path->addBezierCurve(point(54.333333, 83), point(60.333333, 79.666667), point(65, 73));
            path->addBezierCurve(point(65, 54), point(81, 41), point(104, 41));
            path->addBezierCurve(point(128, 41), point(143, 52), point(144, 72));
            path->addLine(point(122, 72));
            path->addBezierCurve(point(121, 63), point(115, 59), point(103, 59));
            path->addBezierCurve(point(93, 59), point(87, 63), point(87, 70));
            path->addBezierCurve(point(87, 77), point(94, 79), point(108, 82));
            path->addBezierCurve(point(130, 87), point(146, 92), point(146, 113));
            path->addBezierCurve(point(146, 133), point(129, 145), point(104, 145));
            path->addBezierCurve(point(77, 145), point(62, 133), point(62, 111));
            path->addLine(point(85, 111));
            path->addBezierCurve(point(86, 122), point(93, 127), point(105, 127));
            path->addBezierCurve(point(117, 127), point(123, 123), point(123, 116));
            path->addBezierCurve(point(123, 109), point(117, 106), point(101, 103));
            path->addBezierCurve(point(89.666667, 100.333333), point(81.333333, 97.333333), point(76, 94));
            path->addBezierCurve(point(68, 99.333333), point(58.333333, 102), point(47, 102));
            path->addBezierCurve(point(18, 102), point(0, 81), point(0, 50));
            path->addBezierCurve(point(0, 19), point(18, -2), point(47, -2));
            path->addBezierCurve(point(72, -2), point(90, 11), point(92, 33));
            path->closeSubpath();
            break;
        case 'S':
            path->beginSubpath(point(82, 29));
            path->addLine(point(60, 29));
            path->addBezierCurve(point(59, 20), point(53, 16), point(41, 16));
            path->addBezierCurve(point(31, 16), point(25, 20), point(25, 27));
            path->addBezierCurve(point(25, 34), point(32, 36), point(46, 39));
            path->addBezierCurve(point(68, 44), point(84, 49), point(84, 70));
            path->addBezierCurve(point(84, 90), point(67, 102), point(42, 102));
            path->addBezierCurve(point(15, 102), point(0, 90), point(0, 68));
            path->addLine(point(23, 68));
            path->addBezierCurve(point(24, 79), point(31, 84), point(43, 84));
            path->addBezierCurve(point(55, 84), point(61, 80), point(61, 73));
            path->addBezierCurve(point(61, 66), point(55, 63), point(39, 60));
            path->addBezierCurve(point(16, 55), point(3, 49), point(3, 30));
            path->addBezierCurve(point(3, 11), point(19, -2), point(42, -2));
            path->addBezierCurve(point(66, -2), point(81, 9), point(82, 29));
            path->closeSubpath();
            break;
        case 'd':
            path->beginSubpath(point(54.5, 0));
            path->addLine(point(76, 0));
            path->addLine(point(76, 100));
            path->addLine(point(55.5, 100));
            path->addLine(point(55.5, 91));
            path->addBezierCurve(point(51, 98), point(43.5, 102), point(33, 102));
            path->addBezierCurve(point(14, 102), point(0, 87), point(0, 63));
            path->addBezierCurve(point(0, 39), point(13, 24), point(33, 24));
            path->addBezierCurve(point(42.5, 24), point(50.5, 28.5), point(54.5, 34.5));
            path->closeSubpath();
            path->beginSubpath(point(38.5, 85));
            path->addBezierCurve(point(49, 85), point(55, 76), point(55, 63));
            path->addBezierCurve(point(55, 50), point(49, 41), point(38.5, 41));
            path->addBezierCurve(point(27.5, 41), point(21.5, 50), point(21.5, 63));
            path->addBezierCurve(point(21.5, 76), point(27.5, 85), point(38.5, 85));
            path->closeSubpath();
            break;
        case 't':
            path->beginSubpath(point(11, 5));
            path->addLine(point(32.5, 5));
            path->addLine(point(32.5, 26));
            path->addLine(point(47, 26));
            path->addLine(point(47, 42));
            path->addLine(point(32.5, 42));
            path->addLine(point(32.5, 75));
            path->addBezierCurve(point(32.5, 83), point(35, 85), point(47, 84));
            path->addLine(point(47, 100));
            path->addBezierCurve(point(21, 103), point(11, 97), point(11, 79));
            path->addLine(point(11, 42));
            path->addLine(point(0, 42));
            path->addLine(point(0, 26));
            path->addLine(point(11, 26));
            path->closeSubpath();
            break;
        case 'i':
            path->beginSubpath(point(0, 26));
            path->addLine(point(21.5, 26));
            path->addLine(point(21.5, 100));
            path->addLine(point(0, 100));
            path->closeSubpath();
            path->beginSubpath(point(0, 0));
            path->addLine(point(21.5, 0));
            path->addLine(point(21.5, 17));
            path->addLine(point(0, 17));
            path->closeSubpath();
            break;
        }
    };

    constexpr double product = 216. / 568.5;
    constexpr double studio = 208. / 1275.0559;
    auto word = [&](const char* text, std::initializer_list<double> offsets,
                    double x, double y, double scale) {
        for (double offset : offsets) glyph(*text++, x + offset * scale, y, scale);
    };
    word("ConvTurn", {0, 96, 177.5, 249, 306, 370, 446, 499.5}, 40, 28 + 2*product, product);
    glyph('&', 40, 519 + 1.528163 * studio, .76408163265 * studio);
    word("ConvSound", {0, 96, 177.5, 249, 323, 411, 492.5, 568.5, 643}, 40 + 134.555918 * studio,
         519 + 6 * studio, studio);
    word("Studio", {0, 85, 136, 209, 291, 316.5}, 40 + 882.555918 * studio, 519 + 6 * studio, studio);
    return path;
}
} // namespace design
