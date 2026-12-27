// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Local, headless VST3 probe. The effect is instantiated from a .vst3 bundle.
// The statically linked native Engine is only used to compute the reference.
#include "ids.hpp"
#include <convturn/Engine.hpp>
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#if defined(__APPLE__)
#include <dlfcn.h>
#endif
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <thread>
#else
#include <pthread.h>
#endif
#include <numbers>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace ctplugin;
using convturn::Mode;
using Clock = std::chrono::steady_clock;
constexpr int H = convturn::blockSize, sr = convturn::sampleRate;
constexpr double tau = 2 * std::numbers::pi, f0 = 221.;
void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
// Optional, process-local macOS allocation audit. Only the host owns the
// probe, and only the current thread is counted inside measured callbacks.
struct Audit {
    static inline bool watching = false;
    static inline size_t events = 0, allocations = 0, frees = 0, callbacks = 0;
#if defined(__APPLE__)
    using Logger = void (*)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
    Logger* hook = nullptr;
    static inline pthread_t owner{};
    static void record(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
        if (pthread_self() != owner || !watching) return;
        ++events;
        if (type & 2u) ++allocations;
        if (type & 4u) ++frees;
    }
    void install() {
        auto* p = reinterpret_cast<Logger*>(dlsym(RTLD_DEFAULT, "malloc_logger"));
        require(p && !*p, "malloc_logger unavailable or busy");
        owner = pthread_self();
        hook = p;
        *hook = record;
        watching = true;
        auto volatile allocation = std::malloc(1003);
        std::free(allocation);
        watching = false;
        std::printf("probe_control allocations=%zu frees=%zu\n", allocations, frees);
        require(allocations > 0 && frees > 0, "malloc/free positive control");
        events = allocations = frees = 0;
    }
    ~Audit() {
        if (hook) *hook = nullptr;
    }
#else
    void install() { throw std::runtime_error("--audit requires macOS malloc_logger"); }
#endif
};
void point(ParameterChanges& q, ParamID id, int32 offset, double value) {
    int32 index;
    auto* points = q.addParameterData(id, index);
    require(points && points->addPoint(offset, value, index) == kResultOk, "add automation point");
}
void flush(IAudioProcessor& processor, double pitch, double mode, double bypass) {
    ParameterChanges changes(3);
    point(changes, Pitch, 0, pitch);
    point(changes, Auto, 0, mode);
    point(changes, Bypass, 0, bypass);
    ProcessData d;
    d.inputParameterChanges = &changes;
    require(processor.process(d) == kResultOk, "parameter flush");
}
void checkController(IComponent& component, IAudioProcessor& processor, IEditController& ctl) {
    require(ctl.getParameterCount() == 3, "three generic parameters");
    for (int i = 0; i < 3; ++i) {
        ParameterInfo info{};
        require(ctl.getParameterInfo(i, info) == kResultTrue && info.id == ParamID(i), "parameter ID");
        require((info.flags & ParameterInfo::kCanAutomate) != 0, "automatable");
        require(i != 2 || (info.flags & ParameterInfo::kIsBypass), "bypass flag");
        require(info.stepCount == (i == 0 ? 0 : i == 1 ? 2 : 1), "step count");
    }
    for (double st : {-1., 0., 1.}) {
        double v = ctl.plainParamToNormalized(Pitch, st);
        require(std::abs(ctl.normalizedParamToPlain(Pitch, v) - st) < 1e-12, "pitch plain conversion");
        String128 text{};
        double back{};
        require(ctl.getParamStringByValue(Pitch, v, text) == kResultTrue &&
                    ctl.getParamValueByString(Pitch, text, back) == kResultTrue &&
                    std::abs(back - v) < 1e-8,
                "pitch string conversion");
    }
    flush(processor, .375, .5, 1.);
    MemoryStream saved;
    require(component.getState(&saved) == kResultTrue, "save");
    flush(processor, .625, 1., 0.);
    saved.seek(0, IBStream::kIBSeekSet, nullptr);
    require(component.setState(&saved) == kResultTrue, "restore processor parameters");
    MemoryStream check;
    require(component.getState(&check) == kResultTrue, "save restored");
    check.seek(0, IBStream::kIBSeekSet, nullptr);
    require(ctl.setComponentState(&check) == kResultTrue, "sync controller");
    require(ctl.getParamNormalized(Pitch) == .375 && ctl.getParamNormalized(Auto) == .5 &&
                ctl.getParamNormalized(Bypass) == 1.,
            "round-trip parameter values");
    MemoryStream invalid;
    require(component.setState(&invalid) != kResultTrue, "reject truncated state");
    std::puts("generic_parameters=3 semitone_roundtrip=pass flush=pass state_roundtrip=pass "
              "truncated_state=reject");
}

