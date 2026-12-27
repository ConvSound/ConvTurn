// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "Panel.hpp"
#include "Brand.hpp"
#include <convturn/Engine.hpp>
#include <algorithm>
#include <cmath>

namespace ctplugin {
using namespace VSTGUI;
using namespace design;
using Steinberg::Vst::ParamID;
using Steinberg::Vst::kNoParamId;
using Steinberg::kResultOk;

namespace {
const double low = 12. * std::log2(.8), high = 12. * std::log2(1.2);
bool parsePitch(std::string text, double& value) {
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
    {{248,104,520,368}, Pitch, "Drag vertically. Hold Shift for fine tuning. Double-click for zero."},
    {{40,292,100,340}, Pitch, "Lower by one semitone"},
    {{108,292,168,340}, Pitch, "Raise by one semitone"},
    {{180,292,240,340}, Pitch, "Return to zero semitones"},
    {{552,168,792,228}, Auto, "Shift the voice by a fixed interval"},
    {{552,228,792,288}, Auto, "Automatic correction for singing, 14 ms retune"},
    {{552,288,792,348}, Auto, "Automatic correction for speech, 80 ms retune"},
    {{680,28,792,68}, Bypass, "Toggle latency-matched bypass"},
    {{760,392,792,424}, kNoParamId, "Switch the editor between light and dark"},
    {{36,176,248,244}, Pitch, "Click to enter semitones. Return to apply, Esc to cancel."},
};

Panel::Panel(NativeController& owner) : CView({0, 0, 832, 448}), owner_(owner) {
    refresh();
}
Panel::Part Panel::hit(const CPoint& point) {
    for (int i = 0; i < Empty; ++i)
        if (layout[i].area.pointInside(point)) return Part(i);
    return Empty;
}
ParamID Panel::parameterAt(const CPoint& point) const {
    const auto part = hit(point);
    return part == Empty ? kNoParamId : layout[part].parameter;
}
bool Panel::enabled(Part part) const {
    if (part == Empty || (layout[part].parameter == Pitch && mode_ != 0)) return false;
    if (part == Minus) return normalized_ > 0.;
    if (part == Plus) return normalized_ < 1.;
    return true;
}
bool Panel::dryOnly() const {
    return owner_.rate() > 0. && owner_.rate() != convturn::sampleRate;
}
void Panel::refresh() {
    const auto mode = owner_.getParamNormalized(Auto);
    mode_ = mode < .25 ? 0 : mode < .75 ? 1 : 2;
    normalized_ = owner_.getParamNormalized(Pitch);
    pitch_ = owner_.normalizedParamToPlain(Pitch, normalized_);
    if (mode_) {
        finishDrag();
        endNumber(false);
    }
    if (!enabled(focus_)) focus_ = Empty;
    if (!enabled(down_)) down_ = Empty;
    if (!enabled(hovered_)) hover(Empty);
    invalid();
}
void Panel::leave() {
    finishDrag();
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

    const char* status = bypassed ? "Bypassed" : dryOnly() ? "Dry only" : "Active";
    double w = canvas.label(status, 656, 54, 16, p.ink, 1.);
    canvas.light(656 - w - 14, 48, !bypassed && !dryOnly(), p);
    bool filled = bypassed || hot(Switch);
    if (filled)
        canvas.fill(layout[Switch].area, down_ == Switch ? p.note : p.ink);
    else
        canvas.outline(layout[Switch].area, p.ink);
    canvas.label(bypassed ? "Activate" : "Bypass", 736, 54, 16, filled ? p.bg : p.ink, .5);

    canvas.fill({40, 92, 792, 94}, p.ink);
    canvas.fill({40, 372, 792, 373}, p.ink);
    const auto valueColor = mode_ ? p.note : p.ink;
    canvas.label(mode_ ? "Manual pitch" : "Pitch", 40, 146, 24, valueColor, 0, true);
    if (number_) {
        canvas.fill({36, 242, 248, 244}, p.ink);
    } else {
        double width = canvas.label(pitchString(pitch_), 38, 230, 60, valueColor, 0., true);
        canvas.label("st", 48 + width, 230, 24, valueColor);
    }
    canvas.label(mode_ ? "Inactive in Auto" : decimal(std::exp2(pitch_ / 12.), 4) + " ×",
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
    canvas.label("Reset", 210, 321, 14, valueColor, .5);
    if (hot(Reset)) canvas.fill({191,326,229,327}, p.ink);
    canvas.dial({384, 240}, pitch_, enabled(Knob), hot(Knob), p);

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
        auto timing = part == Manual ? "—" : part == Singing ? "14 ms" : "80 ms";
        canvas.label(title, 576, area.top + 36, 17, p.ink, 0., selected);
        canvas.label(timing, 791, area.top + 35, 14, selected ? p.ink : p.note, 1.);
    }

    std::string details = dryOnly()
        ? decimal(owner_.rate()/1000., -1) + " kHz input    /    Set host to 48 kHz    /    Latency 256 samples"
        : "48 kHz only     /     Mono     /     Latency 256 samples";
    canvas.label(details, 732, 413, 13, dryOnly() ? p.ink : p.note, 1.);
    canvas.fill({748,400,749,416}, p.rule);
    canvas.circle(776, 408, 8, p.ink, 1.5);
    {
        ConcatClip clip(*context, {767,399,776,417});
        if (!clip.isEmpty()) canvas.circle(776, 408, 8, p.ink);
    }
    if (hot(Theme)) canvas.circle(776, 408, 12, p.note, 1.);
    if (keyboard_ && enabled(focus_)) {
        if (focus_ == Knob)
            canvas.circle(384, 240, 87, p.ink, 2.);
        else
            canvas.outline(CRect(layout[focus_].area).extend(6, 6), p.ink, 2.);
    }
    setDirty(false);
}

bool Panel::set(ParamID parameter, double value, bool drag) {
    if (!std::isfinite(value)) return false;
    value = std::clamp(value, 0., 1.);
    const double previous = owner_.getParamNormalized(parameter);
    if (std::abs(previous - value) < 1.e-12) return false;
    if (!drag) finishDrag();
    // Begin only after an effective change. A no-op click or a hit at the
    // range limit must not write automation.
    if (!dragging_) {
        if (owner_.beginEdit(parameter) != kResultOk) return false;
        dragging_ = drag;
    }
    owner_.setParamNormalized(parameter, value);
    const bool accepted = owner_.performEdit(parameter, value) == kResultOk;
    if (!accepted && owner_.getParamNormalized(parameter) == value)
        owner_.setParamNormalized(parameter, previous);
    if (!drag) owner_.endEdit(parameter);
    return accepted;
}
bool Panel::changePitch(double value, bool drag) {
    if (mode_ || !std::isfinite(value)) return false;
    double n = owner_.plainParamToNormalized(Pitch, std::clamp(value, low, high));
    if (n < 1.e-12) n = 0.;
    if (n > 1. - 1.e-12) n = 1.;
    return set(Pitch, n, drag);
}
void Panel::finishDrag() {
    if (dragging_) {
        dragging_ = false;
        owner_.endEdit(Pitch);
    }
}
void Panel::activate(Part part) {
    if (!enabled(part)) return;
    switch (part) {
    case Manual:
    case Singing:
    case Speech: set(Auto, double(part - Manual) * .5); break;
    case Switch: set(Bypass, owner_.getParamNormalized(Bypass) >= .5 ? 0. : 1.); break;
    case Minus: changePitch(pitch_ - 1.); break;
    case Plus: changePitch(pitch_ + 1.); break;
    case Reset: changePitch(0.); break;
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
    setTooltipText(part == Empty ? nullptr : layout[part].tip);
    getFrame()->setCursor(part == Empty ? kCursorDefault : part == Knob ? kCursorVSize
                        : part == Value ? kCursorIBeam : kCursorPointingHand);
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
        startValue_ = pitch_;
    }
}
void Panel::onMouseMoveEvent(MouseMoveEvent& event) {
    hover(hit(event.mousePosition));
    if (down_ == Knob && enabled(Knob)) {
        const double step = event.modifiers.has(ModifierKey::Shift) ? .002 : .02;
        auto y = event.mousePosition.y;
        startValue_ = std::clamp(startValue_ + (originY_ - y) * step, low, high);
        originY_ = y;
        const auto snapped = startValue_ <= low || startValue_ >= high
            ? startValue_ : std::round(startValue_ * 100.) / 100.;
        changePitch(snapped, true);
    }
    event.consumed = true;
}
void Panel::onMouseUpEvent(MouseUpEvent& event) {
    const auto part = down_;
    down_ = Empty;
    finishDrag();
    if (part != Knob && part == hit(event.mousePosition)) activate(part);
    event.consumed = true;
    invalid();
}
void Panel::onMouseCancelEvent(MouseCancelEvent& event) {
    down_ = Empty;
    finishDrag();
    event.consumed = true;
    invalid();
}
void Panel::onMouseWheelEvent(MouseWheelEvent& event) {
    if (hit(event.mousePosition) != Knob || !std::isfinite(event.deltaY) || !event.deltaY) return;
    const double step = event.modifiers.has(ModifierKey::Shift) ? .01 : .1;
    event.consumed = changePitch(pitch_ + std::copysign(step, event.deltaY));
}

CColor Panel::platformGetBackColor() const { return Palette(owner_.dark()).bg; }
CColor Panel::platformGetFontColor() const { return Palette(owner_.dark()).ink; }
void Panel::startNumber() {
    if (mode_ || number_) return;
    finishDrag();
    keyboard_ = false;
    focus_ = Value;
    initialText_ = UTF8String(decimal(pitch_, 2));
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
    if (apply && text != initialText_ && parsePitch(text.getString(), value)) changePitch(value);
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
        constexpr Part order[] = {Switch, Knob, Minus, Plus, Reset, Manual, Singing, Speech, Theme};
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
        changePitch(pitch_ + direction * (shift ? 1. : .01));
        return true;
    }
    if (focus_ >= Manual && focus_ <= Speech) {
        int direction = code == VirtualKey::Up || code == VirtualKey::Left ? -1
                      : code == VirtualKey::Down || code == VirtualKey::Right ? 1 : 0;
        if (!direction) return false;
        focus_ = Part(Manual + (focus_ - Manual + direction + 3) % 3);
        activate(focus_);
        invalid();
        return true;
    }
    return false;
}
} // namespace ctplugin
