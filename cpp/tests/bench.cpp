// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Standalone wall-clock benchmark. Statistics and printing are outside process().
#include "engine_impl.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <string>
#include <cstdint>
#if defined(__APPLE__)
#include <pthread.h>
#include <dlfcn.h>
#endif
#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif
using namespace convturn;
namespace {
// Test program only. No TLS access or allocations inside the logger.
// Do not replace a logger installed by another tool.
static bool monitor = false;
static size_t events = 0, allocations = 0, deallocations = 0;
struct Audit {
#if defined(__APPLE__)
    using Logger = void (*)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
    Logger* hook = nullptr;
    static inline pthread_t owner{};
    static void count(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
        if (pthread_self() != owner || !monitor) return;
        ++events;
        if (type & 2) ++allocations;
        if (type & 4) ++deallocations;
    }
    bool start() {
        hook = reinterpret_cast<Logger*>(dlsym(RTLD_DEFAULT, "malloc_logger"));
        if (!hook || *hook) {
            hook = nullptr;
            return false;
        }
        owner = pthread_self();
        *hook = count;
        monitor = true;
        auto volatile p = std::malloc(1003);
        std::free(p);
        monitor = false;
        std::printf("control,malloc_free,%zu,%zu,%zu\n", events, allocations, deallocations);
        return allocations && deallocations;
    }
    ~Audit() {
        if (hook) *hook = nullptr;
    }
#else
    bool start() { return false; } // malloc_logger is macOS-specific.
#endif
};

uint64_t threadNs() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) std::abort();
    auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return (ticks(kernel) + ticks(user)) * 100;
#else
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) std::abort();
    return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