struct Test {
    const char* name;
    int transpose;
    Mode mode;
    bool automate = false;
    bool inPlace = false;
    bool bypass = false;
    bool modeSwitch = false;
};
double modeValue(Mode m) {
    return m == Mode::Manual ? 0. : m == Mode::Singing ? .5 : 1.;
}
Mode activeMode(const Test& test, int i) {
    if (!test.modeSwitch) return test.mode;
    return i < 13 * H + 101  ? Mode::Manual
           : i < 32 * H + 77 ? Mode::Singing
           : i < 60 * H      ? Mode::Speech
                             : Mode::Manual;
}
bool isDry(const Test& test, int i) {
    return test.bypass || (test.automate && ((i >= 11 * H + 37 && i < 19 * H + 121) ||
                                             (i >= 53 * H - 1 && i < 53 * H + 1)));
}
double control(const Test& test, int i) {
    if (!test.automate) return .5 + (std::exp2(test.transpose / 12.) - 1.) / .4;
    // Slopes and knots are exactly representable in binary. This distinguishes
    // interpolation mistakes from rounding differences between host partitions.
    const int a = i % (16 * H);
    if (a < 8 * H) return double(a) / (8 * H);
    return 1. - double(a - 8 * H) / (8 * H);
}
template <class T> double tone(const std::vector<T>& y, double f) {
    constexpr int length = 64 * H;
    std::complex<double> coeff{};
    for (int i = 0; i < length; ++i) {
        const double w = .5 - .5 * std::cos(tau * i / length);
        coeff += w * double(y[y.size() - length + i]) * std::polar(1., -tau * f * i / sr);
    }
    return std::abs(coeff) * 4. / length;
}
template <class T>
void run(IComponent& component, IAudioProcessor& processor, const Test& test,
         const std::vector<int>& chunks, const std::vector<double>& material = {}) {
    const int n = material.empty() ? 112 * H : int((material.size() + H - 1) / H) * H;
    std::vector<T> source(n + H), output(n + H), expected(n + H);
    for (int i = 0; i < n; ++i) {
        const double t = tau * f0 * i / sr;
        source[i] = T(material.empty() ? .32 * std::sin(t + .31) + .09 * std::cos(2 * t - .8) +
                                             .05 * std::sin(3 * t) + .017 * std::cos(17 * t) +
                                             .023 * std::sin(18 * t) + .027 * std::sin(19 * t) +
                                             .019 * std::cos(20 * t) + .013 * std::cos(21 * t) +
                                             .009 * std::sin(22 * t) + .007 * std::sin(23 * t)
                      : i < int(material.size()) ? material[i]
                                                 : 0.);
    }
    const int largest = *std::max_element(chunks.begin(), chunks.end());
    constexpr int format = std::is_same_v<T, float> ? kSample32 : kSample64;
    ProcessSetup setup{kRealtime, format, largest, sr};
    require(processor.setupProcessing(setup) == kResultTrue, "48 kHz setup");
    require(processor.getLatencySamples() == H && processor.getTailSamples() >= H,
            "reported latency/tail");
    require(component.setActive(true) == kResultTrue, "activate");
    require(processor.setProcessing(true) == kResultTrue, "start");
    std::vector<double> times;
    int overruns = 0, overFrame = 0;
    if (test.inPlace) output = source;
    for (int start = 0, j = 0; start < n + H; ++j) {
        const int countNow = std::min(chunks[j % chunks.size()], n + H - start);
        auto* dst = output.data() + start;
        auto* src = test.inPlace ? dst : source.data() + start;
        AudioBusBuffers in, out;
        in.numChannels = out.numChannels = 1;
        if constexpr (format == kSample32) {
            in.channelBuffers32 = &src;
            out.channelBuffers32 = &dst;
        } else {
            in.channelBuffers64 = &src;
            out.channelBuffers64 = &dst;
        }
        if (start >= n) in.silenceFlags = 1;
        ParameterChanges points(3);
        for (int i = 0; i < countNow; ++i) {
            const int k = start + i;
            if (!k || (test.automate && (i == countNow - 1 || k % (8 * H) == 0)))
                point(points, Pitch, i, control(test, k));
            if (!k || isDry(test, k) != isDry(test, k - 1))
                point(points, Bypass, i, isDry(test, k) ? 1. : 0.);
            if (!k || activeMode(test, k) != activeMode(test, k - 1))
                point(points, Auto, i, modeValue(activeMode(test, k)));
        }
        ProcessData data;
        data.symbolicSampleSize = format;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &out;
        data.numSamples = countNow;
        data.inputParameterChanges = &points;
        auto before = Clock::now();
        Audit::watching = true;
        const auto rv = processor.process(data);
        Audit::watching = false;
        ++Audit::callbacks;
        double ms = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
        times.push_back(ms);
        overruns += ms > countNow * 1000. / sr;
        overFrame += ms > H * 1000. / sr;
        require(rv == kResultOk, "plugin process");
        bool silent = true;
        for (int i = 0; i < countNow; ++i)
            silent = silent && dst[i] == 0;
        require(bool(out.silenceFlags & 1u) == silent, "output silence flag");
        start += countNow;
    }
    // Leave a full frame of delayed dry samples and one new input sample
    // pending. This prevents a false reset pass due to an already drained FIFO.
    flush(processor, .5, 0., 1.);
    std::vector<T> dirty(largest);
    T* ptr = dirty.data();
    AudioBusBuffers dirtyBus;
    dirtyBus.numChannels = 1;
    if constexpr (format == kSample32)
        dirtyBus.channelBuffers32 = &ptr;
    else
        dirtyBus.channelBuffers64 = &ptr;
    ProcessData dirtyData;
    dirtyData.symbolicSampleSize = format;
    dirtyData.numInputs = dirtyData.numOutputs = 1;
    dirtyData.inputs = dirtyData.outputs = &dirtyBus;
    for (int left = H + 1; left > 0;) {
        std::fill(dirty.begin(), dirty.end(), T(.25));
        dirtyBus.silenceFlags = 0;
        dirtyData.numSamples = std::min(left, largest);
        require(processor.process(dirtyData) == kResultOk, "dirty delay line");
        left -= dirtyData.numSamples;
    }
    require(dirty[dirtyData.numSamples - 1] == T(.25), "delay line primed");
    // An immediate processing restart must clear pending delivery and partial input.
    require(processor.setProcessing(false) == kResultTrue &&
                processor.setProcessing(true) == kResultTrue,
            "restart");
    std::vector<T> zeros(largest, T(.5));
    auto* buffer = zeros.data();
    AudioBusBuffers io;
    io.numChannels = 1;
    io.silenceFlags = 1;
    if constexpr (format == kSample32)
        io.channelBuffers32 = &buffer;
    else
        io.channelBuffers64 = &buffer;
    ProcessData silence;
    silence.symbolicSampleSize = format;
    silence.numInputs = silence.numOutputs = 1;
    silence.inputs = silence.outputs = &io;
    silence.numSamples = largest;
    require(processor.process(silence) == kResultOk && io.silenceFlags == 1 &&
                std::all_of(zeros.begin(), zeros.end(), [](T v) { return v == 0; }),
            "reset / silence flag");
    require(processor.setProcessing(false) == kResultTrue && component.setActive(false) == kResultTrue,
            "stop");
    // Compute the reference afterwards so the first plugin call stays cold.
    convturn::Engine reference;
    for (int start = 0; start < n; start += H) {
        std::array<double, H> x{}, r{}, y{};
        for (int i = 0; i < H; ++i) {
            x[i] = source[start + i];
            r[i] = 1. + .4 * (control(test, start + i) - .5);
        }
        require(reference.process(x.data(), y.data(), r.data(), activeMode(test, start), false),
                "native reference");
        for (int i = 0; i < H; ++i)
            expected[start + i + H] = isDry(test, start + i) ? source[start + i] : T(y[i]);
    }

    double peak = 0., wet = 0.;
    for (int i = 0; i < n + H; ++i) {
        require(std::isfinite(output[i]) && std::isfinite(expected[i]), "finite output");
        peak = std::max(peak, std::abs(double(output[i]) - double(expected[i])));
        if (i >= H) wet = std::max(wet, std::abs(double(output[i]) - double(source[i - H])));
    }
    std::sort(times.begin(), times.end());
    auto q = [&](double p) { return times[size_t(std::ceil(p * times.size())) - 1]; };
    std::printf("%s f%d block=%s n=%d calls=%zu inPlace=%d peakError=%.3g wetDryPeak=%.6g "
                "ms(p50,p95,p99,max)=%.5g,%.5g,%.5g,%.5g overHost=%d over5.333=%d",
                test.name, int(sizeof(T) * 8),
                chunks.size() > 1 ? "var" : std::to_string(largest).c_str(), n, times.size(),
                int(test.inPlace), peak, wet, q(.5), q(.95), q(.99), times.back(), overruns, overFrame);
    if (material.empty() && !test.automate && test.transpose && !test.bypass &&
        test.mode == Mode::Manual && !test.modeSwitch) {
        const double target = f0 * std::exp2(test.transpose / 12.);
        const double a = tone(output, target), b = tone(output, f0);
        std::printf(" targetHz=%.6f targetAmp=%.6g originalAmp=%.6g\n", target, a, b);
        require(a > .05 && a > 3 * b, "target pitch not dominant");
    } else
        std::puts("");
    require(peak == 0., "bundle vs native reference mismatch");
    if (test.bypass ||
        (!test.transpose && !test.automate && test.mode == Mode::Manual && !test.modeSwitch))
        require(wet == 0., "dry mismatch");
    else
        require(wet > 1.e-6, "unexpected dry output");
}

