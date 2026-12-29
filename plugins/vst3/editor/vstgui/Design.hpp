// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "vstgui/lib/cdrawcontext.h"
#include "vstgui/lib/cfont.h"
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include "../Controls.hpp"
#include <sstream>
#include <string>

namespace design {
using VSTGUI::CColor;
using VSTGUI::CPoint;
using VSTGUI::CRect;

struct Palette {
    CColor bg, ink, note, rule, signal{244, 65, 32};
    explicit Palette(bool dark)
        : bg(246, 246, 242), ink(18, 19, 20), note(86, 89, 84), rule(185, 187, 183) {
        if (dark) {
            std::swap(bg, ink);
            std::swap(note, rule);
        }
    }
};

inline VSTGUI::SharedPointer<VSTGUI::CFontDesc> font(double size, bool bold = false) {
#if MAC
    constexpr auto family = "Helvetica Neue";
#elif WINDOWS
    constexpr auto family = "Arial";
#else
    constexpr auto family = "sans-serif";
#endif
    return VSTGUI::makeOwned<VSTGUI::CFontDesc>(family, size, bold ? VSTGUI::kBoldFace : 0);
}

inline std::string decimal(double value, int digits) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    if (digits >= 0) stream << std::fixed << std::setprecision(digits);
    stream << value;
    return stream.str();
}
inline std::string pitchString(double st) {
    if (std::abs(st) < .005) return "0.00";
    return (st < 0 ? "−" : "+") + decimal(std::abs(st), 2);
}

using FontCache = std::map<std::pair<double, bool>, VSTGUI::SharedPointer<VSTGUI::CFontDesc>>;

struct Canvas {
    VSTGUI::CDrawContext& context;
    FontCache& fonts;

    // All text positions are baselines in logical view coordinates.
    double label(const std::string& text, double x, double baseline, double size,
                 CColor color, double align = 0., bool bold = false) const {
        auto& face = fonts[{size, bold}];
        if (!face) face = font(size, bold);
        context.setFont(face);
        context.setFontColor(color);
        double width = context.getStringWidth(text.c_str());
        context.drawString(text.c_str(), CPoint{std::round(x - align * width), baseline});
        return width;
    }
    void fill(CRect area, CColor color) const {
        context.setFillColor(color);
        context.drawRect(area, VSTGUI::kDrawFilled);
    }
    void outline(CRect area, CColor color, double width = 1.) const {
        context.setFrameColor(color);
        context.setLineWidth(width);
        context.drawRect(area.inset(width / 2., width / 2.));
    }
    void line(CPoint start, CPoint end, CColor color, double width = 1.) const {
        context.setFrameColor(color);
        context.setLineWidth(width);
        context.drawLine(start, end);
    }
    void circle(double x, double y, double radius, CColor color, double stroke = 0.) const {
        CRect area{x - radius, y - radius, x + radius, y + radius};
        if (stroke > 0.) {
            context.setFrameColor(color);
            context.setLineWidth(stroke);
            context.drawEllipse(area);
        } else {
            context.setFillColor(color);
            context.drawEllipse(area, VSTGUI::kDrawFilled);
        }
    }
    void light(double x, double y, bool active, const Palette& p) const {
        if (active)
            circle(x, y, 4, p.signal);
        else
            circle(x, y, 3.5, p.note, 1.);
    }
    void dial(CPoint c, double value, bool retune, bool hover, const Palette& p) const {
        auto position = [&](double v, double radius) {
            const double angle = ctplugin::dialAngle(retune, v);
            return CPoint{c.x + radius * std::sin(angle), c.y - radius * std::cos(angle)};
        };
        ctplugin::dialTicks(retune, [&](double v, bool major, bool half) {
            const double length = major ? 14 : half ? 9 : 5;
            line(position(v, 92), position(v, 92 + length), major ? p.ink : p.note, major ? 2 : 1);
            if (!major) return;
            auto pt = position(v, 121);
            auto sign = retune || !v ? "" : v < 0 ? "−" : "+";
            label(sign + std::to_string(std::abs(int(v))), pt.x, std::round(pt.y) + 5, 14, p.ink, .5,
                  !v);
        });
        circle(c.x, c.y, 82, p.ink);
        if (hover) circle(c.x, c.y, 86, p.note, 1.);
        line(position(value, 44), position(value, 82), p.bg, 3.);
    }
};
} // namespace design
