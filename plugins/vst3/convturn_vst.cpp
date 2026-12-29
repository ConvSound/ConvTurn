// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#include "ids.hpp"
#include <convturn/Stream.hpp>
#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#if CT_HAS_EDITOR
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
constexpr int32 magic = 0x43545254, stateVersion = 2;
static_assert(std::atomic<unsigned>::is_always_lock_free);

static double ratio(double normalized) noexcept {
    return 1. + .4 * (normalized - .5);
}
static bool readState(IBStream* stream, Parameters& values) {
    if (!stream) return false;
    IBStreamer s(stream, kLittleEndian);
    int32 header = 0, version = 0;
    if (!s.readInt32(header) || header != magic || !s.readInt32(version) ||
        (version != 1 && version != stateVersion))
        return false;
    values = defaults;
    const size_t size = version == 1 ? 3 : values.size();
    for (size_t i = 0; i < size; ++i) {
        auto& value = values[i];
        if (!s.readDouble(value) || !std::isfinite(value) || value < 0. || value > 1.) return false;
    }
    return true;
}

// getState/setState run on the UI thread, including during processing. Send
// whole snapshots in both directions so a recall cannot split a tuning or
// be overwritten by automation from an older in-flight process call.
struct Snapshot {
    Parameters values = defaults;
    uint64 revision = 0;
};

// Single producer, single consumer. Each owns a private slot. Exchange the
// middle slot to publish or acquire the latest value, without a retry loop.
class StateTransfer {
  public:
    void publish(const Snapshot& value) noexcept {
        slots[writer] = value;
        writer = middle.exchange(writer | ready, std::memory_order_acq_rel) & ~ready;
    }
    const Snapshot* take() noexcept {
        if (!(middle.load(std::memory_order_acquire) & ready)) return nullptr;
        reader = middle.exchange(reader, std::memory_order_acq_rel) & ~ready;
        return &slots[reader];
    }

