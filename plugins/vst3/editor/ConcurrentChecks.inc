// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Diagnostic host only. A separate audio worker processes prebuilt queues
// while the AppKit thread consumes host automation and renders the visible
// controls into a reusable bitmap. No metrics are added to the plug-in.
struct AudioAllocationProbe {
    using Logger = void (*)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
    inline static std::atomic<pthread_t> observed{};
    inline static size_t allocations = 0, frees = 0, events = 0;
    Logger* slot = nullptr;
    static void record(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
        if (observed.load(std::memory_order_relaxed) != pthread_self()) return;
        ++events;
        if (type & 2u) ++allocations;
        if (type & 4u) ++frees;
    }
    void open() {
        slot = static_cast<Logger*>(dlsym(RTLD_DEFAULT, "malloc_logger"));
        verify(slot && !*slot, "malloc logger unavailable or busy");
        *slot = &record;
    }
    static void begin() { observed.store(pthread_self(), std::memory_order_relaxed); }
    static void end() { observed.store(nullptr, std::memory_order_relaxed); }
    void close() {
        if (slot && *slot == &record) *slot = nullptr;
        slot = nullptr;
    }
    ~AudioAllocationProbe() { close(); }
};

void testConcurrent(NSView* root, const VST3::Hosting::Module::Ptr& module, HostApplication* host,
                    IEditController& ctl, Handler& handler) {
    using Probe = AudioAllocationProbe;
    using Clock = std::chrono::steady_clock;
    using Mode = convturn::Mode;
    constexpr int H = convturn::blockSize, N = 1024;
    constexpr double fs = convturn::sampleRate, tau = 2 * std::numbers::pi;
    using Block = std::array<double, H>;
    auto component = module->getFactory().createInstance<IComponent>(VST3::UID::fromTUID(processorId));
    verify(component && component->initialize(host) == kResultTrue, "concurrent component init");
    FUnknownPtr<IAudioProcessor> processor(component);
    FUnknownPtr<IConnectionPoint> fromComponent(component), fromController(&ctl);
    auto p = owned(new ConnectionProxy(fromComponent));
    auto c = owned(new ConnectionProxy(fromController));
    verify(p->connect(fromController) == kResultTrue && c->connect(fromComponent) == kResultTrue,
           "concurrent connect");
    ProcessSetup setup{kRealtime, kSample64, H, fs};
    verify(processor && processor->setupProcessing(setup) == kResultTrue &&
               component->setActive(true) == kResultTrue,
           "concurrent setup");
    std::vector<Block> input(N), output(N);
    std::vector<double> times(N);
    std::vector<std::array<double, count>> values(N);
    std::vector<std::unique_ptr<ParameterChanges>> points;
    for (int i = 0; i < N; ++i) {
        for (int k = 0; k < H; ++k) {
            double t = tau * 165.7 * (i * H + k) / fs;
            input[i][k] = .25 * std::cos(t + .1) + .13 * std::sin(2 * t) + .04 * std::cos(5 * t) +
                          .009 * std::sin(27 * t);
        }
        values[i] = {.5 + .48 * std::sin(.027 * i), .5 * ((i / 128) % 3),
                     double((i % 191) < 7),         (i % 201) / 200.,
                     (200 - i % 201) / 200.,        (i % 12) / 11.,
                     ((i / 12) % 3) / 2.,           (i % 101) / 100.};
        auto q = std::make_unique<ParameterChanges>(count);
        for (ParamID id = 0; id < count; ++id) {
            int32 index;
            auto data = q->addParameterData(id, index);
            verify(data && data->addPoint(0, values[i][id], index) == kResultTrue, "prepare queue");
        }
        points.push_back(std::move(q));
    }
    auto rep = bitmap(root);
    auto context = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    verify(context != nil, "context for concurrent redraw");
    std::atomic<int> progress{0};
    std::atomic<bool> finished{false};
    int drawn = 0, before = handler.gestures;
    bool success = false, positive = false, ui = true;
    Probe probe;
    probe.open();
    std::thread worker([&] {
        Probe::begin();
        auto volatile control = std::malloc(1049);
        std::free(control);
        Probe::end();
        positive = Probe::allocations > 0 && Probe::frees > 0;
        Probe::allocations = Probe::frees = Probe::events = 0;
        AudioBusBuffers in, out;
        in.numChannels = out.numChannels = 1;
        ProcessData data;
        data.symbolicSampleSize = kSample64;
        data.numInputs = data.numOutputs = 1;
        data.numSamples = H;
        data.inputs = &in;
        data.outputs = &out;
        bool ok = processor->setProcessing(true) == kResultTrue;
        for (int i = 0; i < N && ok; ++i) {
            double* x = input[i].data();
            double* y = output[i].data();
            in.channelBuffers64 = &x;
            out.channelBuffers64 = &y;
            data.inputParameterChanges = points[i].get();
            const auto start = Clock::now();
            Probe::begin();
            ok = processor->process(data) == kResultTrue;
            Probe::end();
            times[i] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            progress.store(i + 1, std::memory_order_release);
        }
        success = processor->setProcessing(false) == kResultTrue && ok;
        finished.store(true, std::memory_order_release);
    });
    int last = -1;
    while (!finished.load(std::memory_order_acquire)) {
        @autoreleasepool {
            int i = progress.load(std::memory_order_acquire) - 1;
            if (i > last) {
                for (ParamID id = 0; id < count; ++id)
                    ui &= ctl.setParamNormalized(id, values[i][id]) == kResultTrue;
                for (ParamID id = 0; id < count; ++id)
                    ui &= closeEnough(ctl.getParamNormalized(id), values[i][id]);
#ifdef CT_APPKIT_EDITOR
                ui &= accessibleState(root, ctl.normalizedParamToPlain(Pitch, values[i][Pitch]),
                                      int(2 * values[i][Auto]), values[i][Bypass] == 1.,
                                      values[i][Auto] == .5 ? i % 201 : 200 - i % 201);
#endif
                [root displayIfNeeded];
                [CATransaction flush];
                drawFrame(root, context);
                last = i;
                ++drawn;
            }
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.004]];
        }
    }
    worker.join();
    probe.close();
    verify(success && progress == N && component->setActive(false) == kResultTrue, "worker processing");
    verify(ui && handler.gestures == before && drawn >= 20, "concurrent UI playback");
    for (ParamID id = 0; id < count; ++id)
        verify(ctl.setParamNormalized(id, values.back()[id]) == kResultTrue, "last automation");
    auto finalImage = snapshot(root);
    verify(modeShown(finalImage, int(2 * values.back()[Auto])) &&
               active(finalImage) == !values.back()[Bypass], "final UI state");
    verify(p->disconnect() && c->disconnect() && component->terminate() == kResultTrue,
           "concurrent teardown");
    convturn::Engine reference;
    Block previous{}, wet{}, ratios{};
    double peak = 0.;
    for (int i = 0; i < N; ++i) {
        for (int k = 0; k < H; ++k) {
            verify(std::isfinite(output[i][k]), "nonfinite concurrent audio");
            peak = std::max(peak, std::abs(output[i][k] - previous[k]));
        }
        ratios.fill(1. + .4 * (values[i][Pitch] - .5));
        Mode mode = values[i][Auto] == 0.   ? Mode::Manual
                    : values[i][Auto] == .5 ? Mode::Singing
                                            : Mode::Speech;
        verify(reference.setAutoSettings({.tonic = i % 12,
                                          .scale = static_cast<convturn::Scale>((i / 12) % 3),
                                          .strength = (i % 101) / 100.,
                                          .singingRetuneMs = double(i % 201),
                                          .speechRetuneMs = double(200 - i % 201)}),
               "concurrent tuning");
        verify(reference.process(input[i].data(), wet.data(), ratios.data(), mode, false),
               "concurrent reference");
        previous = values[i][Bypass] ? input[i] : wet;
    }
    for (ParamID id = 0; id < count; ++id)
        ctl.setParamNormalized(id, defaults[id]);
    std::sort(times.begin(), times.end());
    auto q = [&](double f) { return times[size_t(std::ceil(f * N)) - 1]; };
    int late =
        int(std::count_if(times.begin(), times.end(), [](double t) { return t > 1000. * H / fs; }));
    std::printf(
        "concurrent sr=48000 block=%d calls=%d uiRenders=%d peakError=%.9g probeControl=%s "
        "events=%zu allocations=%zu frees=%zu ms(p50,p95,p99,max)=%.6g,%.6g,%.6g,%.6g overHost=%d\n",
        H, N, drawn, peak, positive ? "pass" : "fail", Probe::events, Probe::allocations, Probe::frees,
        q(.5), q(.95), q(.99), times.back(), late);
    verify(positive && Probe::events == 0 && peak == 0., "concurrent probe or sample error");
}
