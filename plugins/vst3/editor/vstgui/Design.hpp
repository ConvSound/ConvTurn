// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "vstgui/lib/cdrawcontext.h"
#include "vstgui/lib/cfont.h"
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <numbers>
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
    void dial(CPoint c, double st, bool enabled, bool hover, const Palette& p) const {
        auto position = [&](double value, double radius) {
            const double angle = value * 38. * std::numbers::pi / 180.;
            return CPoint{c.x + radius * std::sin(angle), c.y - radius * std::cos(angle)};
        };
        // Zero is vertical. Each whole step subtends 38 degrees even with
        // the asymmetric semitone range imposed by the ratio endpoints.
        for (int i = -38; i <= 31; ++i) {
            bool major = i % 10 == 0;
            const double v = i / 10.;
            double length = major ? 14 : i % 5 == 0 ? 9 : 5;
            auto color = enabled ? (major ? p.ink : p.note) : p.rule;
            line(position(v, 92), position(v, 92 + length), color, major ? 2 : 1);
            if (major) {
                auto pt = position(v, 121);
                auto sign = i < 0 ? "−" : i > 0 ? "+" : "";
                label(sign + std::to_string(std::abs(i / 10)), pt.x, std::round(pt.y) + 5,
                      14, enabled ? p.ink : p.note, .5, i == 0);
            }
        }
        for (double v : {12. * std::log2(.8), 12. * std::log2(1.2)})
            line(position(v, 92), position(v, 101), enabled ? p.ink : p.rule, 1.25);
        circle(c.x, c.y, 82, enabled ? p.ink : p.rule);
        if (enabled && hover) circle(c.x, c.y, 86, p.note, 1.);
        line(position(st, 44), position(st, 82), p.bg, 3.);
    }
};
} // namespace design
