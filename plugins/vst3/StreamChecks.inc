// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Black-box checks against the loaded processor. No second resampler is used.
namespace streams {
void verifyLayout(IComponent& component, IAudioProcessor& processor, int channels) {
    const auto a = channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo;
    for (auto dir : {kInput, kOutput}) {
        BusInfo info{};
        SpeakerArrangement actual{};
        require(component.getBusCount(kAudio, dir) == 1 &&
                    component.getBusInfo(kAudio, dir, 0, info) == kResultTrue &&
                    info.channelCount == channels &&
                    processor.getBusArrangement(dir, 0, actual) == kResultTrue && actual == a,
                "bus info and arrangement disagree");
    }
}

void layout(IComponent& component, IAudioProcessor& processor, int channels) {
    auto a = channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo;
    require(processor.setBusArrangements(&a, 1, &a, 1) == kResultTrue, "set matched bus layout");
    verifyLayout(component, processor, channels);
}

void checkFormats(IComponent& component, IAudioProcessor& processor) {
    verifyLayout(component, processor, 1);
    SpeakerArrangement mono[]{SpeakerArr::kMono, SpeakerArr::kMono};
    SpeakerArrangement stereo = SpeakerArr::kStereo, surround = SpeakerArr::k51;
    layout(component, processor, 2);
    require(processor.setBusArrangements(mono, 1, &stereo, 1) == kResultFalse &&
                processor.setBusArrangements(&stereo, 1, mono, 1) == kResultFalse &&
                processor.setBusArrangements(&surround, 1, &surround, 1) == kResultFalse &&
                processor.setBusArrangements(mono, 2, mono, 2) == kResultFalse &&
                processor.setBusArrangements(nullptr, 0, nullptr, 0) == kResultFalse,
            "accepted mismatched, extra or missing audio bus");
    verifyLayout(component, processor, 2);
    layout(component, processor, 1);
    for (double rate : {-1., 0., std::numeric_limits<double>::quiet_NaN(),
                        std::numeric_limits<double>::infinity()}) {
        ProcessSetup bad{kRealtime, kSample32, H, rate};
        require(processor.setupProcessing(bad) == kResultFalse, "invalid sample rate");
    }
    ProcessSetup badSize{kRealtime, kSample64, 0, sr}, badFormat{kRealtime, -1, H, sr};
    require(processor.setupProcessing(badSize) == kResultFalse &&
                processor.setupProcessing(badFormat) == kResultFalse,
            "invalid buffer size or sample format");
    std::puts("default=mono stereo=pass mono=pass mismatched=reject invalidRate=reject invalidSetup=reject");
}

enum class Pattern { Fixed, Offset, Mixed };
enum class Control { Up, Down, Change, Zero, Jump };

int chunk(Pattern pattern, int index) {
    constexpr int mixed[]{1, 17, 64, 64, 127, 3, 255, 256, 128, 511, 13, 512};
    if (pattern == Pattern::Mixed) return mixed[index % std::size(mixed)];
    if (pattern == Pattern::Offset) return index ? 128 : 1;
    return 256;
}

bool masked(int i, int n) {
    return i == 0 || (i >= n / 3 - 1 && i < n / 2 + 1) || i == n - 1;
}

Parameters automation(Control which, int i, int n) {
    Parameters p = defaults;
    if (which == Control::Zero) {
        p[Auto] = .5;
        p[Strength] = 0.;
    } else if (which == Control::Change) {
        p = autoPoints(i);
        p[Pitch] = control({"ramp", 0, Mode::Manual, true}, i);
        p[Auto] = i < n / 4 ? 0. : i < n / 2 ? .5 : i < 3 * n / 4 ? 1. : 0.;
        if (i >= n / 3 && i < n / 2) p[Strength] = i % 512 < H ? .01 : 0.;
    } else {
        p[Pitch] = control({"fixed", which == Control::Up ? 1 : -1, Mode::Manual}, i);
    }
    return p;
}

template <class T> struct Probe {
    using Wave = std::vector<T>;
    using Frames = std::array<Wave, 2>;
    IComponent& component;
    IAudioProcessor& processor;
    const int rate, delay, tail, n;
    int channels = 0, longest = 0;
    static constexpr int format = std::is_same_v<T, float> ? kSample32 : kSample64;

    void start(int width) {
        // Reuse the same instance across changes of rate, layout and precision.
        MemoryStream before, after;
        require(component.getState(&before) == kResultTrue, "capture before setup");
        layout(component, processor, width);
        channels = width;
        ProcessSetup setup{kRealtime, format, 512, double(rate)};
        require(processor.setupProcessing(setup) == kResultTrue &&
                    int(processor.getLatencySamples()) == delay && int(processor.getTailSamples()) == tail,
                "rate-specific setup, PDC or tail");
        require(component.setActive(true) == kResultTrue, "stream activation");
        require(component.getState(&after) == kResultTrue && before.getSize() == 72 &&
                    after.getSize() == 72 && !std::memcmp(before.getData(), after.getData(), 72),
                "setup changed project parameters");
    }
    void stop() {
        require(component.setActive(false) == kResultTrue, "stream deactivation");
    }
    void process(Frames& in, Frames& out, int start, int size, uint64 silence,
                 ParameterChanges* changes, bool inPlace) {
        T* x[]{in[0].data() + start, channels == 2 ? in[1].data() + start : nullptr};
        T* y[]{out[0].data() + start, channels == 2 ? out[1].data() + start : nullptr};
        AudioBusBuffers input, output;
        input.numChannels = output.numChannels = channels;
        input.silenceFlags = silence;
        if constexpr (format == kSample32) {
            input.channelBuffers32 = x;
            output.channelBuffers32 = inPlace ? x : y;
        } else {
            input.channelBuffers64 = x;
            output.channelBuffers64 = inPlace ? x : y;
        }
        ProcessData data;
        data.symbolicSampleSize = format;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &input;
        data.outputs = &output;
        data.numSamples = size;
        data.inputParameterChanges = changes;
        Audit::watching = true;
        const auto result = processor.process(data);
        Audit::watching = false;
        ++Audit::callbacks;
        require(result == kResultTrue, "stream process");
        for (int c = 0; c < channels; ++c) {
            if (inPlace) std::copy_n(x[c], size, y[c]);
            const bool quiet = std::all_of(y[c], y[c] + size, [](T t) { return t == 0; });
            require(bool(output.silenceFlags & (1u << c)) == quiet, "per-channel silence flag");
        }
    }
    Frames render(const Wave& left, const Wave& right, Control mode, Pattern pattern,
                  bool inPlace = false, bool hot = false) {
        const int end = n + tail + 1024;
        const uint64 silent = (left.empty() ? 1u : 0u) | (channels == 2 && right.empty() ? 2u : 0u);
        Frames in{left, right}, out;
        for (int c = 0; c < channels; ++c) {
            // Deliberately poison a channel marked silent to catch accidental reads.
            in[c].resize(end, in[c].empty() ? T(.875) : T(0));
            out[c].assign(end, std::numeric_limits<T>::quiet_NaN());
        }
        require(processor.setProcessing(true) == kResultTrue, "stream start");
        for (int pos = 0, j = 0; pos < end; ++j) {
            const int size = std::min(chunk(pattern, j), end - pos);
            ParameterChanges q(count);
            for (int k = 0; k < size; ++k) {
                int i = pos + k;
                if (!i || (mode == Control::Change && i < n) ||
                    (mode == Control::Jump && (i == n / 2 - 1 || i == n / 2))) {
                    const auto lane = [&](int sample) {
                        if (mode != Control::Jump) return automation(mode, sample, n);
                        const bool up = (sample < n / 2) == (format == kSample64);
                        return automation(up ? Control::Up : Control::Down, sample, n);
                    };
                    const auto p = lane(i), last = i ? lane(i - 1) : p;
                    for (ParamID id = 0; id < count; ++id)
                        if (id != Bypass && (!i || id == Pitch || p[id] != last[id]))
                            point(q, id, k, p[id]);
                }
                if (!i || (hot && masked(i, n) != masked(i - 1, n)))
                    point(q, Bypass, k, hot && masked(i, n) ? .5 : .499999);
            }
            const uint64 mask = pos >= n ? (1u << channels) - 1u : silent;
            process(in, out, pos, size, mask, &q, inPlace);
            pos += size;
        }
        require(processor.setProcessing(false) == kResultTrue, "stream pause");
        for (int c = 0; c < channels; ++c) {
            auto& y = out[c];
            require(std::all_of(y.begin(), y.end(), [](T v) { return std::isfinite(v); }),
                    "unwritten or nonfinite stream output");
            auto last = std::find_if(y.rbegin(), y.rend(), [](T v) { return v != 0; });
            if (last != y.rend()) {
                const auto flush = end - n - int(last - y.rbegin());
                longest = std::max(longest, flush);
                require(flush <= tail, "audio beyond reported tail");
            }
            if (silent & (1u << c)) require(last == y.rend(), "signal leaked into silent channel");
        }
        return out;
    }

    void dirtyRestart() {
        // Stop with a full wet/dry queue and an incomplete hop, then restart
        // without setupProcessing or reactivation. No stale output may remain.
        require(processor.setProcessing(true) == kResultTrue, "dirty stream start");
        flush(processor, .75, 0., 1.);
        Frames x, y;
        for (int c = 0; c < channels; ++c) {
            x[c].assign(256, T(.25));
            y[c].resize(256);
        }
        for (int j = 0; j < 4; ++j)
            process(x, y, 0, 255, 0, nullptr, false);
        require(y[0][254] == T(.25) && processor.setProcessing(false) == kResultTrue,
                "dirty stream not primed");
        render({}, {}, Control::Up, Pattern::Mixed, true);
    }
};

template <class T>
double amplitude(const std::vector<T>& y, int start, int length, int rate, double hz) {
    std::complex<double> coeff{};
    for (int i = 0; i < length; ++i) {
        const double w = .5 - .5 * std::cos(tau * i / length);
        coeff += w * double(y[start + i]) * std::polar(1., -tau * hz * i / rate);
    }
    return std::abs(coeff) * 4. / length;
}

struct Rate {
    int hz, delay, tail;
};

template <class T>
void testRate(IComponent& component, IAudioProcessor& processor, Rate spec) {
    const auto [rate, delay, tail] = spec;
    const bool supported = convturn::supportedRate(rate);
    const auto calls = Audit::callbacks;
    const int n = supported ? int((80 * H + 244) * (rate / double(sr))) : 4097;
    using Wave = std::vector<T>;
    Wave x(n), half(n), inverted(n);
    for (int i = 0; i < n; ++i) {
        const double t = tau * f0 * i / rate;
        x[i] = T(.32 * std::sin(t + .31) + .09 * std::cos(2 * t - .8) + .05 * std::sin(3 * t));
        half[i] = T(.5) * x[i];
        inverted[i] = -x[i];
    }
    auto compare = [&](const Wave& output, const Wave& dry, const Wave& wet, bool hot = false) {
        for (int i = 0; i < int(output.size()); ++i) {
            const int source = i - delay;
            const T delayed = source >= 0 && source < n ? dry[source] : T(0);
            const T expected = wet.empty() || (hot && masked(source, n)) ? delayed : wet[i];
            if (output[i] != expected) {
                std::fprintf(stderr, "stream index=%d source=%d expected=%a actual=%a\n",
                             i, source, double(expected), double(output[i]));
                throw std::runtime_error("stream sample mismatch");
            }
        }
    };
    constexpr int shift = std::is_same_v<T, float> ? -1 : 1;
    constexpr auto pitch = shift < 0 ? Control::Down : Control::Up;
    const double target = f0 * std::exp2(shift / 12.);
    Probe<T> p{component, processor, rate, delay, tail, n};
    std::printf("stream hz=%d f%d shift=%+d channels=1,2 pdc=%d tail=%d n=%d ", rate,
                int(sizeof(T) * 8), shift, delay, tail, n);
    std::fflush(stdout);
    require(convturn::latencySamples(rate) == delay && convturn::tailSamples(rate) == tail,
            "changed delay contract");
    p.start(1);
    auto mono = p.render(x, {}, pitch, Pattern::Fixed)[0];
    auto right = p.render(half, {}, pitch, Pattern::Offset)[0];
    auto negative = p.render(inverted, {}, pitch, Pattern::Mixed)[0];
    compare(p.render(x, {}, Control::Zero, Pattern::Mixed, true)[0], x, {});
    if (supported) {
        const int length = rate * 3 / 10;
        auto measure = [&](const Wave& y) {
            const int start = n + delay - length;
            const double a = amplitude(y, start, length, rate, target);
            const double b = amplitude(y, start, length, rate, f0);
            require(a > .05 && a > 3. * b, "stream target pitch not dominant");
            return a;
        };
        const double a = measure(mono), b = measure(right);
        const double balance = 20. * std::log10(a / b);
        // Target-bin balance on this fixed 2:1, single-voice fixture only.
        require(std::abs(balance - 20. * std::log10(2.)) < .1, "pan changed by 0.1 dB or more");
        std::printf("targetHz=%.5f targetAmp=%.5f originalAmp=%.5f balanceDb=%.5f ", target, a,
                    amplitude(mono, n + delay - length, length, rate, f0), balance);
        measure(negative);
        // Two adjacent host breakpoints specify a step without a ramp to the left.
        auto jump = p.render(x, {}, Control::Jump, Pattern::Mixed, true)[0];
        require(std::equal(jump.begin(), jump.begin() + delay + n / 2, mono.begin()) &&
                    jump != mono, "future manual pitch step changed prefix or had no effect");
    } else {
        compare(mono, x, {});
        compare(right, half, {});
        compare(negative, inverted, {});
    }
    p.dirtyRestart();
    p.stop();
    p.start(2);
    auto dual = p.render(x, x, pitch, Pattern::Offset);
    compare(dual[0], x, mono);
    compare(dual[1], x, mono);
    auto pan = p.render(x, half, pitch, Pattern::Mixed, true);
    compare(pan[0], x, mono);
    compare(pan[1], half, right);
    auto anti = p.render(x, inverted, pitch, Pattern::Mixed);
    compare(anti[0], x, mono);
    compare(anti[1], inverted, negative);
    compare(p.render(x, {}, pitch, Pattern::Offset, true)[0], x, mono);
    compare(p.render({}, x, pitch, Pattern::Mixed)[1], x, mono);
    auto bypass = p.render(x, half, pitch, Pattern::Mixed, true, true);
    compare(bypass[0], x, mono, true);
    compare(bypass[1], half, right, true);
    auto wet = p.render(x, half, Control::Change, Pattern::Fixed);
    auto mixed = p.render(x, half, Control::Change, Pattern::Mixed, true, true);
    compare(mixed[0], x, wet[0], true);
    compare(mixed[1], half, wet[1], true);
    if (!supported) {
        compare(wet[0], x, {});
        compare(wet[1], half, {});
    }
    p.dirtyRestart();
    p.stop();
    std::printf("lastTail=%d guard=1024 calls=%zu %s layout=pass inPlace=pass "
                "stereoVsMono=exact activeBypass=exact reset=pass\n",
                p.longest, Audit::callbacks - calls, supported ? "pitch=pass" : "fallback=exact");
}

void check(IComponent& component, IAudioProcessor& processor) {
    const auto before = Audit::callbacks;
    for (auto rate : {Rate{44100, 364, 503}, Rate{48000, 256, 268}, Rate{88200, 706, 963},
                      Rate{96000, 768, 1048}, Rate{32000, 256, 256}, Rate{192000, 256, 256}}) {
        testRate<double>(component, processor, rate);
        testRate<float>(component, processor, rate);
    }
    layout(component, processor, 1);
    std::printf("stream checks rates=4 fallback=2 widths=2 formats=2 calls=%zu\n",
                Audit::callbacks - before);
}
} // namespace streams
