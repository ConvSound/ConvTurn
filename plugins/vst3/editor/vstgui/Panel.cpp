// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "Brand.hpp"
#include <algorithm>
#include <cmath>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ctplugin {
using namespace VSTGUI;
using namespace design;
using Steinberg::Vst::ParamID;
using Steinberg::Vst::kNoParamId;

#ifdef __APPLE__
uint32_t doubleClickTimeMs();
#elif defined(_WIN32)
static uint32_t doubleClickTimeMs() {
    return GetDoubleClickTime();
}
#else
static uint32_t doubleClickTimeMs() {
    return 250; // VSTGUI X11 DoubleClickDetector
}
#endif

namespace {
bool parseNumber(std::string text, double& value) {
    if (text.empty() || text.size() > 32) return false;
    constexpr auto spaces = " \t\r\n";
    text.erase(0, text.find_first_not_of(spaces));
    if (text.empty()) return false;
    text.erase(text.find_last_not_of(spaces) + 1);
    if (text.starts_with("−")) text.replace(0, sizeof("−") - 1, "-");
    std::replace(text.begin(), text.end(), ',', '.');
    if (text.find_first_not_of("+-0123456789.") != std::string::npos) return false;
    std::istringstream stream(text);
    stream.imbue(std::locale::classic());
    return (stream >> value) && stream.eof() && std::isfinite(value);
}
} // namespace

// 40 pt margins with twelve 48 pt columns separated by 16 pt gutters.
const Panel::Placement Panel::layout[] = {
    {{248, 104, 520, 368}, Pitch, "Drag vertically. Hold Shift for fine tuning. Double-click for zero."},
    {{40, 292, 100, 340}, Pitch, "Lower by one semitone"},
    {{108, 292, 168, 340}, Pitch, "Raise by one semitone"},
    {{180, 292, 240, 340}, Pitch, "Return to zero semitones"},
    {{552, 168, 792, 228}, Auto, "Shift the voice by a fixed interval"},
    {{552, 228, 792, 288}, Auto, "Correct the center of a sung note"},
    {{552, 288, 792, 348}, Auto, "Follow the observed speech pitch"},
    {{680, 28, 792, 68}, Bypass, "Toggle latency-matched bypass"},
    {{760, 512, 792, 544}, kNoParamId, "Switch the editor between light and dark"},
    {{36, 176, 248, 244}, Pitch, "Click to enter semitones. Return to apply, Esc to cancel."},
    {{40, 424, 216, 468}, Tonic, "Choose a key. Chromatic uses all twelve notes."},
    {{232, 424, 336, 468}, NoteScale, "All twelve semitones"},
    {{336, 424, 408, 468}, NoteScale, "Major scale"},
    {{408, 424, 536, 468}, NoteScale, "Natural minor scale"},
    {{552, 424, 792, 468},
     Strength,
     "Auto correction strength. Zero returns dry audio. Double-click for 100%."},
};

Panel::Panel(NativeController& owner) : CView({0, 0, 832, 568}), owner_(owner) {
    edits_.owner = &owner_;
    refresh();
}
Panel::Part Panel::hit(const CPoint& point) {
    for (int i = 0; i < Empty; ++i)
        if (layout[i].area.pointInside(point)) return Part(i);
    return Empty;
}
ParamID Panel::parameterAt(const CPoint& point) const {
    const auto part = hit(point);
    if (part == Empty) return kNoParamId;
    return layout[part].parameter == Pitch ? dialParameter(mode_) : layout[part].parameter;
}
bool Panel::enabled(Part part) const {
    if (part == Empty) return false;
    if (part == Minus) return normalized_ > 0.;
    if (part == Plus) return normalized_ < 1.;
    return true;
}
bool Panel::dryOnly() const {
    return owner_.streamInfo().dryOnly;
}
void Panel::refresh() {
    if (strengthClick_ && !edits_.canClickStrength()) strengthClick_ = nullptr;
    const int mode = edits_.value(Auto);
    if (mode != mode_) {
        if (down_ == Knob || down_ == Plus || down_ == Minus || down_ == Reset) {
            down_ = Empty;
            edits_.finish();
        }
        endNumber(false);
        hover(Empty);
    }
    mode_ = mode;
    normalized_ = edits_.dialPosition(mode_);
    dial_ = edits_.plain(dialParameter(mode_));
    if (!enabled(focus_)) focus_ = Empty;
    if (!enabled(down_)) down_ = Empty;
    if (!enabled(hovered_)) hover(Empty);
    invalid();
}
void Panel::leave() {
    strengthClick_ = nullptr;
    edits_.finish();
    endNumber(false);
    down_ = focus_ = Empty;
    hover(Empty);
    invalid();
}

