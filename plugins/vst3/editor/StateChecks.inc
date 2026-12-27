// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Exercise each version in its own process so the loader cannot return a
// cached bundle for two copies with the same CFBundleIdentifier and class IDs.
void stateCheck(const VST3::Hosting::Module::Ptr& module, bool write, const char* path) {
    const auto& factory = module->getFactory();
    auto host = owned(new HostApplication);
    factory.setHostContext(host);
    auto comp = factory.createInstance<IComponent>(VST3::UID::fromTUID(processorId));
    auto ctl = factory.createInstance<IEditController>(VST3::UID::fromTUID(controllerId));
    verify(comp && ctl && comp->initialize(host) == kResultTrue && ctl->initialize(host) == kResultTrue,
           "compatibility init");
    FUnknownPtr<IAudioProcessor> proc(comp);
    verify(proc && proc->getLatencySamples() == 256 && proc->getTailSamples() == 256 &&
               ctl->getParameterCount() == 3,
           "class or latency changed");
    for (ParamID id = 0; id < count; ++id) {
        ParameterInfo info{};
        verify(ctl->getParameterInfo(id, info) == kResultTrue && info.id == id &&
                   info.stepCount == (id == Pitch  ? 0
                                      : id == Auto ? 2
                                                   : 1) &&
                   info.defaultNormalizedValue == (id == Pitch ? .5 : 0.) &&
                   (info.flags & ParameterInfo::kCanAutomate) &&
                   (id != Bypass || (info.flags & ParameterInfo::kIsBypass)),
               "parameter ABI");
    }
    ProcessSetup setup{kRealtime, kSample64, 256, 48000};
    verify(proc->setupProcessing(setup) == kResultTrue, "state setup");
    std::fstream file(path, std::ios::binary | (write ? std::ios::out | std::ios::trunc : std::ios::in));
    verify(file.is_open(), "state vector file");
    int n = 0;
    for (double value : {0., .125, .25, .5, .625, .75, 1., ctl->plainParamToNormalized(Pitch, 1.),
                         ctl->plainParamToNormalized(Pitch, -1.)})
        for (double mode : {0., .5, 1.})
            for (double bypass : {0., 1.}) {
                const std::array<double, count> values{value, mode, bypass};
                std::array<char, 32> bytes{};
                if (write) {
                    ParameterChanges changes(count);
                    for (ParamID id = 0; id < count; ++id) {
                        int32 index;
                        auto* queue = changes.addParameterData(id, index);
                        verify(queue && queue->addPoint(0, values[id], index) == kResultTrue,
                               "state queue");
                    }
                    ProcessData data;
                    data.inputParameterChanges = &changes;
                    verify(proc->process(data) == kResultTrue, "parameter flush");
                    MemoryStream state;
                    verify(comp->getState(&state) == kResultTrue && state.getSize() == bytes.size(),
                           "save state");
                    std::memcpy(bytes.data(), state.getData(), bytes.size());
                    file.write(bytes.data(), bytes.size());
                } else {
                    file.read(bytes.data(), bytes.size());
                }
                verify(file.good(), "state I/O");
                MemoryStream stream(bytes.data(), bytes.size());
                verify(comp->setState(&stream) == kResultTrue, "processor read old/new state");
                stream.seek(0, IBStream::kIBSeekSet, nullptr);
                verify(ctl->setComponentState(&stream) == kResultTrue, "controller read old/new state");
                for (ParamID id = 0; id < count; ++id)
                    verify(ctl->getParamNormalized(id) == values[id], "changed state semantics");
                MemoryStream check;
                verify(comp->getState(&check) == kResultTrue && check.getSize() == bytes.size() &&
                           !std::memcmp(bytes.data(), check.getData(), bytes.size()),
                       "changed state bytes");
                ++n;
            }
    if (!write) verify(file.peek() == std::char_traits<char>::eof(), "trailing state data");
    file.close();
    verify(comp->terminate() == kResultTrue && ctl->terminate() == kResultTrue,
           "compatibility terminate");
    std::printf(
        "state=%s vectors=%d bytesEach=32 classIds=pass params=pass latency=256 tail=256 exact=pass\n",
        write ? "write" : "read", n);
}