// Exercise a newly created audio thread with a smaller stack than the
// command-line runner. Host lifecycle and memory preparation stay on main.
struct Worker {
    IAudioProcessor* processor;
    std::array<double, 64 * H> input{};
    std::array<double, 64 * H> output{};
    bool ok = false;
    static void* work(void* payload) noexcept {
        auto& self = *static_cast<Worker*>(payload);
        AudioBusBuffers in, out;
        in.numChannels = out.numChannels = 1;
        ProcessData data;
        data.symbolicSampleSize = kSample64;
        data.numSamples = H;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &out;
        if (self.processor->setProcessing(true) != kResultTrue) return nullptr;
        for (int frame = 0; frame < 64; ++frame) {
            auto* x = self.input.data() + frame * H;
            auto* y = self.output.data() + frame * H;
            in.channelBuffers64 = &x;
            out.channelBuffers64 = &y;
            if (self.processor->process(data) != kResultTrue) return nullptr;
        }
        self.ok = self.processor->setProcessing(false) == kResultTrue;
        return nullptr;
    }
};
void checkWorker(IComponent& component, IAudioProcessor& processor) {
    ProcessSetup setup{kRealtime, kSample64, H, sr};
    require(processor.setupProcessing(setup) == kResultTrue && component.setActive(true) == kResultTrue,
            "audio thread setup");
    flush(processor, .75, 0., 0.);
    auto worker = std::make_unique<Worker>();
    worker->processor = &processor;
    for (size_t i = 0; i < worker->input.size(); ++i) {
        const double t = tau * 74.5 * i / sr;
        worker->input[i] =
            .23 * std::sin(t) + .17 * std::cos(2 * t) + .025 * std::sin(3 * t) + .01 * std::cos(55 * t);
    }
#ifdef _WIN32
    std::thread(Worker::work, worker.get()).join();
    require(worker->ok, "audio thread");
#else
    pthread_attr_t attr;
    pthread_t thread;
    require(!pthread_attr_init(&attr) && !pthread_attr_setstacksize(&attr, 512 * 1024), "512 KiB stack");
    const int created = pthread_create(&thread, &attr, Worker::work, worker.get());
    pthread_attr_destroy(&attr);
    require(!created && !pthread_join(thread, nullptr) && worker->ok, "audio thread");
#endif
    require(component.setActive(false) == kResultTrue, "audio thread teardown");
    require(std::all_of(worker->output.begin(), worker->output.begin() + H,
                        [](double sample) { return sample == 0; }),
            "worker initial silence");
    convturn::Engine reference;
    std::array<double, H> r, y{};
    r.fill(1.1);
    for (int frame = 0; frame < 63; ++frame) {
        require(reference.process(worker->input.data() + frame * H, y.data(), r.data()),
                "worker reference");
        require(std::equal(y.begin(), y.end(), worker->output.data() + (frame + 1) * H),
                "worker comparison");
    }
    std::puts("worker calls=64 lowHz=74.5 ratio=1.1 parity=pass");
}