void Panel::draw(CDrawContext* context) {
    const Palette p(owner_.dark());
    const Canvas canvas{*context, fonts_};
    bool bypassed = owner_.getParamNormalized(Bypass) >= .5;
    auto hot = [&](Part part) { return hovered_ == part || down_ == part; };
    context->setDrawMode(kAntiAliasing | kNonIntegralMode);
    canvas.fill(getViewSize(), p.bg);
    if (!marks_) marks_ = createMarks(*context);
    if (marks_) {
        context->setFillColor(p.ink);
        context->drawGraphicsPath(marks_, CDrawContext::kPathFilledEvenOdd);
    }

    const bool dry = mode_ && edits_.value(Strength) == 0;
    const char* status = bypassed ? "Bypassed" : dryOnly() ? "Dry only" : dry ? "Dry (0%)" : "Active";
    double w = canvas.label(status, 656, 54, 16, p.ink, 1.);
    canvas.light(656 - w - 14, 48, !bypassed && !dryOnly() && !dry, p);
    bool filled = bypassed || hot(Switch);
    if (filled)
        canvas.fill(layout[Switch].area, down_ == Switch ? p.note : p.ink);
    else
        canvas.outline(layout[Switch].area, p.ink);
    canvas.label(bypassed ? "Activate" : "Bypass", 736, 54, 16, filled ? p.bg : p.ink, .5);

    canvas.fill({40, 92, 792, 94}, p.ink);
    canvas.fill({40, 372, 792, 373}, p.rule);
    canvas.fill({40, 492, 792, 493}, p.ink);
    canvas.label(mode_ ? "Retune" : "Pitch", 40, 146, 24, p.ink, 0, true);
    if (number_) {
        canvas.fill({36, 242, 248, 244}, p.ink);
    } else {
        auto text = mode_ ? decimal(dial_, 0) : pitchString(dial_);
        double width = canvas.label(text, 38, 230, 60, p.ink, 0., true);
        canvas.label(mode_ ? "ms" : "st", 48 + width, 230, 24, p.ink);
    }
    canvas.label(mode_ ? (mode_ == 1 ? "Auto Singing" : "Auto Speech")
                       : decimal(std::exp2(dial_ / 12.), 4) + " ×",
                 40, 260, 16, p.note);
    for (auto part : {Minus, Plus}) {
        auto area = layout[part].area;
        if (hot(part))
            canvas.fill(area, down_ == part ? p.note : p.ink);
        else
            canvas.outline(area, enabled(part) ? p.ink : p.rule);
        auto color = !enabled(part) ? p.rule : hot(part) ? p.bg : p.ink;
        auto c = area.getCenter();
        canvas.fill({c.x-8, c.y-1, c.x+8, c.y+1}, color);
        if (part == Plus) canvas.fill({c.x-1, c.y-8, c.x+1, c.y+8}, color);
    }
    canvas.label("Reset", 210, 321, 14, p.ink, .5);
    if (hot(Reset)) canvas.fill({191,326,229,327}, p.ink);
    canvas.dial({384, 240}, dial_, mode_ != 0, hot(Knob), p);

    canvas.label("Mode", 552, 146, 24, p.ink, 0., true);
    canvas.label("Retune", 792, 146, 12, p.note, 1.);
    for (double y : {168., 228., 288., 348.}) canvas.fill({552, y, 792, y+1}, p.rule);
    for (auto part : {Manual, Singing, Speech}) {
        const auto area = layout[part].area;
        const bool selected = mode_ == part - Manual;
        if (hot(part)) {
            auto color = p.ink;
            color.alpha = down_ == part ? 23 : 12;
            canvas.fill(area, color);
        }
        canvas.light(557, area.top + 30, selected, p);
        auto title = part == Manual ? "Manual" : part == Singing ? "Auto Singing" : "Auto Speech";
        auto timing =
            part == Manual
                ? "—"
                : std::to_string(edits_.value(part == Singing ? SingingRetune : SpeechRetune)) + " ms";
        canvas.label(title, 576, area.top + 36, 17, p.ink, 0., selected);
        canvas.label(timing, 791, area.top + 35, 14, selected ? p.ink : p.note, 1.);
    }

    canvas.label("Key", 40, 408, 16, p.ink, 0., true);
    canvas.label("Scale", 232, 408, 16, p.ink, 0., true);
    canvas.label("Strength", 552, 408, 16, p.ink, 0., true);
    const int strength = edits_.value(Strength);
    canvas.label(std::to_string(strength) + " %", 792, 408, 16, p.ink, 1., true);
    canvas.outline(layout[Root].area, hot(Root) ? p.ink : p.rule);
    canvas.label(keyNames[edits_.value(Tonic)], 128, 452, 17, p.ink, .5, true);
    for (double sign : {-1., 1.}) {
        double x = 128 + 68 * sign;
        canvas.line({x - sign * 5, 441}, {x, 446}, p.ink, 1.5);
        canvas.line({x, 446}, {x - sign * 5, 451}, p.ink, 1.5);
    }
    for (auto part : {Chromatic, Major, Minor}) {
        const auto area = layout[part].area;
        bool selected = edits_.value(NoteScale) == part - Chromatic;
        if (selected)
            canvas.fill(area, p.ink);
        else
            canvas.outline(area, hot(part) ? p.ink : p.rule);
        canvas.label(scaleNames[part - Chromatic], area.getCenter().x, 451, 14, selected ? p.bg : p.ink,
                     .5, selected);
    }
    double x = 560. + 224. * strength / 100.;
    canvas.fill({560, 445, 784, 447}, p.rule);
    canvas.fill({560, 445, x, 447}, p.ink);
    canvas.circle(x, 446, 8, p.ink);
    if (hot(Amount)) canvas.circle(x, 446, 3, p.bg);

    canvas.label(owner_.streamInfo().details, 732, 533, 13, dryOnly() ? p.ink : p.note, 1.);
    canvas.fill({748, 520, 749, 536}, p.rule);
    canvas.circle(776, 528, 8, p.ink, 1.5);
    {
        ConcatClip clip(*context, {767, 519, 776, 537});
        if (!clip.isEmpty()) canvas.circle(776, 528, 8, p.ink);
    }
    if (hot(Theme)) canvas.circle(776, 528, 12, p.note, 1.);
    if (keyboard_ && enabled(focus_)) {
        if (focus_ == Knob)
            canvas.circle(384, 240, 87, p.ink, 2.);
        else
            canvas.outline(CRect(layout[focus_].area).extend(6, 6), p.ink, 2.);
    }
    setDirty(false);
}

