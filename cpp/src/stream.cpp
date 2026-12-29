// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include <convturn/Staged.hpp>
#include <convturn/Stream.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace convturn {
namespace {
using Index = std::int64_t;
constexpr int H = blockSize;
constexpr int capacity = 1024;
static_assert(latencySamples(96000.) < capacity);

// Every delay, including the FIR support, is shorter than this ring. Negative
// indices during priming wrap into untouched, zero-initialized storage.
template <typename T> struct History {
    std::array<T, capacity> data{};
    T& operator[](Index index) noexcept { return data[static_cast<unsigned>(index) % capacity]; }
    void reset() noexcept { data.fill({}); }
};

// I0(x) = sum (x^2/4)^k / (k!)^2, 0 <= x <= 10. Used only at setup.
double bessel(double x) noexcept {
    const double y = x * x * .25;
    double sum = 1., term = 1.;
    for (int k = 1; k <= 40; ++k) {
        term *= y / (k * k);
        const double next = sum + term;
        if (next == sum) break;
        sum = next;
    }
    return sum;
}

// Causal polyphase low-pass on the common tick grid. A group delay of zero
// denotes a non-resampling route. The two channels share only coefficients.
class Bank {
  public:
    Bank(int phases, int delay, int period) : phases(phases) {
        if (!delay) return;
        const int length = 2 * delay + 1;
        width = (length + phases - 1) / phases;
        if (width >= capacity) throw std::invalid_argument("Unsupported FIR length");
        taps.resize(width * phases);
        const double cutoff = .93 / period;
        const double scale = 1. / bessel(10.);
        double sum = 0.;
        for (int i = 0; i < length; ++i) {
            const double x = double(i - delay) / delay;
            const double a = std::numbers::pi * (i - delay) * cutoff;
            const double window = bessel(10. * std::sqrt(std::max(0., 1. - x * x))) * scale;
            const double h = cutoff * (a == 0. ? 1. : std::sin(a) / a) * window;
            taps[(i % phases) * width + i / phases] = h;
            sum += h;
        }
        for (double& h : taps) h *= phases / sum;
    }
    double at(History<double>& history, Index tick) const noexcept {
        const double* h = taps.data() + (tick % phases) * width;
        const Index newest = tick / phases;
        double value = 0.;
        for (int j = 0; j < width; ++j)
            value += h[j] * history[newest - j];
        return value;
    }

  private:
    int phases, width = 0;
    std::vector<double> taps;
};

struct Channel {
    std::optional<StagedEngine> engine;
    InputHop building{};
    const double* due = nullptr;
    History<double> source{}, correction{};

    void reset() noexcept {
        if (engine) engine->reset();
        building = {};
        due = nullptr;
        source.reset();
        correction.reset();
    }
};
} // namespace

struct Stream::State {
    const StreamRate rate;
    const int channels, delay;
    const bool direct, dryOnly;
    Bank down, up;
    std::array<Channel, 2> lane;
    History<StreamControl> commands;
    Index host = 0, internal = 0, end = 0;
    int cursor = 0, required = 0, quantum = 0;

    State(double hz, int count)
        : rate(streamRate(hz)), channels(count), delay(latencySamples(hz)),
          direct(hz == sampleRate), dryOnly(!supportedRate(hz)),
          down(rate.hostTicks, rate.inputDelay, std::max(rate.hostTicks, rate.coreTicks)),
          up(rate.coreTicks, rate.outputDelay, std::max(rate.hostTicks, rate.coreTicks)) {
        if (!(hz > 0.) || !std::isfinite(hz) || (count != 1 && count != 2))
            throw std::invalid_argument("Invalid stream configuration");
        if (!dryOnly)
            for (int ch = 0; ch < channels; ++ch)
                lane[ch].engine.emplace();
    }

    void reset() noexcept {
        host = internal = end = 0;
        cursor = required = quantum = 0;
        commands.reset();
        for (int ch = 0; ch < channels; ++ch)
            lane[ch].reset();
    }

    void begin(int samples) noexcept {
        // Only return-filter rows that this callback actually needs are due.
        // This counts zero, one or two new core points per host sample and
        // never looks at the next buffer's size, audio, or automation.
        if (samples <= 0 || dryOnly) return;
        end = (host + samples - 1) * rate.hostTicks / rate.coreTicks + 1;
        quantum = int(std::min<Index>(H, end - internal));
        required = cursor;
    }

    bool advance(double* frame, const StreamControl& command, Index tick) noexcept {
        if (cursor == required) {
            required = cursor + int(std::min<Index>(H - cursor, end - internal));
            for (int ch = 0; ch < channels; ++ch) {
                auto& c = lane[ch];
                c.due = c.engine->deliver(required);
                if (!c.due) return false;
            }
        }
        for (int ch = 0; ch < channels; ++ch) {
            auto& c = lane[ch];
            auto& hop = c.building;
            if (!cursor) {
                hop.mode = command.mode;
                hop.tuning = command.tuning;
            }
            hop.ratios[cursor] = command.ratio;
            if (direct) {
                hop.bypass[cursor] = command.bypass;
                hop.samples[cursor] = frame[ch];
                frame[ch] = c.due[cursor];
            } else {
                // Prior to this write the slot is the dry input from exactly
                // H core points ago. The scheduler owns a separate pending hop.
                c.correction[internal] = c.due[cursor] - hop.samples[cursor];
                hop.samples[cursor] = down.at(c.source, tick);
            }
        }
        ++internal;
        if (++cursor == H) {
            for (int ch = 0; ch < channels; ++ch) {
                auto& c = lane[ch];
                if (!c.engine->launch(c.building, quantum, internal < end)) return false;
            }
            cursor = required = 0;
        }
        return true;
    }

    bool push(double* frame, const StreamControl& command) noexcept {
        if (direct) {
            if (!advance(frame, command, 0)) return false;
        } else {
            for (int ch = 0; ch < channels; ++ch)
                lane[ch].source[host] = frame[ch];
            const Index tick = host * rate.hostTicks;
            if (!dryOnly) {
                commands[host] = command;
                while (internal * rate.coreTicks <= tick) {
                    const Index now = internal * rate.coreTicks;
                    // Delay external controls by the return-filter half width,
                    // too. A manual change cannot affect the PDC-aligned prefix.
                    // Prime with the first actual settings, including Auto.
                    const Index key = std::max<Index>(0, now - rate.inputDelay - rate.outputDelay) /
                                      rate.hostTicks;
                    if (!advance(frame, commands[key], now)) return false;
                }
            }
            const bool dry = dryOnly || host < delay || commands[host - delay].bypass;
            for (int ch = 0; ch < channels; ++ch) {
                auto& c = lane[ch];
                const double x = c.source[host - delay];
                const double change = dry ? 0. : up.at(c.correction, tick);
                frame[ch] = change == 0. ? x : x + change;
            }
        }
        ++host;
        return true;
    }
};

Stream::Stream(double hz, int channels) : state(std::make_unique<State>(hz, channels)) {}
Stream::~Stream() = default;
void Stream::reset() noexcept { state->reset(); }
void Stream::beginBlock(int samples) noexcept { state->begin(samples); }
bool Stream::push(double* frame, const StreamControl& control) noexcept {
    if (state->push(frame, control)) return true;
    // A failed launch may leave one or both lanes at the end of a hop.
    // Discard the entire partial callback before accepting another one.
    state->reset();
    return false;
}
} // namespace convturn