int main(int argc, char** argv) try {
    require(argc == 2 || argc == 3,
            "ct_vst_host path/to/ConvTurnRT.vst3 [--audit|--voice=singing|--voice=speech]");
    const auto utf8 = std::filesystem::canonical(argv[1]).u8string();
    const std::string path(utf8.begin(), utf8.end());
    std::string error;
    auto module = VST3::Hosting::Module::create(path, error);
    require(bool(module), error.c_str());
    const auto& factory = module->getFactory();
    auto host = owned(new HostApplication);
    factory.setHostContext(host);
    auto component = factory.createInstance<IComponent>(VST3::UID::fromTUID(processorId));
    require(component && component->initialize(host) == kResultOk, "initialize processor");
    FUnknownPtr<IAudioProcessor> processor(component);
    require(processor, "query audio processor");
    TUID cid{};
    require(component->getControllerClassId(cid) == kResultTrue, "controller ID");
    auto ctl = factory.createInstance<IEditController>(VST3::UID(cid));
    require(ctl && ctl->initialize(host) == kResultOk, "initialize controller");
    std::printf("bundle=%s vendor=%s classes=%u latency=%u tail=%u sr=%d\n", path.c_str(),
                factory.info().vendor().c_str(), factory.classCount(), processor->getLatencySamples(),
                processor->getTailSamples(), sr);
    SpeakerArrangement arrangement = SpeakerArr::kStereo;
    require(processor->setBusArrangements(&arrangement, 1, &arrangement, 1) == kResultFalse,
            "reject stereo");
    arrangement = SpeakerArr::kMono;
    require(processor->setBusArrangements(&arrangement, 1, &arrangement, 1) == kResultTrue,
            "accept mono");
    for (double rate : {-1., 0., NAN * 1.}) {
        ProcessSetup bad{kRealtime, kSample32, 256, rate};
        require(processor->setupProcessing(bad) == kResultFalse, "reject unsupported rate");
    }
    std::puts("stereo=reject mono=pass invalidRate=reject");
    for (double rate : {44100., 96000.}) {
        ProcessSetup fallback{kRealtime, kSample64, 2 * H, rate};
        require(processor->setupProcessing(fallback) == kResultTrue, "dry safety mode");
        require(component->setActive(true) == kResultTrue &&
                    processor->setProcessing(true) == kResultTrue,
                "start dry");
        flush(*processor, .8, 0., 0.);
        std::array<double, 2 * H> data{};
        for (int i = 0; i < 2 * H; ++i)
            data[i] = std::sin(tau * 440. * i / rate);
        auto* p = data.data();
        AudioBusBuffers io;
        io.numChannels = 1;
        io.channelBuffers64 = &p;
        ProcessData d;
        d.numSamples = 2 * H;
        d.symbolicSampleSize = kSample64;
        d.numInputs = d.numOutputs = 1;
        d.inputs = d.outputs = &io;
        require(processor->process(d) == kResultTrue, "safety process");
        for (int i = 0; i < H; ++i)
            require(data[i] == 0 && data[i + H] == std::sin(tau * 440. * i / rate),
                    "dry safety latency");
        require(processor->setProcessing(false) == kResultTrue &&
                    component->setActive(false) == kResultTrue,
                "stop dry");
        std::printf("rate=%.0f delayedDryOnly=pass\n", rate);
    }
    ProcessSetup setup{kRealtime, kSample64, H, sr};
    require(processor->setupProcessing(setup) == kResultTrue, "48 kHz setup");
    checkController(*component, *processor, *ctl);
    const std::vector<int> variable{1, 17, 73, 191, 512, 127, 64, 3, 256, 193};
    Audit audit;
    const bool watch = argc == 3 && std::string(argv[2]) == "--audit";
    if (watch) audit.install();
    if (argc == 2 || watch) {
        std::puts("var=1,17,73,191,512,127,64,3,256,193 synthetic=221Hz "
                  "threshold=targetAmp>0.05_and_3xOriginal peakError=0");
        for (int size : {64, 128, 256, 512}) {
            run<float>(*component, *processor, {"pitch+1", 1, Mode::Manual, false, true}, {size});
            run<double>(*component, *processor, {"ramp_hot", 0, Mode::Manual, true}, {size});
        }
        run<double>(*component, *processor, {"pitch-1", -1, Mode::Manual}, variable);
        run<double>(*component, *processor, {"ramp_hot", 0, Mode::Manual, true, true}, variable);
        run<float>(*component, *processor, {"pitch0", 0, Mode::Manual}, variable);
        run<float>(*component, *processor, {"bypass", 1, Mode::Manual, false, false, true}, variable);
        run<float>(*component, *processor, {"auto_sing", 0, Mode::Singing}, variable);
        run<double>(*component, *processor, {"auto_talk", 0, Mode::Speech}, variable);
        run<double>(*component, *processor, {"switch", 1, Mode::Manual, false, true, false, true},
                    variable);
    } else {
        const std::string option = argv[2];
        require(option == "--voice=singing" || option == "--voice=speech", "unknown option");
        std::vector<double> x;
#ifdef _WIN32
        require(_setmode(_fileno(stdin), _O_BINARY) != -1, "binary stdin");
#endif
        std::array<double, 8192> input{};
        while (auto n = std::fread(input.data(), sizeof(double), input.size(), stdin)) {
            require(x.size() + n < sr * 120, "voice must be shorter than 120 seconds");
            x.insert(x.end(), input.data(), input.data() + n);
        }
        require(std::feof(stdin) && x.size() >= 256 && x.size() < sr * 120,
                "expected mono f64 48 kHz stdin");
        std::printf("material_samples=%zu mode=%s\n", x.size(), option.c_str());
        run<double>(*component, *processor, {"voice-1", -1, Mode::Manual}, variable, x);
        run<double>(*component, *processor,
                    {"voice_auto", 0, option == "--voice=speech" ? Mode::Speech : Mode::Singing}, {256},
                    x);
    }
    if (argc == 2) checkWorker(*component, *processor);
    if (watch) {
        std::printf("plugin process calls=%zu events=%zu allocations=%zu frees=%zu\n", Audit::callbacks,
                    Audit::events, Audit::allocations, Audit::frees);
        require(!Audit::events, "allocation event inside plugin process");
    }
    require(ctl->terminate() == kResultOk && component->terminate() == kResultOk, "terminate");
    std::puts("PASS");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
}
