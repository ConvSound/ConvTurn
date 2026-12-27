// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "ids.hpp"
#include <convturn/Engine.hpp>
#include "base/source/fstreamer.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#if CT_NATIVE_EDITOR
#include "editor/Editor.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace ctplugin {
using convturn::blockSize;
using convturn::Mode;
using Block = std::array<double, blockSize>;
using Parameters = std::array<double, count>;
constexpr int32 magic = 0x43545254, stateVersion = 1;
static_assert(std::atomic<double>::is_always_lock_free);

static double ratio(double normalized) noexcept {
    return 1. + .4 * (normalized - .5);
}
static Mode autoMode(double normalized) noexcept {
    if (normalized < .25) return Mode::Manual;
    return normalized < .75 ? Mode::Singing : Mode::Speech;
}
static bool readState(IBStream* stream, Parameters& values) {
    if (!stream) return false;
    IBStreamer s(stream, kLittleEndian);
    int32 header = 0, version = 0;
    if (!s.readInt32(header) || header != magic || !s.readInt32(version) || version != stateVersion)
        return false;
    for (auto& value : values)
        if (!s.readDouble(value) || !std::isfinite(value) || value < 0. || value > 1.) return false;
    return true;
}

// The implicit left endpoint is sample -1. A VST3 jump is two adjacent
// breakpoints. Discrete parameters use the new value on the point itself.
struct Cursor {
    IParamValueQueue* queue{};
    int32 index{}, size{}, left{-1}, right{-1};
    double value{}, next{};
    void advance() noexcept {
        right = -1;
        while (index < size) {
            int32 offset;
            double v;
            if (queue->getPoint(index++, offset, v) != kResultTrue || offset < 0 || offset < left ||
                !std::isfinite(v))
                continue;
            right = offset;
            next = std::clamp(v, 0., 1.);
            return;
        }
    }
    double at(int32 i, bool continuous = false) noexcept {
        while (right >= 0 && i >= right) {
            left = right;
            value = next;
            advance();
        }
        if (!continuous || right < 0) return value;
        return value + (next - value) * ((double(i) - left) / (double(right) - left));
    }
};

class Processor final : public AudioEffect {
  public:
    Processor() { setControllerClass(controllerId); }
    static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new Processor); }
    tresult PLUGIN_API initialize(FUnknown* host) override {
        const auto rv = AudioEffect::initialize(host);
        if (rv != kResultOk) return rv;
        addAudioInput(STR16("Mono In"), SpeakerArr::kMono);
        addAudioOutput(STR16("Mono Out"), SpeakerArr::kMono);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 ni, SpeakerArrangement* out,
                                          int32 no) override {
        return ni == 1 && no == 1 && in && out && in[0] == SpeakerArr::kMono &&
                       out[0] == SpeakerArr::kMono
                   ? kResultTrue
                   : kResultFalse;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample32 || size == kSample64 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        configured = false;
        if (!std::isfinite(setup.sampleRate) || setup.sampleRate <= 0. ||
            setup.maxSamplesPerBlock <= 0 ||
            canProcessSampleSize(setup.symbolicSampleSize) != kResultTrue)
            return kResultFalse;
        auto result = AudioEffect::setupProcessing(setup);
        configured = result == kResultOk;
#if CT_NATIVE_EDITOR
        // setupProcessing runs on the UI thread while inactive. Never send
        // messages, touch the editor, or allocate from setProcessing/process.
        if (configured && getPeer()) {
            if (auto message = owned(allocateMessage())) {
                message->setMessageID(rateMessage);
                auto* attrs = message->getAttributes();
                if (attrs && attrs->setFloat(rateKey, setup.sampleRate) == kResultTrue)
                    sendMessage(message);
            }
        }
#endif
        return result;
    }
    tresult PLUGIN_API setProcessing(TBool enable) override {
        if (enable) {
            cursor = 0;
            delivery.fill(0.);
            engine.reset();
        }
        return kResultOk;
    }
    uint32 PLUGIN_API getLatencySamples() override { return blockSize; }
    uint32 PLUGIN_API getTailSamples() override { return blockSize; }
    tresult PLUGIN_API setState(IBStream* stream) override {
        Parameters values{};
        if (!readState(stream, values)) return kResultFalse;
        for (size_t i = 0; i < count; ++i)
            state[i].store(values[i], std::memory_order_relaxed);
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override {
        if (!stream) return kResultFalse;
        IBStreamer s(stream, kLittleEndian);
        if (!s.writeInt32(magic) || !s.writeInt32(stateVersion)) return kResultFalse;
        for (auto& param : state)
            if (!s.writeDouble(param.load(std::memory_order_relaxed))) return kResultFalse;
        return kResultOk;
    }
    tresult PLUGIN_API process(ProcessData& d) override {
        Cursor controls[count]{};
        for (size_t j = 0; j < count; ++j)
            controls[j].value = state[j].load(std::memory_order_relaxed);
        if (auto* changes = d.inputParameterChanges) {
            const auto n = changes->getParameterCount();
            for (int32 i = 0; i < n; ++i) {
                auto* q = changes->getParameterData(i);
                if (!q || q->getParameterId() >= count) continue;
                auto& c = controls[q->getParameterId()];
                c.queue = q;
                c.size = q->getPointCount();
                c.advance();
            }
        }
        tresult result = kResultOk;
        if (d.numSamples == 0 || (!d.numInputs && !d.numOutputs)) {
            // Parameter flush without advancing audio time.
            for (auto& c : controls)
                c.at(std::numeric_limits<int32>::max());
        } else if (d.numSamples < 0 || !configured ||
                   d.symbolicSampleSize != processSetup.symbolicSampleSize || d.numInputs != 1 ||
                   !d.inputs || d.inputs[0].numChannels != 1 || d.numOutputs != 1 || !d.outputs ||
                   d.outputs[0].numChannels != 1) {
            return kResultFalse;
        } else if (d.symbolicSampleSize == kSample32) {
            result = run(d, controls, d.inputs[0].channelBuffers32, d.outputs[0].channelBuffers32);
        } else {
            result = run(d, controls, d.inputs[0].channelBuffers64, d.outputs[0].channelBuffers64);
        }
        for (size_t j = 0; j < count; ++j)
            if (controls[j].left >= 0) state[j].store(controls[j].value, std::memory_order_relaxed);
        return result;
    }

  private:
    template <class T> tresult run(ProcessData& d, Cursor* controls, T** in, T** out) noexcept {
        if (!in || !out || !in[0] || !out[0]) return kResultFalse;
        const bool silent = (d.inputs[0].silenceFlags & 1u) != 0;
        bool outputSilent = true;
        for (int32 i = 0; i < d.numSamples; ++i) {
            const double x = silent ? 0. : in[0][i];
            input[cursor] = std::isfinite(x) ? x : 0.;
            ratios[cursor] = ratio(controls[Pitch].at(i, true));
            const auto mode = autoMode(controls[Auto].at(i));
            if (!cursor) frameMode = mode;
            bypass[cursor] = controls[Bypass].at(i) >= .5;

            // Read input before writing output, including in-place buffers.
            // Both dry and wet spend exactly one frame in the adapter.
            T sample = static_cast<T>(delivery[cursor]);
            if (!std::isfinite(sample)) sample = 0;
            out[0][i] = sample;
            outputSilent = outputSilent && sample == 0;
            if (++cursor == blockSize) {
                // Unsupported positive rates are delay-matched dry only. Never
                // reinterpret those samples as 48 kHz or advance the pitch core.
                if (processSetup.sampleRate != convturn::sampleRate)
                    delivery = input;
                else if (!engine.process(input.data(), delivery.data(), ratios.data(), frameMode, false))
                    delivery.fill(0.);
                for (int j = 0; j < blockSize; ++j)
                    if (bypass[j]) delivery[j] = input[j];
                cursor = 0;
            }
        }
        d.outputs[0].silenceFlags = outputSilent ? 1 : 0;
        return kResultOk;
    }
    convturn::Engine engine;
    Block input{}, ratios{}, delivery{};
    std::array<bool, blockSize> bypass{};
    int cursor{};
    Mode frameMode = Mode::Manual;
    bool configured{};
    std::atomic<double> state[count]{.5, 0., 0.};
};