#endif
}
using Timer = std::chrono::steady_clock;
struct Sample {
    double ms, cpu;
    int index, n, flags;
};
struct Run {
    std::vector<Sample> samples;
    const char* name;
    size_t late = 0;
    double checksum = 0;
#ifdef CT_PROFILE
    static constexpr int stages = 9;
    double durations[stages]{}, worst[stages]{}, worstMs = 0;
#endif
    bool audit;
    explicit Run(const char* desc, int len, bool watch) : name(desc), audit(watch) {
        samples.reserve(len);
        events = allocations = deallocations = 0;
    }
    void tick(Engine& p, const double* x, const double* r, Mode mode, bool bypass = false,
              bool doReset = false) {
        double y[H];
        auto cpu0 = threadNs();
        monitor = audit;
        auto begin = Timer::now();
        if (doReset) p.reset();
        bool ok = p.process(x, y, r, mode, bypass);
        auto end = Timer::now();
        monitor = false;
        auto cpu1 = threadNs();
        if (!ok) std::abort();
        double dt = std::chrono::duration<double, std::milli>(end - begin).count();
        const auto& d = p.diagnostics();
#ifdef CT_PROFILE
        if (dt > worstMs) worstMs = dt;
        for (int i = 0; i < stages; i++) {
            double ms = std::chrono::duration<double, std::milli>(d.ts[i + 1] - d.ts[i]).count();
            durations[i] += ms;
            if (dt == worstMs) worst[i] = ms;
        }
#endif
        int flags = d.f.live + 2 * d.rendered + 4 * (d.f.birth >= 0) + 8 * (d.f.restart) +
                    16 * (d.bindA != 0) + 32 * (d.f.keep[H - 1] < .999999) + 64 * d.f.changed;
        samples.push_back({dt, (cpu1 - cpu0) * 1.e-6, int(samples.size()), d.f.n, flags});
        late += dt > 1000. * H / SR;
        checksum += y[77];
    }
    void report() {
        std::sort(samples.begin(), samples.end(), [](auto a, auto b) { return a.ms < b.ms; });
        auto q = [&](double p) { return samples[size_t(std::ceil(p * samples.size())) - 1].ms; };
        auto m = samples.back();
        int cpuLate = 0;
        for (const auto& v : samples) {
            cpuLate += v.cpu > 1000. * H / SR;
#ifndef CT_PROFILE
            if (v.ms > 1000. * H / SR)
                std::fprintf(stderr, "%s,%d,%.6f,%.6f,%d,%d\n", name, v.index, v.ms, v.cpu, v.n,
                             v.flags);
#endif
        }
        std::printf("%s,%zu,%.6f,%.6f,%.6f,%.6f,%zu,%zu,%zu,%zu,%d,%d,%d,%.9g,%.6f,%d\n", name,
                    samples.size(), q(.50), q(.95), q(.99), q(1.), late, events, allocations,
                    deallocations, m.index, m.n, m.flags, checksum, m.cpu, cpuLate);
#ifdef CT_PROFILE
        auto summary = [&](const char* which, double* values, double denom) {
            std::fprintf(stderr, "%s,%s", name, which);
            for (int i = 0; i < stages; i++)
                std::fprintf(stderr, ",%.5f", values[i] / denom);
            std::fprintf(stderr, "\n");
        };
        summary("avg", durations, double(samples.size()));
        summary("worst", worst, 1.);
#endif
        std::fflush(stdout);
    }
};
enum Signal { Tone, High, Low, Edge, Noise, Silence, Attack, Stress };
void generate(double* x, double* r, int block, Signal kind, bool moving) {
    double freq = kind == Low      ? 75.1
                  : kind == Edge   ? 64.6
                  : kind == High   ? 483.1
                  : kind == Attack ? 84.3
                  : kind == Stress ? 69.7
                                   : 187.5;
    unsigned int random = 5843921u + block;
    for (int i = 0; i < H; i++) {
        int t = block * H + i;
        double a = TAU * (freq / SR) * t;
        random = 1664525u * random + 1013904223u;
        double noise = (double(random) / 4294967296. - .5);
        double sample = .15 * std::cos(a) + .07 * std::cos(2 * a + .5) + .05 * std::sin(3 * a - .7) +
                        .018 * std::cos(5 * a);
        for (int j = int(4450 / freq); j <= int(6950 / freq); j++)
            sample += .009 * std::sin(j * a + 3 * std::sin(j * 2.57)) *
                      std::exp(-std::pow((j * freq - 5180) / 810, 2));
        x[i] = sample;
        if (kind == Attack && block % 19 < 3) x[i] = 0;
        if (kind == Stress) x[i] = (block % 17 == 12 && i > 84 ? .01 : 1) * sample + .005 * noise;
        if (kind == Noise) x[i] = .95 * noise;
        if (kind == Silence) x[i] = 0;
        r[i] = moving ? std::min(1.2, .8 + .4 * std::abs(2 * ((t % 2053) / 2053.) - 1.))
                      : 1.0594630943592953;
    }
}
} // namespace
int main(int argc, char** argv) {
    const int n = argc > 1 ? std::max(16, std::atoi(argv[1])) : 1000;
    Audit audit;
    bool watch = argc > 2 && std::string(argv[2]) == "audit";
    if (watch && !audit.start()) {
        std::fprintf(stderr, "allocation probe unavailable\n");
        return 2;
    }
    std::printf("case,n,p50_ms,p95_ms,p99_ms,max_ms,late,events,alloc,free,worst_block,orders,flags,"
                "checksum,worst_thread_ms,thread_over\n");
#ifdef CT_PROFILE
    std::fprintf(
        stderr,
        "name,stat,observe,controls_and_prepare,source,pressure,copy,transfer,rotate,support,final\n");
#endif
#ifndef CT_PROFILE
    std::fprintf(stderr, "case,block,wall_ms,thread_ms,orders,flags\n");
#endif
    double x[H], r[H];
    generate(x, r, 0, High, false);
    {
        Run first("first_process", 1, watch);
        Engine p;
        first.tick(p, x, r, Mode::Manual);
        first.report();
    }
    {
        Run first("fresh_instance", 48, watch);
        for (int i = 0; i < 48; i++) {
            Engine p;
            first.tick(p, x, r, Mode::Manual);
        }
        first.report();
    }
    struct Config {
        const char* name;
        Signal kind;
        bool moving;
        Mode mode = Mode::Manual;
    };
    for (auto cfg : {Config{"fixed", Tone, false},
                     {"sweep", Tone, true},
                     {"low_fixed", Low, false},
                     {"low_sweep", Low, true},
                     {"edge_sweep", Edge, true},
                     {"attack", Attack, false},
                     {"stress_sweep", Stress, true},
                     {"noise", Noise, false},
                     {"silence", Silence, false},
                     {"glide", Tone, false, Mode::Singing},
                     {"speech", Low, false, Mode::Speech}}) {
        Engine p;
        std::string warmName = std::string("warm_") + cfg.name;
        Run warm(warmName.c_str(), 64, watch);
        for (int i = 0; i < 64; i++) {
            generate(x, r, i, cfg.kind, cfg.moving);
            warm.tick(p, x, r, cfg.mode);
        }
        warm.report();
        Run run(cfg.name, n, watch);
        for (int i = 64; i < n + 64; i++) {
            generate(x, r, i, cfg.kind, cfg.moving);
            run.tick(p, x, r, cfg.mode);
        }
        run.report();
    }
    Engine p;
    Run resets("reset_and_bypass", 100, watch);
    for (int i = 0; i < 100; i++) {
        generate(x, r, i, High, false);
        resets.tick(p, x, r, Mode::Manual, true, true);
    }
    resets.report();
}