  private:
    static constexpr unsigned ready = 4;
    Snapshot slots[3];
    unsigned writer = 0, reader = 1;
    std::atomic<unsigned> middle{2};
};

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
        addAudioInput(STR16("Input"), SpeakerArr::kMono);
        addAudioOutput(STR16("Output"), SpeakerArr::kMono);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 ni, SpeakerArrangement* out,
                                          int32 no) override {
        if (ni != 1 || no != 1 || !in || !out || in[0] != out[0] ||
            (in[0] != SpeakerArr::kMono && in[0] != SpeakerArr::kStereo))
            return kResultFalse;
        const int count = in[0] == SpeakerArr::kStereo ? 2 : 1;
        std::unique_ptr<convturn::Stream> replacement;
        if (stream && count != channels) {
            replacement = prepare(processSetup.sampleRate, count);
            if (!replacement) return kResultFalse;
        }
        const auto result = AudioEffect::setBusArrangements(in, ni, out, no);
        if (result == kResultTrue) {
            if (replacement) stream = std::move(replacement);
            channels = count;
            notifySetup();
        }
        return result;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample32 || size == kSample64 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API connect(IConnectionPoint* other) override {
        const auto result = AudioEffect::connect(other);
        if (result == kResultOk) notifySetup();
        return result;
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        if (!std::isfinite(setup.sampleRate) || setup.sampleRate <= 0. ||
            setup.maxSamplesPerBlock <= 0 || canProcessSampleSize(setup.symbolicSampleSize) != kResultTrue) {
            stream.reset();
            notifySetup();
            return kResultFalse;
        }
        // Prepare the filters and both independent channel histories outside
        // process(). A changed setup starts a new clock, not a new preset.
        if (stream && processSetup.sampleRate == setup.sampleRate)
            stream->reset();
        else
            stream = prepare(setup.sampleRate, channels);
        const auto result = stream ? AudioEffect::setupProcessing(setup) : kResultFalse;
        if (result != kResultOk) stream.reset();
        notifySetup();
        return result;
    }
    tresult PLUGIN_API setActive(TBool enable) override {
        if (enable && stream) stream->reset();
        return AudioEffect::setActive(enable);
    }
    tresult PLUGIN_API setProcessing(TBool enable) override {
        if (enable && stream) stream->reset();
        return kResultOk;
    }
    uint32 PLUGIN_API getLatencySamples() override {
        return convturn::latencySamples(stream ? processSetup.sampleRate : convturn::sampleRate);
    }
    uint32 PLUGIN_API getTailSamples() override {
        return convturn::tailSamples(stream ? processSetup.sampleRate : convturn::sampleRate);
    }
    tresult PLUGIN_API setState(IBStream* stream) override {
        Parameters values{};
        if (!readState(stream, values)) return kResultFalse;
        project.values = values;
        ++project.revision;
        recalls.publish(project);
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override {
        if (!stream) return kResultFalse;
        if (auto* update = automation.take(); update && update->revision == project.revision)
            project = *update;
        IBStreamer s(stream, kLittleEndian);
        if (!s.writeInt32(magic) || !s.writeInt32(stateVersion)) return kResultFalse;
        for (double value : project.values)
            if (!s.writeDouble(value)) return kResultFalse;
        return kResultOk;
    }
    tresult PLUGIN_API process(ProcessData& d) override {
        if (auto* update = recalls.take()) audio = *update;
        Cursor controls[count]{};
        for (size_t j = 0; j < count; ++j)
            controls[j].value = audio.values[j];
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
        if (d.numSamples < 0) return kResultFalse;
        if (d.numSamples == 0 || (!d.numInputs && !d.numOutputs)) {
            // Parameter flush without advancing audio time.
            for (auto& c : controls)
                c.at(std::numeric_limits<int32>::max());
        } else if (!stream ||
                   d.symbolicSampleSize != processSetup.symbolicSampleSize || d.numInputs != 1 ||
                   !d.inputs || d.inputs[0].numChannels != channels || d.numOutputs != 1 || !d.outputs ||
                   d.outputs[0].numChannels != channels) {
            return kResultFalse;
        } else if (d.symbolicSampleSize == kSample32) {
            result = run(d, controls, d.inputs[0].channelBuffers32, d.outputs[0].channelBuffers32);
        } else {
            result = run(d, controls, d.inputs[0].channelBuffers64, d.outputs[0].channelBuffers64);
        }
        bool changed = false;
        for (size_t j = 0; j < count; ++j) {
            if (controls[j].left < 0 || audio.values[j] == controls[j].value) continue;
            audio.values[j] = controls[j].value;
            changed = true;
        }
        if (changed) automation.publish(audio);
        return result;
    }

  private:
    static std::unique_ptr<convturn::Stream> prepare(double hz, int count) noexcept {
        try {
            return std::make_unique<convturn::Stream>(hz, count);
        } catch (...) {
            return {};
        }
    }
    void notifySetup() {
#if CT_HAS_EDITOR
        // Only inactive setup / bus negotiation and connection events send
        // messages. No UI access in process() or setProcessing().
        if (getPeer()) {
            if (auto msg = owned(allocateMessage())) {
                if (!stream) {
                    msg->setMessageID(setupCleared);
                    sendMessage(msg);
                    return;
                }
                msg->setMessageID(rateMessage);
                auto* attrs = msg->getAttributes();
                if (attrs && attrs->setFloat(rateKey, processSetup.sampleRate) == kResultTrue &&
                    attrs->setInt(channelsKey, channels) == kResultTrue)
                    sendMessage(msg);
            }
        }
#endif
    }
    template <class T> tresult run(ProcessData& d, Cursor* controls, T** in, T** out) noexcept {
        if (!in || !out) return kResultFalse;
        const auto silent = d.inputs[0].silenceFlags;
        for (int ch = 0; ch < channels; ++ch)
            if (!out[ch] || (!in[ch] && !(silent & (1u << ch)))) return kResultFalse;
        uint64 outputSilent = (1u << channels) - 1;
        convturn::StreamControl command;
        int32 nextChange = 0;
        stream->beginBlock(d.numSamples);
        for (int32 i = 0; i < d.numSamples; ++i) {
            // Store discrete controls at their host sample. The adapter
            // latches them on the correct internal hop, including after SRC.
            if (i == nextChange) {
                nextChange = d.numSamples;
                auto step = [&](ParameterId id) {
                    auto& c = controls[id];
                    const int value = stepValue(id, c.at(i));
                    if (c.right >= 0) nextChange = std::min(nextChange, c.right);
                    return value;
                };
                command.mode = static_cast<convturn::Mode>(step(Auto));
                command.tuning = {.tonic = step(Tonic),
                                  .scale = static_cast<convturn::Scale>(step(NoteScale)),
                                  .strength = step(Strength) / 100.,
                                  .singingRetuneMs = double(step(SingingRetune)),
                                  .speechRetuneMs = double(step(SpeechRetune))};
                command.bypass = step(Bypass) != 0;
            }
            command.ratio = ratio(controls[Pitch].at(i, true));
            // Capture every channel before writing any output. Silent buses
            // still advance the engines and may have delayed audio to emit.
            double frame[2]{};
            for (int ch = 0; ch < channels; ++ch) {
                const double x = (silent & (1u << ch)) ? 0. : in[ch][i];
                frame[ch] = std::isfinite(x) ? x : 0.;
            }
            if (!stream->push(frame, command)) return kResultFalse;
            for (int ch = 0; ch < channels; ++ch) {
                T sample = static_cast<T>(frame[ch]);
                if (!std::isfinite(sample)) sample = 0;
                out[ch][i] = sample;
                if (sample != 0) outputSilent &= ~(uint64(1) << ch);
            }
        }
        d.outputs[0].silenceFlags = outputSilent;
        return kResultOk;
    }
    std::unique_ptr<convturn::Stream> stream;
    int channels = 1;
    Snapshot project, audio;
    StateTransfer recalls, automation;
};

// The editor displays semitones while automation remains linear in ratio.
class PitchParameter final : public RangeParameter {
  public:
    PitchParameter()
        : RangeParameter(STR16("Pitch"), Pitch, STR16("st"), 12. * std::log2(.8),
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

// The SDK's default FromNormalized uses equal-width bins. Use the same
// nearest-step mapping as the processor when the host supplies off-grid values.
class Choice final : public StringListParameter {
  public:
    template <size_t N>
    Choice(const TChar* title, ParameterId id, const char* const (&names)[N])
        : StringListParameter(title, id, nullptr, ParameterInfo::kCanAutomate | ParameterInfo::kIsList) {
        for (auto name : names) {
            String128 text{};
            UString(text, 128).fromAscii(name);
            appendString(text);
        }
    }
    ParamValue toPlain(ParamValue n) const override { return stepValue(info.id, n); }
    bool fromString(const TChar* text, ParamValue& n) const override {
        // Accept the original generic editor labels as input. Their times
        // were descriptions, never a request to overwrite a Retune lane.
        if (info.id == Auto) {
            if (strcmp16(text, STR16("Singing (14 ms)")) == 0) {
                n = .5;
                return true;
            }
            if (strcmp16(text, STR16("Speech (80 ms)")) == 0) {
                n = 1.;
                return true;
            }
        }
        return StringListParameter::fromString(text, n);
    }
};

class BypassParameter final : public Parameter {
  public:
    BypassParameter()
        : Parameter(STR16("Bypass"), Bypass, nullptr, 0., 1,
                    ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass) {}
    ParamValue toPlain(ParamValue n) const override { return stepValue(Bypass, n); }
    void toString(ParamValue n, String128 text) const override {
        // The SDK treats exactly 0.5 as Off. Use the processor's inclusive edge.
        Parameter::toString(toPlain(n), text);
    }
    bool fromString(const TChar* text, ParamValue& n) const override {
        if (strcmp16(text, STR16("Off")) == 0)
            n = 0.;
        else if (strcmp16(text, STR16("On")) == 0)
            n = 1.;
        else
            return Parameter::fromString(text, n);
        return true;
    }
};

class IntegerParameter final : public RangeParameter {
  public:
    IntegerParameter(const TChar* title, ParameterId id, const TChar* unit)
        : RangeParameter(title, id, unit, 0., steps[id], stepValue(id, defaults[id]), steps[id]) {}
    ParamValue toPlain(ParamValue n) const override { return stepValue(info.id, n); }
    ParamValue toNormalized(ParamValue value) const override {
        return std::round(std::clamp(value, 0., getMax())) / getMax();
    }
};

#if CT_HAS_EDITOR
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
        constexpr const char* modes[]{"Manual", "Singing", "Speech"};
        parameters.addParameter(new Choice(STR16("Auto"), Auto, modes));
        parameters.addParameter(new BypassParameter);
        parameters.addParameter(
            new IntegerParameter(STR16("Singing Retune"), SingingRetune, STR16("ms")));
        parameters.addParameter(new IntegerParameter(STR16("Speech Retune"), SpeechRetune, STR16("ms")));
        parameters.addParameter(new Choice(STR16("Key"), Tonic, keyNames));
        parameters.addParameter(new Choice(STR16("Scale"), NoteScale, scaleNames));
        parameters.addParameter(new IntegerParameter(STR16("Strength"), Strength, STR16("%")));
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
