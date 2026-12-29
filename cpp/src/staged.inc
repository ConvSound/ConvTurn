// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// A 48 kHz mono hop can be resumed at a row boundary. The signal, ratio,
// mask and all per-hop settings belong to the hop being delivered.
// Included by engine.cpp to reuse its sustain decision and Impl entry points.
#include <convturn/Staged.hpp>
#include "staged_rows.hpp"

namespace convturn {
struct StagedEngine::State final : Engine::Impl {
    std::unique_ptr<RowRequests> requests;
    InputHop pending{};
    double* const audio = pending.samples.data();
    double y[H]{}, raw[H]{}, envelope[H]{}, residual[H]{};
    int done = H;
    bool divisions = false, blend = false;
    bool collision = false, slicing = false;
    double sliceWeight = 0.;
    double phase = 0, old = 0, release = 0, omega = 0, peak = 0, transient = 0;
    double joiningGuard = 0;
    int quantum = H, pendingColour = 0;
    bool waiting = false, estimated = false, active = false, bridge = false, handoff = false;
    bool join = false, advance = false, start = false, dry = false, varying = false;

    State() : Impl(AutoSettings{}), requests(makeRowRequests()) {}

    void clear() noexcept {
        Impl::reset();
        pending = {};
        std::fill_n(y, H, 0.);
        done = H;
        pendingColour = 0;
        joiningGuard = 0.;
        waiting = estimated = divisions = blend = false;
        collision = slicing = false;
    }

    // The pending hop owns both paths and its input-time mask. Neither a
    // parameter flush nor the next input hop participates in this decision.
    void publish(int first, int stop) noexcept {
        for (int i = first; i < stop; ++i) {
            if (!std::isfinite(y[i])) {
                Impl::reset();
                for (int j = first; j < H; ++j)
                    y[j] = pending.bypass[j] ? audio[j] : 0.;
                done = H;
                waiting = estimated = divisions = false;
                joiningGuard = 0.;
                pendingColour = 0;
                return;
            }
            const double wet = y[i];
            if (pending.bypass[i])
                y[i] = audio[i];
            else if (blend && i < autoTransitionSamples - 1) {
                const double t = double(i) / (autoTransitionSamples - 1);
                const double to = dry ? audio[i] : wet;
                const double from = dry ? wet : audio[i];
                y[i] = std::lerp(from, to, t * t * (3. - 2. * t));
            } else if (dry)
                y[i] = audio[i];
        }
        done = stop;
        if (done == H) finish();
    }

    void finish() noexcept {
        if (*std::max_element(envelope + H - 40, envelope + H) == 0.) {
            retire();
            carrier = {};
            f.n = 0;
        }
        if (!f.live) shifted = false;
        done = H;
    }

    bool begin(const InputHop& hop, int host, bool crosses) noexcept {
        if (done != H || host <= 0) return false;
        const int m = int(hop.mode);
        if (m < 0 || m > 2 || !front.setAutoSettings(hop.tuning)) return false;
        pending = hop;
        const double* x = audio;
        const double* ratios = pending.ratios.data();
        waiting = estimated = divisions = false;
        pendingColour = 0;
        collision = crosses;
        slicing = false;
        for (int i = 0; i < H; ++i) {
            if (!(std::abs(x[i]) <= 1.e12) || (!m && !(ratios[i] >= .8 && ratios[i] <= 1.2))) {
                // Same invalid-input policy as the unmodified plug-in.
                for (int j = 0; j < H; ++j)
                    y[j] = pending.bypass[j] ? audio[j] : 0.;
                return true;
            }
        }
        if (!m) std::copy_n(ratios, H, f.ratio);
        dry = m && front.dryAuto();
        blend = lastAutoDry && *lastAutoDry != dry;
        lastAutoDry = dry;
        quantum = host;
        rendered = false;
        bindA = bindB = 0;
        front.observe(f, x);
        const bool available = sustain(f, envelope);
        f.voiced = available && f.frequency[0] > 0;
        front.controls(f, Mode(m));

        if (!available || (!f.live && !f.voiced)) {
            if (available) {
                produce(x, raw);
                for (int i = 0; i < H; i++)
                    y[i] = x[i] + envelope[i] * (raw[i] - x[i]);
            } else
                std::copy_n(x, H, y);
            publish(0, H);
            return true;
        }

        old = f.oldLen ? f.path[f.oldLen - 1] : 0.;
        phase = clock.phase;
        join = advance = start = false;
        release = 0.;
        auto [a, b] = f.live && f.voiced ? aliases(old, f.frequency[0]) : std::pair{0, 0};
        if (f.live && f.voiced && shifted) {
            if (a)
                join = carrier.age >= 2 * H;
            else if (!carrier.active() && std::max(old / f.frequency[0], f.frequency[0] / old) > 1.2) {
                join = true;
                link.handoff(f, front.peakHz(), phase);
            }
        }
        if (carrier.active()) {
            if (!f.voiced || (!carrier.age && !carrier.returns(x, f.frequency[0]))) {
                release = carrier.extra;
                carrier = {};
            } else
                advance = true;
        } else if (f.live && !f.voiced && shifted)
            start = carrier.supported(f, front, old);
        handoff = join || advance || start || release != 0.;
        if (f.voiced)
            std::copy_n(f.frequency, H, f.hz);
        else
            std::fill_n(f.hz, H, old);
        if (a) bind(a, b);
        pressure.prepare(f, !f.live && carrier.age == 0 ? carrier.amount : 0.);
        if (f.oldLen < f.m - H)
            std::fill_n(f.path, f.m - H, f.hz[0]);
        else if (f.oldLen > f.m - H)
            std::memmove(f.path, f.path + f.oldLen - (f.m - H), sizeof(double) * (f.m - H));
        std::copy_n(f.hz, H, f.path + f.m - H);
        f.oldLen = f.m;
        front.source(f, pressure.needsOnlyLastFallback(f));
        done = 0;
        waiting = true;
        varying = !m && std::any_of(f.ratio + 1, f.ratio + H, [&](double v) { return v != f.ratio[0]; });
        if (host >= H)
            materialize(H);
        else if (varying) {
            // Many distinct ratios can make colour evaluation expensive.
            // Move the full pressure projection here for row-heavy controls.
            if (quantum == 64) {
                pressure.estimate(f);
                estimated = true;
                if (canDivide(shifted)) return true;
            }
            setup();
        }
        return true;
    }

