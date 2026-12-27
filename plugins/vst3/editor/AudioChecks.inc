// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Actual loaded VST3 controller -> host gesture recorder -> parameter
// queues -> loaded processor. The local engine supplies an independent
// numerical reference; the test never plays audio or writes audio files.
void testConnected(NSView* root, const VST3::Hosting::Module::Ptr& module, HostApplication* host,
                   IEditController& ctl, Handler& handler, NSString* directory) {
    constexpr int H = convturn::blockSize;
    constexpr double sr = convturn::sampleRate, tau = 2 * std::numbers::pi;
    using Block = std::array<double, H>;
    auto component = module->getFactory().createInstance<IComponent>(VST3::UID::fromTUID(processorId));
    verify(component && component->initialize(host) == kResultTrue, "processor init");
    FUnknownPtr<IAudioProcessor> proc(component);
    FUnknownPtr<IConnectionPoint> fromComponent(component), fromController(&ctl);
    verify(proc && fromComponent && fromController, "processor and connection points");
    auto p = owned(new ConnectionProxy(fromComponent));
    auto c = owned(new ConnectionProxy(fromController));
    verify(p->connect(fromController) == kResultTrue && c->connect(fromComponent) == kResultTrue,
           "SDK connection");
    verify(proc->getLatencySamples() == H && proc->getTailSamples() == H, "fixed latency and tail");

    auto rewind = [](MemoryStream& stream) { stream.seek(0, IBStream::kIBSeekSet, nullptr); };
    auto sync = [&](MemoryStream& stream) {
        int n = handler.performs;
        rewind(stream);
        verify(ctl.setComponentState(&stream) == kResultTrue, "controller state");
        for (ParamID id = 0; id < count; ++id)
            handler.values[id] = ctl.getParamNormalized(id);
        handler.pending.fill(false);
        verify(handler.performs == n && !handler.editing, "state echoed edit");
    };
    auto hostSet = [&](ParamID id, double value) {
        int n = handler.performs;
        verify(ctl.setParamNormalized(id, value) == kResultTrue && handler.performs == n,
               "automation echoed edit");
        handler.values[id] = value;
        handler.pending[id] = true;
    };
    auto configure = [&](double rate) {
        ProcessSetup setup{kRealtime, kSample64, H, rate};
        verify(proc->setupProcessing(setup) == kResultTrue, "rate setup");
        verify(component->setActive(true) == kResultTrue && proc->setProcessing(true) == kResultTrue,
               "start");
    };
    auto pause = [&]() {
        verify(proc->setProcessing(false) == kResultTrue && component->setActive(false) == kResultTrue,
               "stop");
    };
    auto render = [&](Block& from, Block& to) {
        ParameterChanges changes(count);
        for (ParamID id = 0; id < count; ++id) {
            if (!handler.pending[id]) continue;
            int32 index;
            auto* queue = changes.addParameterData(id, index);
            verify(queue && queue->addPoint(0, handler.values[id], index) == kResultTrue,
                   "add host point");
            handler.pending[id] = false;
        }
        AudioBusBuffers in, out;
        double* x = from.data();
        double* y = to.data();
        in.numChannels = out.numChannels = 1;
        in.channelBuffers64 = &x;
        out.channelBuffers64 = &y;
        ProcessData data;
        data.symbolicSampleSize = kSample64;
        data.numSamples = H;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &out;
        data.inputParameterChanges = &changes;
        verify(proc->process(data) == kResultTrue, "connected audio processing");
    };
    auto status = [&](bool isActive, bool bypassed) {
        verify(active(snapshot(root)) == isActive &&
                   (ctl.getParamNormalized(Bypass) >= .5) == bypassed,
               "status disagrees with rate or bypass");
#ifdef CT_APPKIT_EDITOR
        NSString* wanted = bypassed ? @"Bypassed" : isActive ? @"Active" : @"Dry only";
        verify([control(root, @"ct.bypass").accessibilityValueDescription isEqualToString:wanted],
               "accessible rate and bypass status");
#endif
    };

    for (double rate : {44100., 96000.}) {
        configure(rate);
        status(false, false);
        if (rate == 44100.) capture(root, directory, @"dry-only", 1);
        Block samples{}, output{}, zero{};
        samples[15] = .8;
        render(samples, output);
        verify(output == zero, "unsupported rate delay");
        render(zero, output);
        verify(output == samples, "unsupported rate dry mismatch");
        pause();
    }
    std::puts("SDK connection=pass sampleRateNotification=pass 44100=delayedDry 96000=delayedDry");
    configure(sr);
    status(true, false);
    MemoryStream initial, saved;
    verify(component->getState(&initial) == kResultTrue, "default state");
    sync(initial);
    int before = handler.gestures;
    click(root, Hit::plus);
    const double plus = ctl.plainParamToNormalized(Pitch, 1.);
    verify(handler.pending[Pitch] && closeEnough(handler.values[Pitch], plus), "UI did not queue pitch");

    convturn::Engine ref;
    Block in{}, out{}, delayed{}, prior{}, wet{}, ratios{};
    constexpr int frames = 448, length = 64 * H;
    double maxError = 0., dryError = 0., target = 221. * std::exp2(1. / 12.);
    std::array<double, 3> delta{};
    std::complex<double> targetSum{}, sourceSum{};
    bool lastBypass = false;
    int lastMode = 0, bypassFrames = 0;
    for (int n = 0; n < frames; ++n) {
        switch (n) {
        case 112:
            click(root, Hit::bypass);
            status(false, true);
            break;
        case 128:
            click(root, Hit::bypass);
            status(true, false);
            break;
        case 151:
            click(root, Hit::singing);
            break;
        case 215:
            click(root, Hit::speech);
            break;
        case 279:
            click(root, Hit::bypass);
            break;
        case 305:
            hostSet(Pitch, ctl.plainParamToNormalized(Pitch, -1.));
            break;
        case 320:
            click(root, Hit::manual);
            click(root, Hit::bypass);
            break;
        case 400:
            hostSet(Auto, .5);
            break;
        }
        int mode = n < 151 ? 0 : n < 215 ? 1 : n < 320 ? 2 : n < 400 ? 0 : 1;
        bool bypass = (n >= 112 && n < 128) || (n >= 279 && n < 320);
        double semitones = n < 305 ? 1. : -1.;
        verify(handler.values[Auto] == mode * .5 && handler.values[Bypass] == double(bypass) &&
                   closeEnough(ctl.normalizedParamToPlain(Pitch, handler.values[Pitch]), semitones),
               "host queue state independent of expected control");
        for (int j = 0; j < H; ++j) {
            double t = tau * 221. * (n * H + j) / sr;
            in[j] = .32 * std::sin(t + .31) + .09 * std::cos(2 * t - .8) + .05 * std::sin(3 * t) +
                    .017 * std::cos(17 * t);
        }
        render(in, out);
        if (n == 280)
            verify(component->getState(&saved) == kResultTrue && saved.getSize() == 32,
                   "state save, 32 bytes");
        for (int j = 0; j < H; ++j) {
            verify(std::isfinite(out[j]), "nonfinite audio");
            maxError = std::max(maxError, std::abs(out[j] - delayed[j]));
            if (lastBypass)
                dryError = std::max(dryError, std::abs(out[j] - prior[j]));
            else
                delta[lastMode] = std::max(delta[lastMode], std::abs(out[j] - prior[j]));
            if (n >= 48 && n < 112) {
                int k = (n - 48) * H + j;
                double v = (.5 - .5 * std::cos(tau * k / length)) * out[j];
                targetSum += v * std::polar(1., -tau * k * target / sr);
                sourceSum += v * std::polar(1., -tau * k * 221. / sr);
            }
        }
        if (lastBypass) ++bypassFrames;
        ratios.fill(1. + .4 * (handler.values[Pitch] - .5));
        auto m = mode == 0   ? convturn::Mode::Manual
                 : mode == 1 ? convturn::Mode::Singing
                             : convturn::Mode::Speech;
        verify(ref.process(in.data(), wet.data(), ratios.data(), m, false), "reference");
        prior = in;
        lastBypass = bypass;
        lastMode = mode;
        delayed = bypass ? in : wet;
    }
    pause();
    const double pitchAmp = 4. * std::abs(targetSum) / length,
                 sourceAmp = 4. * std::abs(sourceSum) / length;
    std::printf("editorToProcessor gestures=%d frames=%d samples=%d latency=%d peakError=%.8g "
                "bypassFrames=%d dryPeakError=%.8g wetDryPeak=%.8g,%.8g,%.8g\n",
                handler.gestures - before, frames, frames * H, H, maxError, bypassFrames, dryError,
                delta[0], delta[1], delta[2]);
    std::printf("mousePlus sourceHz=221 targetHz=%.6f targetAmp=%.8g originalAmp=%.8g\n", target,
                pitchAmp, sourceAmp);
    verify(maxError == 0. && dryError == 0. && bypassFrames == 57 &&
               *std::min_element(delta.begin(), delta.end()) > 1.e-6,
           "edited processor differs from aligned reference or stays dry");
    verify(pitchAmp > .05 && pitchAmp > 3. * sourceAmp, "mouse edit did not transpose");

    rewind(saved);
    verify(component->setState(&saved) == kResultTrue, "processor restore");
    sync(saved);
    verify(closeEnough(ctl.getParamNormalized(Pitch), plus) && modeShown(snapshot(root), 2) &&
               ctl.getParamNormalized(Bypass) == 1.,
           "editor did not restore component");
#ifdef CT_APPKIT_EDITOR
    verify(accessibleState(root, 1., 2, true), "restored accessibility state");
#endif
    status(false, true);
    MemoryStream invalid(saved.getData(), saved.getSize() - 1);
    verify(ctl.setComponentState(&invalid) != kResultTrue && ctl.getParamNormalized(Auto) == 1. &&
               ctl.getParamNormalized(Bypass) == 1. && closeEnough(ctl.getParamNormalized(Pitch), plus),
           "partial component state changed editor");
    MemoryStream after;
    verify(component->getState(&after) == kResultTrue && after.getSize() == saved.getSize() &&
               !std::memcmp(after.getData(), saved.getData(), saved.getSize()),
           "state bytes changed");
    std::puts("restored speech=1 bypass=1 savedPitch=+1.00 stateBytes=32 stateEcho=0 truncated=reject");
    rewind(initial);
    verify(component->setState(&initial) == kResultTrue, "restore default");
    sync(initial);
    verify(p->disconnect() && c->disconnect(), "disconnect");
    verify(component->terminate() == kResultTrue, "terminate audio component");
}