// The editor displays semitones while automation remains linear in ratio.
class PitchParameter final : public RangeParameter {
  public:
    PitchParameter()
        : RangeParameter(STR16("Pitch (48k only)"), Pitch, STR16("st"), 12. * std::log2(.8),
                         12. * std::log2(1.2), 0.) {
        info.defaultNormalizedValue = .5;
        setNormalized(.5);
        setPrecision(3);
    }
    ParamValue toPlain(ParamValue n) const override { return 12. * std::log2(ratio(n)); }
    ParamValue toNormalized(ParamValue st) const override {
        return std::clamp(.5 + (std::exp2(st / 12.) - 1.) / .4, 0., 1.);
    }
};

#if CT_NATIVE_EDITOR
using ControllerBase = NativeController;
#else
using ControllerBase = EditController;
#endif

class Controller final : public ControllerBase {
  public:
    static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller); }
    tresult PLUGIN_API initialize(FUnknown* host) override {
        auto rv = EditController::initialize(host);
        if (rv != kResultOk) return rv;
        parameters.addParameter(new PitchParameter);
        auto* modes = new StringListParameter(STR16("Auto (48k only)"), Auto, nullptr,
                                              ParameterInfo::kCanAutomate | ParameterInfo::kIsList);
        modes->appendString(STR16("Manual"));
        modes->appendString(STR16("Singing (14 ms)"));
        modes->appendString(STR16("Speech (80 ms)"));
        parameters.addParameter(modes);
        parameters.addParameter(STR16("Bypass"), nullptr, 1, 0.,
                                ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, Bypass);
        return kResultOk;
    }
    tresult PLUGIN_API setComponentState(IBStream* stream) override {
        Parameters values{};
        if (!readState(stream, values)) return kResultFalse;
        for (size_t i = 0; i < count; ++i)
            setParamNormalized(ParamID(i), values[i]);
        return kResultOk;
    }
};
} // namespace ctplugin

BEGIN_FACTORY_DEF("ConvSound", "https://github.com/ConvSound/ConvTurn", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(ctplugin::processorId), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "ConvTurn RT", Vst::kDistributable, PlugType::kFxPitchShift, CT_PLUGIN_VERSION,
           kVstVersionString, ctplugin::Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(ctplugin::controllerId), PClassInfo::kManyInstances,
           kVstComponentControllerClass, "ConvTurn RT Controller", 0, "", CT_PLUGIN_VERSION,
           kVstVersionString, ctplugin::Controller::create)
END_FACTORY