    void rotate() noexcept {
        if (!shifted) return;
        pressure.rotate(f);
        ageJoining();
    }

    void ageJoining() noexcept {
        // Joining expires after 1.6 accumulated turns. The entire birth hop
        // counts as zero here. A lower bound of two *later* turns is safe
        // even across a rebind (which can only expire the group sooner).
        if (f.birth >= 0)
            joiningGuard = 2.;
        else if (joiningGuard > 0.)
            joiningGuard -= *std::min_element(f.hz, f.hz + H) * H / SR;
    }

    bool canDivide(bool alreadyShifted) const noexcept {
        return !handoff && alreadyShifted && f.live && f.voiced && f.birth < 0 && joiningGuard <= 0.;
    }

    void setup() noexcept {
        waiting = false;
        if (!estimated) pressure.estimate(f);
        estimated = false;
        rendered = true;
        active = shifted;
        if (!f.live) distance = 0.;
        const double weight = f.live && shifted ? ramp((distance - 1.) / 2.) : 0.;
        bridge = distance < 10.;
        // Match Impl::render's local reduction before retaining the residual
        // for later slices. Reducing directly from member storage changes
        // Clang's contraction decisions in instrumented native builds.
        double blockResidual[H]{};
        for (int i = 0; i < H; ++i) {
            if (bridge) {
                for (int j = 0; j < f.n; j++)
                    blockResidual[i] += (f.z[i][j] - f.dest[i][j]).real();
            }
            shifted |= f.ratio[i] != 1.;
        }
        clock.tick(f);
        // Coupling reads theta, signal, path and the UNCOLORED destination.
        // No reads of rotated weights, color state or Joining. Moving this
        // read before transfer avoids the copy to Impl::uncolored.
        // A callback straddling the hop boundary can owe as little as
        // one row. Handoffs and unvoiced exits still need the whole wave.
        slicing = collision && quantum < H && !handoff && f.voiced && shifted;
        sliceWeight = weight;
        if (!slicing) pressure.support(f, f.dest, weight);
        peak = distance;
        if (bridge && shifted) {
            double sum = 0., diff = 0.;
            for (int i = 0; i < H; ++i) {
                sum += blockResidual[i] * blockResidual[i];
                if (i)
                    diff += (blockResidual[i] - blockResidual[i - 1]) *
                            (blockResidual[i] - blockResidual[i - 1]);
            }
            omega = std::sqrt(diff / std::max(sum, 1.e-24)) * (SR / TAU);
            std::copy_n(blockResidual, H, residual);
        }

        requests->prepare(f, transfer);
        if (slicing) {
            divisions = true;
            return;
        }
        // For aligned callbacks we can rotate early if there is no live
        // joining group. No later ratio selects a different prefix formula.
        if (quantum < H && varying && canDivide(active)) {
            rotate();
            divisions = true;
            if (quantum == 128) part(72);
            return;
        }
        if (quantum == 64 && varying) {
            // Joining reads the entire coloured waveform. It does not
            // require all gains to be calculated in the arrival callback.
            pendingColour = 64;
            requests->apply(f, transfer, 0, pendingColour);
            return;
        }
        completeColour();
    }