void Panel::activate(Part part) {
    if (!enabled(part)) return;
    switch (part) {
    case Manual:
    case Singing:
    case Speech:
        edits_.set(Auto, double(part - Manual) * .5);
        break;
    case Switch:
        edits_.set(Bypass, owner_.getParamNormalized(Bypass) >= .5 ? 0. : 1.);
        break;
    case Minus:
        edits_.changeDial(mode_, dial_ - 1.);
        break;
    case Plus:
        edits_.changeDial(mode_, dial_ + 1.);
        break;
    case Reset:
        edits_.set(dialParameter(mode_), defaults[dialParameter(mode_)]);
        break;
    case Root:
        edits_.stepKey(1);
        break;
    case Chromatic:
    case Major:
    case Minor:
        edits_.set(NoteScale, double(part - Chromatic) * .5);
        break;
    case Amount:
        edits_.strength(100.);
        break;
    case Theme: owner_.toggleAppearance(); break;
    case Value:
    case Knob: startNumber(); break;
    case Empty: break;
    }
}

void Panel::hover(Part part) {
    if (!enabled(part)) part = Empty;
    if (hovered_ == part) return;
    hovered_ = part;
    const char* tip = part == Empty ? nullptr : layout[part].tip;
    if (mode_ && part != Empty && layout[part].parameter == Pitch)
        tip = part == Knob ? "Drag vertically. Shift for fine adjustment. Double-click to reset retune."
              : part == Minus ? "Decrease by one millisecond"
              : part == Plus  ? "Increase by one millisecond"
              : part == Reset ? "Restore this mode's default time"
                              : "Enter milliseconds (0–200)";
    setTooltipText(tip);
    getFrame()->setCursor(part == Empty    ? kCursorDefault
                          : part == Knob   ? kCursorVSize
                          : part == Amount ? kCursorHSize
                          : part == Value  ? kCursorIBeam
                                           : kCursorPointingHand);
    invalid();
}
void Panel::onMouseEnterEvent(MouseEnterEvent& event) { hover(hit(event.mousePosition)); }
void Panel::onMouseExitEvent(MouseExitEvent&) { hover(Empty); }
void Panel::onMouseDownEvent(MouseDownEvent& event) {
    if (!event.buttonState.isLeft()) return;
    auto part = hit(event.mousePosition);
    endNumber(true);
    keyboard_ = false;
    focus_ = enabled(part) ? part : Empty;
    event.consumed = true;
    invalid();
    if (focus_ == Empty) return;
    if (part == Value) {
        startNumber();
    } else if (part == Knob && event.clickCount > 1) {
        activate(Reset);
    } else {
        down_ = part;
        originY_ = event.mousePosition.y;
        startValue_ = dial_;
        if (part == Amount) {
            strengthClick_ = nullptr;
            if (event.clickCount > 1) {
                down_ = Empty;
                activate(Amount);
            } else
                edits_.startStrength(event.mousePosition.x - layout[Amount].area.left);
        }
    }
}
void Panel::onMouseMoveEvent(MouseMoveEvent& event) {
    hover(hit(event.mousePosition));
    if (down_ == Knob && enabled(Knob)) {
        const double y = event.mousePosition.y;
        edits_.dragDial(mode_, startValue_, originY_ - y, event.modifiers.has(ModifierKey::Shift));
        originY_ = y;
    } else if (down_ == Amount)
        edits_.dragStrength(event.mousePosition.x - layout[Amount].area.left);
    event.consumed = true;
}
void Panel::onMouseUpEvent(MouseUpEvent& event) {
    const auto part = down_;
    down_ = Empty;
    edits_.finish();
    if (part == Amount && part == hit(event.mousePosition) && edits_.canClickStrength()) {
        strengthClick_ = makeOwned<CVSTGUITimer>(
            [this](CVSTGUITimer* timer) {
                timer->stop();
                strengthClick_ = nullptr;
                edits_.clickStrength();
            },
            doubleClickTimeMs());
    } else if (part != Knob && part != Amount && part == hit(event.mousePosition)) {
        if (part == Root)
            edits_.stepKey(event.mousePosition.x < layout[Root].area.getCenter().x ? -1 : 1);
        else
            activate(part);
    }
    event.consumed = true;
    invalid();
}
void Panel::onMouseCancelEvent(MouseCancelEvent& event) {
    strengthClick_ = nullptr;
    down_ = Empty;
    edits_.finish();
    event.consumed = true;
    invalid();
}
void Panel::onMouseWheelEvent(MouseWheelEvent& event) {
    if (!std::isfinite(event.deltaY) || !event.deltaY) return;
    const auto part = hit(event.mousePosition);
    int sign = event.deltaY > 0 ? 1 : -1;
    bool fine = event.modifiers.has(ModifierKey::Shift);
    if (part == Knob)
        event.consumed =
            edits_.changeDial(mode_, dial_ + sign * (mode_ ? (fine ? 1. : 5.) : (fine ? .01 : .1)));
    if (part == Root) event.consumed = edits_.stepKey(sign);
    if (part == Amount) event.consumed = edits_.strength(edits_.value(Strength) + sign * (fine ? 1 : 5));
}

