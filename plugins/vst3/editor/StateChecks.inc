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
    verify(proc && ctl->getParameterCount() == 8, "class or parameter count changed");
    for (ParamID id = 0; id < count; ++id) {
        ParameterInfo info{};
        verify(ctl->getParameterInfo(id, info) == kResultTrue && info.id == id &&
                   info.stepCount == steps[id] && info.defaultNormalizedValue == defaults[id] &&
                   (info.flags & ParameterInfo::kCanAutomate) &&
                   (id != Bypass || (info.flags & ParameterInfo::kIsBypass)),
               "parameter ABI");
        if (id == Pitch || id == Auto)
            verify(strcmp16(info.title, id == Pitch ? STR16("Pitch") : STR16("Auto")) == 0,
                   "generic parameter title");
    }
    ProcessSetup setup{kRealtime, kSample64, convturn::blockSize, convturn::sampleRate};
    verify(proc->setupProcessing(setup) == kResultTrue, "state setup");
    const auto latency = proc->getLatencySamples(), tail = proc->getTailSamples();
    verify(latency == convturn::latencySamples(setup.sampleRate) &&
               tail == convturn::tailSamples(setup.sampleRate),
           "state setup latency or tail");
    std::fstream file(path, std::ios::binary | (write ? std::ios::out | std::ios::trunc : std::ios::in));
    verify(file.is_open(), "state vector file");
    const bool legacy = !write && std::filesystem::file_size(path) == 54 * 32;
    const size_t size = legacy ? 32 : 72;
    int n = 0;
    for (double value : {0., .125, .25, .5, .625, .75, 1., ctl->plainParamToNormalized(Pitch, 1.),
                         ctl->plainParamToNormalized(Pitch, -1.)})
        for (double mode : {0., .5, 1.})
            for (double bypass : {0., 1.}) {
                Parameters values{value,
                                  mode,
                                  bypass,
                                  (n * 11 % 201) / 200.,
                                  (200 - n) / 200.,
                                  (n % 12) / 11.,
                                  (n % 3) / 2.,
                                  (n % 101) / 100.};
                std::array<char, 72> bytes{};
                if (write || legacy) {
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
                }
                if (write) {
                    MemoryStream state;
                    verify(comp->getState(&state) == kResultTrue && state.getSize() == bytes.size(),
                           "save state");
                    std::memcpy(bytes.data(), state.getData(), bytes.size());
                    file.write(bytes.data(), bytes.size());
                } else {
                    file.read(bytes.data(), size);
                    if (legacy) {
                        for (ParamID id = 3; id < count; ++id) {
                            verify(ctl->setParamNormalized(id, values[id]) == kResultTrue,
                                   "dirty old controls");
                            values[id] = defaults[id];
                        }
                    }
                }
                verify(file.good(), "state I/O");
                MemoryStream stream(bytes.data(), size);
                verify(comp->setState(&stream) == kResultTrue, "processor read old/new state");
                stream.seek(0, IBStream::kIBSeekSet, nullptr);
                verify(ctl->setComponentState(&stream) == kResultTrue, "controller read old/new state");
                for (ParamID id = 0; id < count; ++id)
                    verify(ctl->getParamNormalized(id) == values[id], "changed state semantics");
                MemoryStream check;
                verify(comp->getState(&check) == kResultTrue && check.getSize() == bytes.size() &&
                           (legacy || !std::memcmp(bytes.data(), check.getData(), bytes.size())),
                       "changed state bytes");
                check.seek(0, IBStream::kIBSeekSet, nullptr);
                verify(ctl->setComponentState(&check) == kResultTrue, "read upgraded state");
                for (ParamID id = 0; id < count; ++id)
                    verify(ctl->getParamNormalized(id) == values[id], "changed processor semantics");
                ++n;
            }
    if (!write) verify(file.peek() == std::char_traits<char>::eof(), "trailing state data");
    file.close();
    verify(comp->terminate() == kResultTrue && ctl->terminate() == kResultTrue,
           "compatibility terminate");
    std::printf("state=%s vectors=%d inputBytes=%zu outputBytes=72 classIds=pass params=pass "
                "latency=%u tail=%u %s\n",
                write ? "write" : "read", n, size, latency, tail,
                legacy ? "migration=pass" : "exact=pass");
}