    void completeColour() noexcept {
        requests->apply(f, transfer, pendingColour, H);
        pendingColour = 0;
        rotateLink(0, H);
        rotate();
        mix(H);
    }

    void rotateLink(int first, int stop) noexcept {
        if (link.order > 0 && link.order <= f.n)
            for (int i = first; i < stop; i++)
                f.dest[i][link.order - 1] *= link.phase;
    }

    void part(int stop) noexcept {
        if (slicing) pressure.support(f, f.dest, sliceWeight, done, stop);
        requests->apply(f, transfer, done, stop);
        rotateLink(done, stop);
        if (slicing) {
            pressure.rotate(f, done, stop);
            if (stop == H) ageJoining();
        }
        mix(stop);
    }

    void mix(int stop) noexcept {
        for (int i = done; i < stop; ++i) {
            if (!shifted) {
                raw[i] = audio[i];
                continue;
            }
            active |= f.ratio[i] != 1.;
            double wet = 0., delta = 0.;
            for (int j = 0; j < f.n; ++j) {
                const double moved = (f.dest[i][j] * f.w[i][j]).real();
                wet += moved;
                delta += moved - f.z[i][j].real();
            }
            raw[i] = active ? audio[i] + delta : audio[i];
            if (bridge) {
                double d = std::abs(std::remainder(f.theta[i], TAU)) * std::max(1., omega / f.hz[i]);
                if (!i) transient = d > distance ? d - distance : 0.;
                if (i < 24) d -= transient * ramp(1. - i / 24.);
                peak = std::max(peak, d);
                if (active) raw[i] += std::exp(-.5 * peak * peak) * residual[i];
            }
            raw[i] += (f.keep[i] - 1.) * wet;
        }
        // Even after sample 20 the expression x + 1*(y-x) may round.
        if (slicing && !f.live)
            for (int i = done; i < stop; ++i)
                raw[i] = audio[i] + ramp(i / 20.) * (raw[i] - audio[i]);
        if (stop == H) {
            if (shifted) distance = std::min(10., peak);
            if (!f.live && !slicing)
                for (int i = 0; i < H; ++i)
                    raw[i] = audio[i] + ramp(i / 20.) * (raw[i] - audio[i]);
            if (!f.voiced) {
                for (int i = 0; i < H; ++i)
                    raw[i] = audio[i] + (1. - ramp(i / 96.)) * (raw[i] - audio[i]);
                retire();
            }
            f.live = f.voiced;
            if (advance)
                carrier.advance(f, audio, raw, shifted);
            else if (start)
                carrier.start(f, audio, raw, phase, old);
            else if (release)
                for (int i = 0; i < 24; ++i)
                    raw[i] += release * (1. - ramp(i / 24.));
            if (join) link.meet(audio, raw);
            if (f.live) {
                for (int i = 0; i < 25; ++i)
                    link.tail[i] = raw[H - 25 + i] - audio[H - 25 + i];
                if (link.travel < 1.) {
                    double travel = 0.;
                    for (double ratio : f.ratio)
                        travel += std::abs(ratio - 1.);
                    link.travel = std::min(1., link.travel + travel);
                }
            }
        }
        for (int i = done; i < stop; ++i)
            y[i] = audio[i] + envelope[i] * (raw[i] - audio[i]);
        publish(done, stop);
    }

    void materialize(int required) noexcept {
        if (required <= done) return;
        if (waiting) setup();
        if (pendingColour) completeColour();
        if (done >= required) return;
        if (slicing) {
            // First pay just the rows due on arrival. Spread the remainder
            // over full callbacks before the next launch if their shortfall
            // is large enough. A shorter future callback is always legal.
            int until = required;
            const int owed = required - done;
            const int threshold = quantum / std::max(1, H / quantum - 1);
            if (done && owed >= threshold) {
                const int slots = std::max(1, (H - done) / quantum);
                until = std::max(until, done + (H - done + slots - 1) / slots);
            }
            part(std::min(until, H));
            return;
        }
        int stop = H;
        if (quantum == 64) stop = done == 0 ? 64 : done == 64 ? 160 : H;
        part(std::max(required, stop));
    }
};
StagedEngine::StagedEngine() : state_(std::make_unique<State>()) {}
StagedEngine::~StagedEngine() = default;
void StagedEngine::reset() noexcept {
    state_->clear();
}
bool StagedEngine::launch(const InputHop& input, int quantum, bool collision) noexcept {
    return state_->begin(input, quantum, collision);
}
const double* StagedEngine::deliver(int required) noexcept {
    if (required < 0 || required > H) return nullptr;
    state_->materialize(required);
    return state_->done >= required ? state_->y : nullptr;
}
const Engine::Impl& StagedEngine::diagnostics() const noexcept {
    return *state_;
}
int StagedEngine::ready() const noexcept {
    return state_->done;
}
bool StagedEngine::tiled() const noexcept {
    return state_->divisions;
}
} // namespace convturn