CColor Panel::platformGetBackColor() const { return Palette(owner_.dark()).bg; }
CColor Panel::platformGetFontColor() const { return Palette(owner_.dark()).ink; }
void Panel::startNumber() {
    if (number_) return;
    edits_.finish();
    keyboard_ = false;
    focus_ = Value;
    initialText_ = UTF8String(decimal(dial_, mode_ ? 0 : 2));
    inputFont_ = font(44 * getGlobalTransform().m11, true);
    getFrame()->setFocusColor({244, 65, 32, 90});
    number_ = makeOwned<GenericTextEdit>(this);
    invalid();
}
void Panel::endNumber(bool apply) {
    if (!number_) return;
    auto text = number_->getText();
    number_ = nullptr;
    focus_ = Knob;
    double value = 0.;
    if (apply && text != initialText_ && parseNumber(text.getString(), value))
        edits_.changeDial(mode_, value);
    invalid();
}
void Panel::platformOnKeyboardEvent(KeyboardEvent& event) {
    if (event.virt == VirtualKey::Return || event.virt == VirtualKey::Enter ||
        event.virt == VirtualKey::Escape || event.virt == VirtualKey::Tab)
        event.consumed = key(event);
}
void Panel::onKeyboardEvent(KeyboardEvent& event, CFrame*) {
    if (event.type == EventType::KeyDown && !number_) event.consumed = key(event);
}
bool Panel::key(const KeyboardEvent& event) {
    if (!event.modifiers.empty() && !event.modifiers.is(ModifierKey::Shift)) return false;
    bool shift = event.modifiers.has(ModifierKey::Shift);
    auto code = event.virt;
    if (number_) {
        endNumber(code != VirtualKey::Escape);
        keyboard_ = true;
        if (code != VirtualKey::Tab) return true;
    }
    if (code == VirtualKey::Tab) {
        constexpr Part order[] = {Switch, Knob, Minus,     Plus,  Reset, Manual, Singing,
                                  Speech, Root, Chromatic, Major, Minor, Amount, Theme};
        constexpr int n = std::size(order);
        int direction = shift ? -1 : 1;
        int index = shift ? n : -1;
        for (int i = 0; i < n; ++i)
            if (order[i] == focus_) index = i;
        for (int i = index + direction; i >= 0 && i < n; i += direction) {
            if (!enabled(order[i])) continue;
            focus_ = order[i];
            keyboard_ = true;
            invalid();
            return true;
        }
        leave();
        return false;
    }
    if (!enabled(focus_)) return false;
    if (code == VirtualKey::Return || code == VirtualKey::Enter || code == VirtualKey::Space) {
        activate(focus_);
        return true;
    }
    if (focus_ == Knob) {
        if (code == VirtualKey::Home) {
            activate(Reset);
            return true;
        }
        int direction = code == VirtualKey::Up || code == VirtualKey::Right ? 1
                      : code == VirtualKey::Down || code == VirtualKey::Left ? -1 : 0;
        if (!direction) return false;
        edits_.changeDial(mode_, dial_ + direction * (mode_ ? (shift ? 10. : 1.) : (shift ? 1. : .01)));
        return true;
    }
    int direction = code == VirtualKey::Up || code == VirtualKey::Right    ? 1
                    : code == VirtualKey::Down || code == VirtualKey::Left ? -1
                                                                           : 0;
    if (focus_ == Amount) {
        if (code == VirtualKey::Home || code == VirtualKey::End)
            edits_.strength(code == VirtualKey::Home ? 0. : 100.);
        else if (direction)
            edits_.strength(edits_.value(Strength) + direction * (shift ? 10 : 1));
        else
            return false;
        return true;
    }
    if (!direction) return false;
    if (focus_ == Root) {
        edits_.stepKey(direction);
        return true;
    }
    if ((focus_ >= Manual && focus_ <= Speech) || (focus_ >= Chromatic && focus_ <= Minor)) {
        const auto base = focus_ >= Chromatic ? Chromatic : Manual;
        if (code == VirtualKey::Up || code == VirtualKey::Down) direction = -direction;
        focus_ = Part(base + (focus_ - base + direction + 3) % 3);
        activate(focus_);
        invalid();
        return true;
    }
    return false;
}
} // namespace ctplugin
