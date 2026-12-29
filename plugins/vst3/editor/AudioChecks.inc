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
    auto initialView = snapshot(root);
    auto p = owned(new ConnectionProxy(fromComponent));
    auto c = owned(new ConnectionProxy(fromController));
    verify(p->connect(fromController) == kResultTrue && c->connect(fromComponent) == kResultTrue,
           "SDK connection");
    verify(proc->getLatencySamples() == H, "default latency");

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
        verify(proc->getLatencySamples() == convturn::latencySamples(rate) &&
                   proc->getTailSamples() == convturn::tailSamples(rate),
               "rate latency or tail");
        verify(component->setActive(true) == kResultTrue && proc->setProcessing(true) == kResultTrue,
               "start");
    };
    auto pause = [&]() {
        verify(proc->setProcessing(false) == kResultTrue && component->setActive(false) == kResultTrue,
               "stop");
    };
    auto render = [&](Block& from, Block& to, Block* rightIn = nullptr, Block* rightOut = nullptr) {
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
        double* x[]{from.data(), rightIn ? rightIn->data() : nullptr};
        double* y[]{to.data(), rightOut ? rightOut->data() : nullptr};
        in.numChannels = out.numChannels = rightIn ? 2 : 1;
        in.channelBuffers64 = x;
        out.channelBuffers64 = y;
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

    // Compare the setup strip with itself in the same window. No dependence
    // on font metrics, display scale or a particular system rendering.
    auto sameFooter = [](NSBitmapImageRep* a, NSBitmapImageRep* b) {
        for (int y = 512; y < 550; ++y)
            if (std::memcmp(a.bitmapData + y * a.bytesPerRow + 260 * 4,
                            b.bitmapData + y * b.bytesPerRow + 260 * 4, (732 - 260) * 4))
                return false;
        return true;
    };
    MemoryStream initial, saved;
    verify(component->getState(&initial) == kResultTrue, "default state");
    sync(initial);
    verify(handler.values == defaults, "fresh processor default values");
    const int baselineGestures = handler.gestures;
    auto layout = [&](bool stereo) {
        SpeakerArrangement bus = stereo ? SpeakerArr::kStereo : SpeakerArr::kMono;
        verify(proc->setBusArrangements(&bus, 1, &bus, 1) == kResultTrue, "bus arrangement");
    };
    auto preceding = initialView;
    for (int rate : {32000, 44100, 48000, 88200, 96000}) {
        for (bool stereo : {false, true}) {
            const bool wetRate = convturn::supportedRate(rate);
            layout(stereo);
            const auto beforeSetup = snapshot(root);
            if (stereo) verify(!sameFooter(preceding, beforeSetup), "missing bus-only notification");
            configure(rate);
            const int latency = int(proc->getLatencySamples());
            const auto current = snapshot(root);
            verify(sameFooter(beforeSetup, current) == stereo,
                   "rate change missed or same-rate setup changed channel label");
            preceding = current;
            status(wetRate, false);
#ifdef CT_APPKIT_EDITOR
            auto label = findView(root, @"ct.panel").accessibilityLabel;
            NSString* hz = [NSString stringWithFormat:@"%g kHz", rate / 1000.];
            NSString* pdc = [NSString stringWithFormat:@"Latency %d samples", latency];
            verify([label containsString:hz] && [label containsString:pdc] &&
                       [label containsString:(stereo ? @"Stereo" : @"Mono")] &&
                       [label containsString:@"unsupported"] == !wetRate,
                   "accessible sample rate, channel layout or latency");
#endif
            NSString* shot = [NSString stringWithFormat:@"setup-%d-%@", rate,
                                                          stereo ? @"stereo" : @"mono"];
            capture(root, directory, shot, 1);
            if (!wetRate && !stereo) capture(root, directory, @"dry-only", 1);
            // The original host-rate impulse must survive explicit bypass at
            // the advertised delay. A fallback rate must do so without bypass.
            if (wetRate) {
                hostSet(Bypass, 1.);
                status(false, true);
            }
            for (int pos = 0; pos < latency + H; pos += H) {
                Block left{}, right{}, a{}, b{};
                if (!pos) {
                    left[15] = .8;
                    right[29] = -.25;
                }
                render(left, a, stereo ? &right : nullptr, stereo ? &b : nullptr);
                for (int i = 0; i < H; ++i)
                    verify(a[i] == (pos + i == latency + 15 ? .8 : 0.) &&
                               (!stereo || b[i] == (pos + i == latency + 29 ? -.25 : 0.)),
                           "setup or bypass delay mismatch");
            }
            if (wetRate) {
                hostSet(Bypass, 0.);
                status(true, false);
                Block left{}, right{}, a{}, b{};
                render(left, a, stereo ? &right : nullptr, stereo ? &b : nullptr);
            }
            if (rate == 44100 && stereo) {
                // A live Auto view in a configured stereo session. Apply the
                // same edit queues to the processor before capturing the UI.
                Block left{}, right{}, a{}, b{};
                hostSet(Auto, .5);
                hostSet(Tonic, 1.);
                hostSet(NoteScale, .5);
                hostSet(Strength, .7);
                render(left, a, &right, &b);
                verify(tuningShown(snapshot(root), 1, 70) && modeShown(snapshot(root), 1),
                       "stereo host automation");
                capture(root, directory, @"singing-44100-stereo", 1);
                capture(root, directory, @"singing-44100-stereo", 2);
                for (ParamID id : {Auto, Tonic, NoteScale, Strength}) hostSet(id, defaults[id]);
                render(left, a, &right, &b);
            }
            std::printf("setup rate=%d channels=%d latency=%d tail=%u status=%s delay=exact\n",
                        rate, stereo ? 2 : 1, latency, proc->getTailSamples(),
                        wetRate ? "active" : "dry-only");
            pause();
        }
    }
    // Check compatibility with the previous rate-only notification and
    // malformed updates without using them for any of the setup captures.
    auto notice = owned(new HostMessage);
    notice->setMessageID(rateMessage);
    auto* fields = notice->getAttributes();
    verify(fields && fields->setFloat(rateKey, 96000.) == kResultTrue &&
               fromController->notify(notice) == kResultTrue,
           "legacy rate-only message");
    auto legacy = snapshot(root);
    verify(!sameFooter(preceding, legacy), "legacy message retained stale layout");
#ifdef CT_APPKIT_EDITOR
    auto label = findView(root, @"ct.panel").accessibilityLabel;
    verify([label containsString:@"96 kHz"] && ![label containsString:@"Stereo"] &&
               ![label containsString:@"Mono"],
           "unknown bus in rate-only message");
#endif
    verify(fields->setInt(channelsKey, 3) == kResultTrue &&
               fromController->notify(notice) == kInvalidArgument &&
               fields->setInt(channelsKey, 1) == kResultTrue &&
               fields->setFloat(rateKey, -1.) == kResultTrue &&
               fromController->notify(notice) == kInvalidArgument &&
               sameFooter(legacy, snapshot(root)),
           "malformed setup changed editor");
    verify(p->disconnect() && c->disconnect() && sameFooter(initialView, snapshot(root)),
           "stale setup while disconnected");
    verify(p->connect(fromController) == kResultTrue && c->connect(fromComponent) == kResultTrue &&
               sameFooter(preceding, snapshot(root)),
           "reconnect after setup did not restore rate and layout");
    // A rejected setup clears the previous session details. A valid setup
    // on the same connection must restore them without a parameter edit.
    for (ProcessSetup invalid : {ProcessSetup{kRealtime, kSample64, H, -1.},
                                 ProcessSetup{kRealtime, kSample64, 0, 96000.}}) {
        verify(proc->setupProcessing(invalid) != kResultTrue &&
                   sameFooter(initialView, snapshot(root)),
               "rejected setup retained active rate and latency");
#ifdef CT_APPKIT_EDITOR
        auto cleared = findView(root, @"ct.panel").accessibilityLabel;
        verify([cleared containsString:@"Supports"] && ![cleared containsString:@"Latency"],
               "rejected setup retained accessible rate and latency");
#endif
        configure(96000.);
        verify(sameFooter(preceding, snapshot(root)), "failed to recover after rejected setup");
        pause();
    }
    verify(handler.gestures == baselineGestures && handler.values == defaults,
           "configuration change echoed edit");
    std::puts("SDK connection=pass sampleRateNotification=pass channelNotification=pass "
              "legacyNotice=pass malformedNotice=reject reconnect=pass rejectedSetup=cleared/recovered");
    layout(false);
    configure(sr);
    status(true, false);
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
    int lastMode = 0, bypassFrames = 0, zeroFrames = 0;
    bool lastZero = false, enteringZero = false;
    convturn::AutoSettings tuning;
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
        case 156:
            click(root, Hit::plus);
            tuning.singingRetuneMs = 15.;
            break;
        case 160:
            click(root, Hit::keyPrev);
            tuning.tonic = 11;
            break;
        case 163:
            click(root, Hit::minor);
            tuning.scale = convturn::Scale::Minor;
            break;
        case 172:
            click(root, Hit::strength);
            waitForStrengthClick();
            tuning.strength = .5;
            break;
        case 182:
            hostSet(Strength, 0.);
            tuning.strength = 0.;
            break;
        case 190:
            hostSet(Strength, .7);
            tuning.strength = .7;
            break;
        case 205:
            hostSet(SpeechRetune, 92. / 200.);
            tuning.speechRetuneMs = 92.;
            break;
        case 215:
            click(root, Hit::speech);
            break;
        case 225:
            click(root, Hit::minus);
            tuning.speechRetuneMs = 91.;
            break;
        case 232:
            hostSet(SingingRetune, 0.);
            tuning.singingRetuneMs = 0.;
            break;
        case 250:
            hostSet(Tonic, 10. / 11.);
            click(root, Hit::major);
            tuning.tonic = 10;
            tuning.scale = convturn::Scale::Major;
            break;
        case 279:
            click(root, Hit::bypass);
            break;
        case 290:
            hostSet(SpeechRetune, 0.);
            tuning.speechRetuneMs = 0.;
            break;
        case 305:
            hostSet(Pitch, ctl.plainParamToNormalized(Pitch, -1.));
            break;
        case 310:
            hostSet(Strength, 0.);
            tuning.strength = 0.;
            break;
        case 320:
            click(root, Hit::manual);
            click(root, Hit::bypass);
            break;
        case 378:
            hostSet(Strength, .66);
            tuning.strength = .66;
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
        verify(handler.values[SingingRetune] == tuning.singingRetuneMs.value_or(14.) / 200. &&
                   handler.values[SpeechRetune] == tuning.speechRetuneMs.value_or(80.) / 200. &&
                   handler.values[Strength] == tuning.strength &&
                   handler.values[Tonic] == tuning.tonic / 11. &&
                   handler.values[NoteScale] == int(tuning.scale) * .5,
               "Auto gestures to host queues at hop " + std::to_string(n));
        for (int j = 0; j < H; ++j) {
            double t = tau * 221. * (n * H + j) / sr;
            in[j] = .32 * std::sin(t + .31) + .09 * std::cos(2 * t - .8) + .05 * std::sin(3 * t) +
                    .017 * std::cos(17 * t);
        }
        render(in, out);
        if (n == 280)
            verify(component->getState(&saved) == kResultTrue && saved.getSize() == 72,
                   "state save, 72 bytes");
        for (int j = 0; j < H; ++j) {
            verify(std::isfinite(out[j]), "nonfinite audio");
            maxError = std::max(maxError, std::abs(out[j] - delayed[j]));
            if (lastBypass || (lastZero && (!enteringZero || j >= convturn::autoTransitionSamples - 1)))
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
        if (lastZero && !lastBypass) ++zeroFrames;
        enteringZero = !lastZero && mode && tuning.strength == 0.;
        lastZero = mode && tuning.strength == 0.;
        verify(ref.setAutoSettings(tuning), "reference Auto settings");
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
                "bypassFrames=%d zeroStrengthFrames=%d dryPeakError=%.8g wetDryPeak=%.8g,%.8g,%.8g\n",
                handler.gestures - before, frames, frames * H, H, maxError, bypassFrames, zeroFrames,
                dryError, delta[0], delta[1], delta[2]);
    std::printf("mousePlus sourceHz=221 targetHz=%.6f targetAmp=%.8g originalAmp=%.8g\n", target,
                pitchAmp, sourceAmp);
    verify(maxError == 0. && dryError == 0. && bypassFrames == 57 && zeroFrames == 8 &&
               *std::min_element(delta.begin(), delta.end()) > 1.e-6,
           "edited processor differs from aligned reference or stays dry");
    verify(pitchAmp > .05 && pitchAmp > 3. * sourceAmp, "mouse edit did not transpose");

    rewind(saved);
    verify(component->setState(&saved) == kResultTrue, "processor restore");
    sync(saved);
    verify(closeEnough(ctl.getParamNormalized(Pitch), plus) && modeShown(snapshot(root), 2) &&
               ctl.getParamNormalized(Bypass) == 1. && ctl.getParamNormalized(Strength) == .7 &&
               ctl.getParamNormalized(Tonic) == 10. / 11. && ctl.getParamNormalized(NoteScale) == .5 &&
               ctl.getParamNormalized(SingingRetune) == 0. &&
               ctl.getParamNormalized(SpeechRetune) == .455 && dialShows(snapshot(root), 91., true),
           "editor did not restore component");
#ifdef CT_APPKIT_EDITOR
    verify(accessibleState(root, 1., 2, true, 91), "restored accessibility state");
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
    std::puts("restored speech=1 bypass=1 savedPitch=+1.00 stateBytes=72 stateEcho=0 truncated=reject");
    rewind(initial);
    verify(component->setState(&initial) == kResultTrue, "restore default");
    sync(initial);
    verify(p->disconnect() && c->disconnect(), "disconnect");
    verify(sameFooter(initialView, snapshot(root)), "stale setup after disconnect");
    verify(component->terminate() == kResultTrue, "terminate audio component");
}
